#!/usr/bin/env python3
"""Guard the folders Setup lets stay in the install folder, and how it knows an earlier install.

Audit 2026-10-20, finding M-1. Qt looks for plugins and QML modules in folders directly inside
the application's own folder, so a folder an ordinary user planted in {app} before Setup ran
(for example D:\\MentorRecorder\\QtQuick) could be loaded into every user's program. Setup
neither deletes nor re-protects a folder it does not know, so ProtectInstallDirectory stops on
any top-level folder that is neither note-images nor one [InstallDelete] removes whole. And a
planted, empty MentorRecorder.Desktop.exe must no longer make a foreign folder pass as an
earlier installation: that is now recognised by the uninstall entry Setup writes for its AppId
under HKLM, which only an administrator can create.

A folder under a package name must be moved out of the way before new code is copied.
Check that every earlier application entry can be restored if staging or installation fails.
"""

import ctypes
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import unittest

try:
    import winreg
except ImportError:  # not Windows
    winreg = None


REPO = Path(__file__).resolve().parents[2]
INSTALLER = REPO / "installer/MentorRecorder.iss"

APP_ID = "{{7D5B1C2E-6A3F-4C0B-9E1D-2F8A4B6C9D01}"
UNINSTALL_KEY = (r"Software\Microsoft\Windows\CurrentVersion\Uninstall"
                 r"\{7D5B1C2E-6A3F-4C0B-9E1D-2F8A4B6C9D01}_is1")
APP_PATH_VALUE = "Inno Setup: App Path"
NOTE_IMAGES = "note-images"
# Every folder a released package (1.3.1 through 1.10.1-beta.3) put directly in {app}. An upgrade
# over any of them finds these folders in place; if one ever stopped being a known name, that upgrade
# would be refused. Taken from the packages under artifacts/ on 2026-10-20 and compared again with
# every zip there on 2026-12-06. test_installer_note_images.py reads the same set.
FOLDERS_EARLIER_PACKAGES_SHIPPED = {
    "docs", "generic", "iconengines", "imageformats", "multimedia", "networkinformation", "ocr",
    "platforminputcontexts", "platforms", "protocol-profiles", "qml", "qmltooling", "styles",
    "texttospeech", "tls", "vectorimageformats",
}
# Folders the application itself creates directly in {app} at run time (note-images aside): an
# upgrade or reinstall finds them in place, so they must be known names, and uninstalling removes them.
FOLDERS_THE_APPLICATION_CREATES = {"oodle-elevated"}


def installer_text():
    return INSTALLER.read_text(encoding="utf-8-sig")


def installer_sections():
    sections, current = {}, ""
    for raw_line in installer_text().splitlines():
        line = raw_line.strip()
        if not line or line.startswith(";"):
            continue
        if re.fullmatch(r"\[\w+\]", line):
            current = line[1:-1].lower()
        else:
            sections.setdefault(current, []).append(line)
    return sections


def install_delete_folders():
    """Lower-case names of the folders [InstallDelete] removes whole (filesandordirs)."""
    folders = []
    for line in installer_sections().get("installdelete", []):
        fields = {key.lower(): value.strip().strip('"')
                  for key, value in re.findall(r"(\w+):\s*(\"[^\"]*\"|[^;]+)", line)}
        if fields.get("type", "").lower() == "filesandordirs":
            name = fields["name"]
            if not name.lower().startswith("{app}\\"):
                raise AssertionError(f"[InstallDelete] entry outside {{app}}: {name}")
            folders.append(name[len("{app}\\"):].lower())
    return folders


def install_delete_entries():
    """Every [InstallDelete] entry as its parameters, keys lower-cased, in section order."""
    entries = []
    for line in installer_sections().get("installdelete", []):
        entries.append({key.lower(): value.strip().strip('"')
                        for key, value in re.findall(r"(\w+):\s*(\"[^\"]*\"|[^;]+)", line)})
    return entries


def files_entries():
    """Every [Files] entry as its parameters, keys lower-cased."""
    entries = []
    for line in installer_sections().get("files", []):
        entries.append({key.lower(): value.strip().strip('"')
                        for key, value in re.findall(r"(\w+):\s*(\"[^\"]*\"|[^;]+)", line)})
    return entries


def custom_messages():
    messages = {}
    for line in installer_sections().get("custommessages", []):
        name, _, value = line.partition("=")
        messages[name.strip().lower()] = value
    return messages


def pascal_code():
    """The [Code] section with Pascal comments removed and string literals kept."""
    text = installer_text()
    code = text[text.index("\n[Code]") + len("\n[Code]"):]
    out, i = [], 0
    while i < len(code):
        if code[i] == "'":
            end = i + 1
            while end < len(code):
                if code[end] == "'" and code[end + 1:end + 2] == "'":
                    end += 2
                elif code[end] == "'":
                    break
                else:
                    end += 1
            out.append(code[i:end + 1])
            i = end + 1
        elif code.startswith("//", i):
            i = code.find("\n", i)
            i = len(code) if i < 0 else i
        elif code[i] == "{":
            i = code.index("}", i) + 1
        elif code.startswith("(*", i):
            i = code.index("*)", i) + 2
        else:
            out.append(code[i])
            i += 1
    return "".join(out)


def matching_end(code, start):
    """Index just past the `end` that closes the first begin/try/case at or after start."""
    depth = 0
    for match in re.finditer(r"(?i)\b(begin|try|case|end)\b|'(?:[^']|'')*'", code[start:]):
        word = (match.group(1) or "").lower()
        if word in ("begin", "try", "case"):
            depth += 1
        elif word == "end":
            depth -= 1
            if depth == 0:
                return start + match.end()
    raise AssertionError("unbalanced Pascal block")


def routine(code, name):
    header = re.search(rf"(?im)^(procedure|function)\s+{name}\b", code)
    if not header:
        raise AssertionError(f"[Code] has no routine {name}")
    return code[header.start():matching_end(code, header.end())]


def string_constant(code, name):
    match = re.search(rf"(?m)^\s*{name}\s*=\s*'((?:[^']|'')*)'\s*;", code)
    if not match:
        raise AssertionError(f"[Code] has no string constant {name}")
    return match.group(1).replace("''", "'")


def grant_everyone_full_access(path):
    """Give a folder an unprotected DACL that lets anyone list and delete it.

    A test that set the administrator-only DACL cannot list the folder unelevated afterwards; as its
    owner it may still rewrite the DACL, which lets the temporary directory be removed.
    """
    if os.name != "nt" or not os.path.isdir(path):
        return
    advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    convert = advapi32.ConvertStringSecurityDescriptorToSecurityDescriptorW
    convert.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.POINTER(ctypes.c_void_p), ctypes.c_void_p]
    convert.restype = ctypes.c_int
    advapi32.SetFileSecurityW.argtypes = [ctypes.c_wchar_p, ctypes.c_uint32, ctypes.c_void_p]
    advapi32.SetFileSecurityW.restype = ctypes.c_int
    kernel32.LocalFree.argtypes = [ctypes.c_void_p]
    kernel32.LocalFree.restype = ctypes.c_void_p
    descriptor = ctypes.c_void_p()
    if not convert("D:(A;OICI;FA;;;WD)", 1, ctypes.byref(descriptor), None):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        if not advapi32.SetFileSecurityW(str(path), 4, descriptor):  # DACL_SECURITY_INFORMATION
            raise ctypes.WinError(ctypes.get_last_error())
    finally:
        kernel32.LocalFree(descriptor)


def guard_folders(code):
    """The folder names in ClearedDirectoryNames, as the Pascal Pos() lookup reads them."""
    value = string_constant(code, "ClearedDirectoryNames")
    if not (value.startswith("|") and value.endswith("|")):
        raise AssertionError("ClearedDirectoryNames must start and end with '|'")
    return value[1:-1].split("|")


def known_like_setup(code, name):
    """IsKnownTopLevelDirectory, with the list Setup uses: note-images or a cleared folder."""
    cleared = string_constant(code, "ClearedDirectoryNames")
    return name.lower() == NOTE_IMAGES or ("|" + name.lower() + "|") in cleared


def evaluate_boolean(tokens, values):
    """A Pascal boolean expression over named operands; not binds tighter than and, and than or."""
    position = 0

    def peek():
        return tokens[position] if position < len(tokens) else None

    def take(expected=None):
        nonlocal position
        token = peek()
        if token is None or (expected is not None and token != expected):
            raise AssertionError(f"cannot read {' '.join(tokens)!r} at {token!r}")
        position += 1
        return token

    def factor():
        if peek() == "not":
            take("not")
            return not factor()
        if peek() == "(":
            take("(")
            result = disjunction()
            take(")")
            return result
        return values[take()]

    def conjunction():
        result = factor()
        while peek() == "and":
            take("and")
            result = factor() and result
        return result

    def disjunction():
        result = conjunction()
        while peek() == "or":
            take("or")
            result = conjunction() or result
        return result

    result = disjunction()
    if position != len(tokens):
        raise AssertionError(f"unread tokens in {' '.join(tokens)!r}")
    return result


def install_step_branch(code):
    """The body of `if CurStep = ssInstall then begin ... end` in CurStepChanged."""
    steps = routine(code, "CurStepChanged")
    start = re.search(r"CurStep\s*=\s*ssInstall\s+then", steps).end()
    return steps[start:matching_end(steps, start)]


def expand_constant(value):
    """Inno Setup's ExpandConstant for a string whose only brace is an escaped '{{'."""
    out, i = [], 0
    while i < len(value):
        if value.startswith("{{", i):
            out.append("{")
            i += 2
        elif value[i] == "{":
            raise AssertionError(f"unexpected constant in {value!r}")
        else:
            out.append(value[i])
            i += 1
    return "".join(out)


class UnknownTopLevelFolderTests(unittest.TestCase):
    def setUp(self):
        self.code = pascal_code()

    def test_the_guard_list_is_exactly_the_folders_install_delete_removes(self):
        # One list is written twice: [InstallDelete] removes these folders whole and [Files]
        # recreates them, so they are the only folders besides note-images that Setup may leave
        # in place. A name only in [InstallDelete] would stop every upgrade; a name only in the
        # guard would let a folder Setup never clears stay with its creator's ACL.
        folders = guard_folders(self.code)
        self.assertEqual(len(folders), len(set(folders)), "duplicate name in ClearedDirectoryNames")
        for folder in folders:
            with self.subTest(folder=folder):
                self.assertTrue(folder, "empty name in ClearedDirectoryNames")
                self.assertEqual(folder, folder.lower(), "the lookup lower-cases the name it tests")
        self.assertEqual(sorted(install_delete_folders()), sorted(folders))
        self.assertNotIn(NOTE_IMAGES, folders, "note-images is user data and is never cleared")

    def test_every_folder_a_package_shipped_is_known_so_upgrades_are_not_refused(self):
        for folder in sorted(FOLDERS_EARLIER_PACKAGES_SHIPPED):
            with self.subTest(folder=folder):
                self.assertTrue(known_like_setup(self.code, folder))
        packages = sorted(path for path in (REPO / "artifacts").glob("MentorRecorder-*-win-x64")
                          if path.is_dir())
        for package in packages:
            for folder in (path for path in package.iterdir() if path.is_dir()):
                with self.subTest(package=package.name, folder=folder.name):
                    self.assertTrue(known_like_setup(self.code, folder.name))

    def test_folders_the_application_creates_are_known_and_removed_on_uninstall(self):
        # H3 (review 2026-12-16): an elevated Collector creates oodle-elevated\ in {app}
        # (ElevatedOodleArea.DirectoryName, docs/privacy-boundary.md section 4.3). Unknown to Setup,
        # it stopped every later upgrade and reinstall after one elevated capture, and only an
        # administrator could delete it; the uninstaller left it, with a copy of the game program
        # inside when the Collector had ended unexpectedly.
        source = (REPO / "src/Collector/Capture/ElevatedOodleArea.cs").read_text(encoding="utf-8-sig")
        declared = re.search(r'const string DirectoryName = "([^"]+)";', source)
        self.assertIsNotNone(declared, "ElevatedOodleArea.DirectoryName not found")
        self.assertIn(declared.group(1).lower(), FOLDERS_THE_APPLICATION_CREATES)
        uninstall_deleted = {
            fields.get("name", "").lower() for fields in (
                {key.lower(): value.strip().strip('"')
                 for key, value in re.findall(r"(\w+):\s*(\"[^\"]*\"|[^;]+)", line)}
                for line in installer_sections().get("uninstalldelete", []))
            if fields.get("type", "").lower() == "filesandordirs"}
        for folder in sorted(FOLDERS_THE_APPLICATION_CREATES):
            with self.subTest(folder=folder):
                self.assertTrue(known_like_setup(self.code, folder))
                self.assertIn(folder, install_delete_folders())
                self.assertIn("{app}\\" + folder, uninstall_deleted)

    def test_folders_qt_would_load_from_are_refused_and_known_ones_pass(self):
        # The two vectors of M-1: {app}\QtQuick\qmldir (QML import path) and a Qt plugin folder
        # the package does not ship (Qt's library paths include the application folder).
        for name in ("QtQuick", "platformthemes", "Qt", "translations", "note-images-old", "x"):
            with self.subTest(name=name):
                self.assertFalse(known_like_setup(self.code, name))
        for name in ("note-images", "Note-Images", "qml", "QML", "Protocol-Profiles", "ocr"):
            with self.subTest(name=name):
                self.assertTrue(known_like_setup(self.code, name))
        known = routine(self.code, "IsKnownTopLevelDirectory")
        self.assertRegex(known, r"CompareText\(Name,\s*NoteImagesDirName\)\s*=\s*0")
        self.assertRegex(known, r"Pos\('\|'\s*\+\s*Lowercase\(Name\)\s*\+\s*'\|',\s*"
                                r"ClearedDirectoryNames\)\s*>\s*0")

    def test_the_guard_stops_on_any_other_folder_and_deletes_nothing(self):
        guard = routine(self.code, "RefuseUnknownTopLevelDirectories")
        self.assertIn("FindFirst(AddBackslash(Dir) + '*', FindRec)", guard)
        self.assertIn("FILE_ATTRIBUTE_DIRECTORY", guard)
        self.assertIn("(FindRec.Name <> '.')", guard)
        self.assertIn("(FindRec.Name <> '..')", guard)
        self.assertIn("IsKnownTopLevelDirectory(FindRec.Name)", guard)
        self.assertIn("CustomMessage('InstallDirUnknownFolder')", guard)
        self.assertIn("Break", guard)
        # A junction or symbolic link to a folder is a directory entry too and must be refused
        # like any other unknown folder, never skipped; and the guard only stops Setup - it does
        # not guess what is safe to delete.
        self.assertNotIn("FILE_ATTRIBUTE_REPARSE_POINT", guard)
        for call in ("DelTree", "RemoveDir", "DeleteFile", "RunIcacls", "ApplyDacl"):
            with self.subTest(call=call):
                self.assertNotIn(call, guard)

    def test_the_guard_runs_once_app_is_protected_and_before_anything_else_changes(self):
        # After the protected DACL is on {app} (and {app} is re-checked to be a real folder), no
        # ordinary user can add another entry to it; before note-images is granted and the
        # top-level files are re-owned, so a stop changes as little as possible.
        protect = routine(self.code, "ProtectInstallDirectory")
        dacl = protect.index("ApplyDacl(Dir, AppDirSddl)")
        recheck = protect.index("IsReparsePoint(Dir)", dacl)
        guard = protect.index("RefuseUnknownTopLevelDirectories(Dir)")
        self.assertLess(recheck, guard)
        self.assertLess(guard, protect.index("NoteImagesDirName"))
        self.assertLess(guard, protect.index("ApplyDacl(Images, NoteImagesSddl)"))
        self.assertLess(guard, protect.index("ProtectTopLevelFiles(Dir)"))
        self.assertRegex(protect, r"Result\s*:=\s*RefuseUnknownTopLevelDirectories\(Dir\);\s*"
                                  r"if\s+Result\s*<>\s*''\s+then\s+Exit;")

    def test_the_stop_message_names_the_folder_in_both_languages(self):
        messages = custom_messages()
        for language in ("chinesesimplified", "english"):
            with self.subTest(language=language):
                self.assertIn("%1", messages[f"{language}.installdirunknownfolder"])
        chinese = messages["chinesesimplified.installdirunknownfolder"]
        self.assertIn("安装已停止", chinese)
        self.assertIn("重新运行安装程序", chinese)
        # Plain words only: no file-system or Qt jargon in the Chinese sentence.
        self.assertIsNone(re.search(r"[A-Za-z]{2,}", chinese.replace("%n", " ")), chinese)

    def test_the_refuted_loads_nothing_claim_is_gone(self):
        # The 2026-10-03 comment said the programs load nothing from such a folder; Qt does.
        self.assertNotRegex(installer_text(), r"(?i)loads?\s+nothing")


class UpgradeTransactionTests(unittest.TestCase):
    def setUp(self):
        self.code = pascal_code()
        self.stage = routine(self.code, "StagePreviousPayload")
        self.finish = routine(self.code, "DeinitializeSetup")

    def test_restart_manager_precedes_backup_and_early_path_queries_are_read_only(self):
        first = install_delete_entries()[0]
        self.assertEqual(("dirifempty", "{code:StagePreviousPayload}", "ArmUpgradeBackup"),
                         (first["type"], first["name"], first["beforeinstall"]))
        self.assertIn("if not BackupArmed then Exit", self.stage)
        self.assertIn("BackupArmed := True", routine(self.code, "ArmUpgradeBackup"))
        self.assertLess(self.stage.index("BackupArmed := False"), self.stage.index("CreateDir(Backup)"))
        self.assertNotIn("ArmUpgradeBackup", install_step_branch(self.code))

    def test_only_runtime_entries_are_moved_and_the_backup_is_new_and_protected(self):
        self.assertIn("IsClearedDirectoryName(FindRec.Name)", self.stage)
        self.assertIn("IsUpgradeFile(FindRec.Name)", self.stage)
        names = installer_text().split("function IsUpgradeFile(", 1)[1].split("#define PayloadHandle", 1)[0]
        self.assertIn("IsRemovedByInstallDelete(Name)", names)
        self.assertIn("installer-language.ini", names)
        self.assertIn("manifest", names)
        self.assertIn("IncludeLooseFile", installer_text())
        self.assertLess(self.stage.index("if not CreateDir(Backup)"), self.stage.index("UpgradeBackup := Backup"))
        self.assertLess(self.stage.index("ApplyDacl(Backup, UpgradeBackupSddl)"), self.stage.index("RenameFile("))
        self.assertNotIn("DelTree(", self.stage)
        self.assertIn("RaiseException(FmtMessage(CustomMessage('UpgradeMoveFailed')", self.stage)
        self.assertLess(self.stage.index("if not RenameFile("), self.stage.index("MovedCount := I + 1"))

    def test_cleared_names_can_be_files_and_native_wildcards_cannot_delete_unstaged_names(self):
        self.assertRegex(self.stage, r"if IsClearedDirectoryName\(FindRec.Name\) or\s+"
                         r"\(\(\(FindRec.Attributes and FILE_ATTRIBUTE_DIRECTORY\) = 0\) "
                         r"and IsUpgradeFile\(FindRec.Name\)\) then\s+UpgradeNames.Add")
        for entry in install_delete_entries():
            if entry["name"].startswith("{app}\\"):
                self.assertEqual("RegisterUpgradeTargets", entry.get("check"), entry)
        self.assertIn("Result := not BackupStaged", routine(self.code, "RegisterUpgradeTargets"))
        self.assertRegex(self.stage, r"if UpgradeNames.Count = 0 then\s+begin\s+BackupStaged := True;")

    def test_rollback_restores_only_originals_and_preserves_unrecovered_backups(self):
        commit = routine(self.code, "CurStepChanged")
        self.assertRegex(commit, r"if CurStep = ssPostInstall then\s+begin\s+UpgradeCommitted := True")
        self.assertIn("if UpgradeCommitted then", self.finish)
        self.assertIn("for I := MovedCount - 1 downto 0", self.finish)
        self.assertIn("if BackupStaged and FindFirst(Target, FindRec)", self.finish)
        self.assertIn("if not RenameFile(Saved, Target)", self.finish)
        self.assertIn("if Recovered then Recovered := RemoveDir(UpgradeBackup)", self.finish)
        self.assertEqual(1, self.finish.count("DelTree(UpgradeBackup,"))
        self.assertNotIn("WizardSilent", self.finish)
        self.assertNotIn("WizardForm.Close", self.stage)
        for key in ("upgrademovefailed", "upgradebackupremaining", "upgradebackupinuse"):
            for language in ("english", "chinesesimplified", "chinesetraditional", "japanese"):
                self.assertIn("%1", custom_messages()[f"{language}.{key}"])

    def test_moved_entries_are_renamed_never_copied(self):
        # A copy-and-delete would read through a junction at a cleared name (audit 2026-12-02, N2-2).
        for call in ("FileCopy", "CopyFile", "DelTree("):
            with self.subTest(call=call):
                self.assertNotIn(call, self.stage)
        self.assertIn("RenameFile(Target, AddBackslash(Backup) + UpgradeNames[I])", self.stage)

    def test_only_a_failed_restore_asks_to_keep_the_backup(self):
        # Audit 2026-12-02, M-4: after a commit the backup holds superseded files only. What cannot
        # be deleted yet is retired without a message; "keep the folder" is for a failed restore.
        committed = self.finish[self.finish.index("if UpgradeCommitted then"):
                                self.finish.index("else begin")]
        self.assertIn("Recovered := True", committed)
        self.assertIn("RetireUpgradeBackup(UpgradeBackup)", committed)
        self.assertNotIn("UpgradeBackupRemaining", committed)
        self.assertEqual(1, self.finish.count("CustomMessage('UpgradeBackupRemaining')"))
        retire = routine(self.code, "RetireUpgradeBackup")
        self.assertIn("MarkUpgradeBackupRetired(Backup)", retire)
        self.assertIn("UpgradeRetiredMarker", routine(self.code, "MarkUpgradeBackupRetired"))
        self.assertIn("ScheduleRemovalAtRestart(Backup)", retire)
        self.assertNotRegex(retire, r"MsgBox")
        # The restart deletion removes a link as a link and never lists what it points to.
        schedule = routine(self.code, "ScheduleRemovalAtRestart")
        self.assertLess(schedule.index("FILE_ATTRIBUTE_REPARSE_POINT"),
                        schedule.index("ScheduleRemovalAtRestart(Entry)"))
        self.assertIn("MoveFileExW(Path, 0, MoveFileDelayUntilReboot)", routine(self.code, "DeleteAtRestart"))
        self.assertEqual(4, int(re.search(r"MoveFileDelayUntilReboot\s*=\s*(\d+);", self.code).group(1)))

    def test_the_next_setup_accepts_and_removes_only_a_retired_backup_of_this_installation(self):
        leftover = routine(self.code, "IsLeftoverUpgradeBackup")
        for part in ("IsRegisteredInstallDir(Dir)", "IsMarkedRetiredBackup(Backup)",
                     "IsSameDacl(DaclOf(Backup), UpgradeBackupSddl)"):
            with self.subTest(part=part):
                self.assertIn(part, leftover)
        marked = routine(self.code, "IsMarkedRetiredBackup")
        for part in ("not IsReparsePoint(Backup)", "FileExists(AddBackslash(Backup) + UpgradeRetiredMarker)"):
            with self.subTest(part=part):
                self.assertIn(part, marked)
        remove = routine(self.code, "RemoveLeftoverUpgradeBackup")
        self.assertLess(remove.index("if not IsLeftoverUpgradeBackup(Dir) then"),
                        remove.index("DeleteRetiredBackup(Backup)"))
        self.assertIn("CustomMessage('UpgradeBackupInUse')", remove)
        # A partial DelTree deletes the marker first; it is written back before Setup stops.
        delete = routine(self.code, "DeleteRetiredBackup")
        self.assertLess(delete.index("DelTree("), delete.index("MarkUpgradeBackupRetired(Backup)"))
        protect = routine(self.code, "ProtectInstallDirectory")
        self.assertLess(protect.index("ApplyDacl(Dir, AppDirSddl)"),
                        protect.index("RemoveLeftoverUpgradeBackup(Dir)"))
        self.assertLess(protect.index("RemoveLeftoverUpgradeBackup(Dir)"),
                        protect.index("RefuseUnknownTopLevelDirectories(Dir)"))
        self.assertRegex(routine(self.code, "NextButtonClick"),
                         r"DirExists\(AddBackslash\(Dir\) \+ UpgradeBackupName\) and "
                         r"\(not IsLeftoverUpgradeBackup\(Dir\)\)")
        # Any other folder at that name still stops Setup: a failed restore with the "keep the folder"
        # message, a retired backup Setup does not recognise with "restart, then run Setup again".
        self.assertIn("UpgradeBackupStopMessage(AddBackslash(Dir) + FindRec.Name)",
                      routine(self.code, "RefuseUnknownTopLevelDirectories"))
        stop = routine(self.code, "UpgradeBackupStopMessage")
        self.assertLess(stop.index("IsMarkedRetiredBackup(Backup)"), stop.index("CustomMessage('UpgradeBackupInUse')"))
        # RV-T7 (audit 2026-12-06): only a folder with Setup's DACL was scheduled for deletion at restart;
        # for any other, "restart, then run Setup again" came back after every restart.
        self.assertRegex(stop, r"if IsMarkedRetiredBackup\(Backup\) and IsSameDacl\(DaclOf\(Backup\), UpgradeBackupSddl\) then\s+"
                               r"Result := FmtMessage\(CustomMessage\('UpgradeBackupInUse'\)")
        self.assertLess(stop.index("CustomMessage('UpgradeBackupInUse')"),
                        stop.index("CustomMessage('UpgradeBackupRemaining')"))

    def test_the_uninstaller_removes_a_retired_backup_so_a_reinstall_before_the_restart_runs(self):
        # M-5 (audit 2026-12-06): after an upgrade that retired a backup still in use, uninstalling left
        # it beside note-images. With the uninstall entry gone, a reinstall into the same folder before
        # the restart no longer recognised it and stopped with the failed-restore message.
        post = routine(self.code, "CurUninstallStepChanged")
        post = post[post.index("usPostUninstall"):]
        self.assertIn("RemoveRetiredBackupOnUninstall(ExpandConstant('{app}'))", post)
        remove = routine(self.code, "RemoveRetiredBackupOnUninstall")
        self.assertLess(remove.index("if not IsMarkedRetiredBackup(Backup) then"),
                        remove.index("DeleteRetiredBackup(Backup)"))
        # RV-T7 (audit 2026-12-06): the uninstaller checks the DACL the next Setup requires, through
        # imports the uninstaller can call; UninstallDaclOf is DaclOf line for line.
        dacl_check = "if not IsSameDacl(UninstallDaclOf(Backup), UpgradeBackupSddl) then"
        self.assertLess(remove.index("if not IsMarkedRetiredBackup(Backup) then"), remove.index(dacl_check))
        self.assertLess(remove.index(dacl_check), remove.index("DeleteRetiredBackup(Backup)"))
        uninstall_dacl = routine(self.code, "UninstallDaclOf")
        imports = {"UninstallGetNamedSecurityInfoW": "GetNamedSecurityInfoW",
                   "UninstallConvertSecurityDescriptorToStringSecurityDescriptorW":
                       "ConvertSecurityDescriptorToStringSecurityDescriptorW",
                   "UninstallLstrlenW": "lstrlenW", "UninstallLstrcpynW": "lstrcpynW", "UninstallLocalFree": "LocalFree"}
        same = uninstall_dacl.replace("function UninstallDaclOf(", "function DaclOf(")
        for name, original in imports.items():
            with self.subTest(uninstall_import=name):
                self.assertIn(name + "(", uninstall_dacl)
                self.assertRegex(self.code, rf"function {name}\([^()]*\)\s*:\s*\w+;\s*"
                                            rf"external '{original}@\w+\.dll stdcall uninstallonly';")
            same = same.replace(name + "(", original + "(")
        self.assertEqual(routine(self.code, "DaclOf"), same)
        page = routine(self.code, "NextButtonClick")
        self.assertIn("UpgradeBackupStopMessage(AddBackslash(Dir) + UpgradeBackupName)", page)
        self.assertNotIn("CustomMessage('UpgradeBackupRemaining')", page)
        # The uninstaller cannot call a function declared "setuponly" (its DLL is not loaded there).
        setup_only = set(re.findall(r"function (\w+)\([^()]*\)\s*:\s*\w+;\s*external '[^']*setuponly';", self.code))
        self.assertIn("GetNamedSecurityInfoW", setup_only)
        uninstall_calls = "".join(routine(self.code, name) for name in (
            "RemoveRetiredBackupOnUninstall", "IsMarkedRetiredBackup", "IsReparsePoint", "UninstallDaclOf",
            "IsSameDacl", "DaclWithoutAutoInheritFlags", "DeleteRetiredBackup", "MarkUpgradeBackupRetired",
            "IsRemovableUserDataDir", "HasReparsePointOnPath", "IsSameOrInside", "FinalPathOf"))
        for name in sorted(setup_only | {"DaclOf", "ApplyDacl", "IsRegisteredInstallDir"}):
            with self.subTest(function=name):
                self.assertNotRegex(uninstall_calls, rf"\b{name}\(")


class IsolatedUpgradeTests(unittest.TestCase):
    """Exercise Inno's real [InstallDelete], name expansion and rollback sequence.

    The harness has no uninstaller, registry entries, shared shortcuts or elevated process: the
    uninstall entry and the DACL are stubbed (IsRegisteredInstallDir is True, ApplyDacl sets
    nothing and DaclOf returns UpgradeBackupSddl as Windows reads it back, without AI), and the
    delayed deletion at restart is refused for an unelevated Setup, which only logs it. The real
    ApplyDacl and DaclOf are exercised by test_the_dacl_a_backup_is_given_is_recognised_when_read_back.
    """

    def find_compiler(self):
        candidates = [shutil.which("ISCC.exe")] + [
            str(Path(os.environ.get(name, "")) / suffix / "ISCC.exe")
            for name, suffix in (("LOCALAPPDATA", "Programs/Inno Setup 6"),
                                 ("ProgramFiles(x86)", "Inno Setup 6"))]
        compiler = next((name for name in candidates if name and Path(name).is_file()), None)
        if not compiler or os.name != "nt":
            self.skipTest("Inno Setup compiler required for the isolated Windows installer")
        return compiler

    def compile_fixture(self, root):
        compiler = self.find_compiler()
        source = installer_text()
        backup_sddl = string_constant(pascal_code(), "UpgradeBackupSddl")
        declarations = re.search(r"  BackupArmed,.*?  MovedCount: Integer;", source, re.S)[0]
        code = source[source.index("function IsClearedDirectoryName("):
                      source.index("// The install folder must not be writable")]
        loose_files = routine(pascal_code(), "IsRemovedByInstallDelete")
        # The DACL comparison sits next to DaclOf, before the code taken below (RV-T7).
        reparse = ";\n".join(routine(pascal_code(), name) for name in (
            "IsReparsePoint", "IsMarkedRetiredBackup", "DaclWithoutAutoInheritFlags", "IsSameDacl"))
        deletes = [line for line in installer_sections()["installdelete"] if "{group}" not in line]
        stage = root / "stage"
        (stage / "docs").mkdir(parents=True)
        (stage / "docs" / "new.txt").write_bytes(b"new docs")
        (stage / "desktop.exe").write_bytes(b"new executable")
        script = root / "sandbox.iss"
        script.write_text(
            f'#define StageDir "{stage}"\n#define AppExe "desktop.exe"\n'
            "[Setup]\nAppName=Upgrade test\nAppVersion=1\nPrivilegesRequired=lowest\n"
            f"DefaultDirName={root / 'default'}\nOutputDir={root}\nOutputBaseFilename=fixture\n"
            "Uninstallable=no\nCreateUninstallRegKey=no\nUsePreviousAppDir=no\nCloseApplications=no\n"
            "[InstallDelete]\n" + "\n".join(deletes) + "\n[Files]\n" +
            "\n".join(installer_sections()["files"]) +
            '\n[INI]\nFilename: "{code:AfterFiles}"; Section: "test"; Key: "state"; String: "done"\n'
            "[CustomMessages]\nUpgradeMoveFailed=Cannot move %1\nUpgradeBackupRemaining=Backup at %1\n"
            "UpgradeBackupInUse=In use at %1\n"
            "[Code]\nconst\n  ClearedDirectoryNames = '|qml|docs|';\n"
            f"  UpgradeBackupName = '.mr-upgrade-previous';\n  UpgradeBackupSddl = '{backup_sddl}';\n"
            f"  UpgradeRetiredMarker = '{string_constant(pascal_code(), 'UpgradeRetiredMarker')}';\n"
            "  MoveFileDelayUntilReboot = 4;\nvar\n"
            + declarations + "\nfunction ApplyDacl(const Path, Sddl: String): Integer;\n"
            "begin Result := 0; end;\n"
            "function DaclOf(const Path: String): String;\n"
            f"begin Result := '{backup_sddl.replace('D:PAI(', 'D:P(', 1)}'; end;\n"
            "function IsRegisteredInstallDir(const Dir: String): Boolean;\nbegin Result := True; end;\n"
            + reparse + ";\n" + loose_files + ";\n" + code +
            "function AfterFiles(Param: String): String;\nbegin\n"
            "  if FileExists(ExpandConstant('{app}\\fail-after-copy')) then RaiseException('fixture post-copy stop');\n"
            "  Result := ExpandConstant('{app}\\fixture.ini');\nend;\n"
            "procedure CurStepChanged(CurStep: TSetupStep);\nvar Failure: String;\n"
            "begin\n"
            "  if CurStep = ssInstall then begin\n"
            "    Failure := RemoveLeftoverUpgradeBackup(ExpandConstant('{app}'));\n"
            "    if Failure <> '' then RaiseException(Failure);\n  end;\n"
            "  if CurStep = ssPostInstall then UpgradeCommitted := True;\nend;\n",
            encoding="utf-8-sig")
        subprocess.run([compiler, "/Q", str(script)], check=True, timeout=60)
        return root / "fixture.exe"

    @staticmethod
    def run_setup(fixture, app, log):
        return subprocess.run([str(fixture), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NOCANCEL",
                               "/NORESTART", "/DIR=" + str(app), "/LOG=" + str(log)], timeout=60)

    def test_file_to_directory_upgrade_rolls_back_and_unrelated_long_names_survive(self):
        with tempfile.TemporaryDirectory(prefix="mr-inno-rollback-") as directory:
            root = Path(directory)
            fixture = self.compile_fixture(root)
            for failed in (True, False):
                with self.subTest(failed=failed):
                    app = root / ("failure" if failed else "success")
                    (app / "qml").mkdir(parents=True)
                    # docs used to be a regular file. This long extension can have a .DLL
                    # short name on NTFS, but the file belongs to neither installation.
                    old = {"docs": b"old docs file", "qml/old.txt": b"retired qml",
                           "desktop.exe": b"old executable", "local-notes.dll-backup": b"user file"}
                    if failed:
                        old["fail-after-copy"] = b""
                    for name, contents in old.items():
                        (app / name).write_bytes(contents)
                    log = root / (app.name + ".log")
                    result = self.run_setup(fixture, app, log)
                    if failed:
                        self.assertEqual(4, result.returncode)
                        self.assertIn("fixture post-copy stop", log.read_text(encoding="utf-8-sig"))
                        restored = {file.relative_to(app).as_posix(): file.read_bytes()
                                    for file in app.rglob("*") if file.is_file()}
                        self.assertEqual(old, restored)
                    else:
                        self.assertEqual(0, result.returncode)
                        self.assertEqual(b"new docs", (app / "docs" / "new.txt").read_bytes())
                        self.assertFalse((app / "qml").exists())
                        self.assertEqual(b"user file", (app / "local-notes.dll-backup").read_bytes())
                    self.assertFalse((app / ".mr-upgrade-previous").exists())

    def test_a_link_at_a_cleared_name_is_moved_as_a_link_and_never_followed(self):
        # Audit 2026-12-02, N2-2. {app}\qml is a junction to a folder outside {app}. The upgrade
        # moves the link itself into the backup; the commit deletes the backup and the rollback puts
        # the link back. Neither step may delete, move or list anything behind the link.
        with tempfile.TemporaryDirectory(prefix="mr-inno-link-") as directory:
            root = Path(directory)
            fixture = self.compile_fixture(root)
            for failed in (True, False):
                with self.subTest(failed=failed):
                    outside = root / ("outside-failure" if failed else "outside-success")
                    (outside / "nested").mkdir(parents=True)
                    (outside / "sentinel.txt").write_bytes(b"not ours")
                    (outside / "nested" / "deep.txt").write_bytes(b"not ours either")
                    app = root / ("link-failure" if failed else "link-success")
                    app.mkdir()
                    (app / "desktop.exe").write_bytes(b"old executable")
                    if failed:
                        (app / "fail-after-copy").write_bytes(b"")
                    subprocess.run(["cmd", "/d", "/c", "mklink", "/J", str(app / "qml"), str(outside)],
                                   check=True, capture_output=True, timeout=30)
                    result = self.run_setup(fixture, app, root / (app.name + ".log"))
                    self.assertEqual(b"not ours", (outside / "sentinel.txt").read_bytes())
                    self.assertEqual(b"not ours either", (outside / "nested" / "deep.txt").read_bytes())
                    if failed:
                        self.assertEqual(4, result.returncode)
                        attributes = os.lstat(app / "qml").st_file_attributes
                        self.assertTrue(attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT,
                                        "the rollback must put the link back as a link")
                        self.assertEqual(b"not ours", (app / "qml" / "sentinel.txt").read_bytes())
                    else:
                        self.assertEqual(0, result.returncode)
                        self.assertFalse(os.path.lexists(app / "qml"))
                    self.assertFalse(os.path.lexists(app / ".mr-upgrade-previous"))
                    if failed:
                        os.rmdir(app / "qml")  # the junction only; TemporaryDirectory must not follow it

    def test_a_committed_backup_still_in_use_is_retired_silently_and_the_next_setup_removes_it(self):
        # Audit 2026-12-02, M-4. An old module still mapped (a copy left running on the Restart
        # Manager page) can be renamed into the backup but not deleted from it. After a commit that
        # is not a failure: Setup succeeds, shows no "keep the folder" message, marks the backup as
        # retired, and the next Setup deletes it instead of refusing to run.
        if os.name != "nt":
            self.skipTest("Windows file mapping required")
        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
        kernel32.LoadLibraryExW.argtypes = [ctypes.c_wchar_p, ctypes.c_void_p, ctypes.c_uint32]
        kernel32.LoadLibraryExW.restype = ctypes.c_void_p
        kernel32.FreeLibrary.argtypes = [ctypes.c_void_p]
        image_flags = 0x2 | 0x20  # LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE

        def map_image(path):
            handle = kernel32.LoadLibraryExW(str(path), None, image_flags)
            if not handle:
                raise ctypes.WinError(ctypes.get_last_error())
            return handle

        with tempfile.TemporaryDirectory(prefix="mr-inno-retire-") as directory:
            root = Path(directory)
            # The behaviour under test needs a name that can be renamed but not deleted while
            # mapped, as a loaded DLL is; check that this machine maps the copy that way.
            probe = root / "probe.dll"
            shutil.copyfile(sys.executable, probe)
            handle = map_image(probe)
            rename_only = False
            try:
                os.rename(probe, root / "probe-moved.dll")
                try:
                    os.remove(root / "probe-moved.dll")
                except PermissionError:
                    rename_only = True
            except PermissionError:
                pass
            finally:
                kernel32.FreeLibrary(handle)
            if not rename_only:
                self.skipTest("a mapped image here is not rename-only, as a loaded DLL is")

            fixture = self.compile_fixture(root)
            app = root / "retire"
            (app / "qml").mkdir(parents=True)
            (app / "qml" / "old.txt").write_bytes(b"retired qml")
            (app / "desktop.exe").write_bytes(b"old executable")
            shutil.copyfile(sys.executable, app / "old-module.dll")
            handle = map_image(app / "old-module.dll")
            backup = app / ".mr-upgrade-previous"
            try:
                first_log = root / "retire-first.log"
                first = self.run_setup(fixture, app, first_log)
                retired = (backup / ".mr-upgrade-committed").is_file()
                # L-1: a Setup run again before the restart cannot delete the module either. DelTree has
                # already deleted the marker, whose name sorts first; it must be written back, or the
                # folder would pass for a failed restore and every later Setup would refuse to run.
                busy_log = root / "retire-busy.log"
                busy = self.run_setup(fixture, app, busy_log)
            finally:
                kernel32.FreeLibrary(handle)
            text = first_log.read_text(encoding="utf-8-sig")
            self.assertEqual(0, first.returncode)
            self.assertEqual(b"new executable", (app / "desktop.exe").read_bytes())
            self.assertTrue((backup / "old-module.dll").is_file(), "the mapped module stays behind")
            self.assertTrue(retired, "the first Setup marks the backup as retired")
            self.assertIn("Superseded files remain at", text)
            self.assertNotIn("Previous installation files remain at", text)
            self.assertNotIn("Backup at", text)
            self.assertNotEqual(0, busy.returncode)
            self.assertIn("In use at", busy_log.read_text(encoding="utf-8-sig"))
            self.assertTrue((backup / ".mr-upgrade-committed").is_file(), "the marker is written back")
            self.assertEqual(b"new executable", (app / "desktop.exe").read_bytes())

            second_log = root / "retire-second.log"
            second = self.run_setup(fixture, app, second_log)
            self.assertEqual(0, second.returncode, second_log.read_text(encoding="utf-8-sig"))
            self.assertFalse(os.path.lexists(backup))
            self.assertFalse((app / "old-module.dll").exists())
            self.assertEqual(b"new docs", (app / "docs" / "new.txt").read_bytes())

    def test_the_dacl_a_backup_is_given_is_recognised_when_read_back(self):
        # Audit 2026-12-02, H-2. Nothing between ApplyDacl and IsLeftoverUpgradeBackup is stubbed: the
        # administrator-only DACL is set through SetFileSecurityW as StagePreviousPayload sets it, and read
        # back through GetNamedSecurityInfoW. Windows keeps the protected flag and the entries but not AI,
        # so comparing the SDDL strings never recognised a retired backup. Only the uninstall entry is
        # stubbed (IsRegisteredInstallDir), because an unelevated test cannot write it under HKLM.
        compiler = self.find_compiler()
        code = pascal_code()
        externals = re.search(r"function ConvertStringSecurityDescriptorToSecurityDescriptorW\(.*?"
                              r"external 'lstrcpynW@kernel32\.dll stdcall setuponly';", code, re.S)[0]
        numbers = "".join(
            "  {0} = {1};\n".format(name, re.search(rf"(?m)^\s*{name}\s*=\s*([^;']+);", code).group(1).strip())
            for name in ("SddlRevision1", "ProtectedDaclInformation", "SeFileObject", "DaclInformation"))
        strings = "".join(f"  {name} = '{string_constant(code, name)}';\n"
                          for name in ("UpgradeBackupName", "UpgradeRetiredMarker", "UpgradeBackupSddl", "AppDirSddl"))
        routines = "".join(routine(code, name) + ";\n" for name in (
            "IsReparsePoint", "IsMarkedRetiredBackup", "ApplyDacl", "DaclOf", "DaclWithoutAutoInheritFlags",
            "IsSameDacl", "IsLeftoverUpgradeBackup"))
        # Which DACL each probe folder gets: '' leaves the one it inherited when it was created.
        probes = {"retired": "UpgradeBackupSddl", "users": "AppDirSddl", "inherited": "''"}
        with tempfile.TemporaryDirectory(prefix="mr-inno-dacl-") as directory:
            root = Path(directory)
            backups = [root / name / ".mr-upgrade-previous" for name in probes]
            for backup in backups:
                backup.mkdir(parents=True)
                (backup / ".mr-upgrade-committed").write_bytes(b"")
            script = root / "dacl.iss"
            script.write_text(
                "[Setup]\nAppName=Dacl test\nAppVersion=1\nPrivilegesRequired=lowest\nCreateAppDir=no\n"
                f"Uninstallable=no\nOutputDir={root}\nOutputBaseFilename=dacl\n"
                "[Code]\nconst\n" + numbers + strings + externals + "\n"
                "function IsRegisteredInstallDir(const Dir: String): Boolean;\nbegin Result := True; end;\n"
                + routines +
                "procedure Probe(const Name, Sddl: String);\nvar\n  Dir, Backup: String;\nbegin\n"
                "  Dir := AddBackslash(ExpandConstant('{param:root}')) + Name;\n"
                "  Backup := AddBackslash(Dir) + UpgradeBackupName;\n"
                "  if Sddl <> '' then Log(Format('Applied %s: %d', [Name, ApplyDacl(Backup, Sddl)]));\n"
                "  Log(Format('Read back %s: %s', [Name, DaclOf(Backup)]));\n"
                "  if IsLeftoverUpgradeBackup(Dir) then Log('Recognised ' + Name + ': yes')\n"
                "  else Log('Recognised ' + Name + ': no');\nend;\n"
                "function InitializeSetup(): Boolean;\nbegin\n"
                + "".join(f"  Probe('{name}', {sddl});\n" for name, sddl in probes.items()) +
                "  Result := False;\nend;\n",
                encoding="utf-8-sig")
            log = root / "dacl.log"
            try:
                subprocess.run([compiler, "/Q", str(script)], check=True, timeout=60)
                subprocess.run([str(root / "dacl.exe"), "/VERYSILENT", "/SUPPRESSMSGBOXES", "/NORESTART",
                                "/LOG=" + str(log), "/root=" + str(root)], timeout=60)
                text = log.read_text(encoding="utf-8-sig")
            finally:
                for backup in backups:
                    grant_everyone_full_access(backup)
            applied = re.search(r"Applied retired: (-?\d+)", text)
            self.assertIsNotNone(applied, text)
            if applied.group(1) != "0":
                self.skipTest("this account cannot set the administrator-only DACL unelevated (error "
                              + applied.group(1) + "), so recognition was not exercised")
            self.assertIn("Recognised retired: yes", text)
            self.assertIn("Recognised users: no", text)
            self.assertIn("Recognised inherited: no", text)

    def test_a_backup_without_the_retirement_marker_is_never_deleted(self):
        # A backup a failed restore left (no marker) holds the user's previous version: the next
        # Setup must not delete it. The real installer stops with UpgradeBackupRemaining before
        # this (RefuseUnknownTopLevelDirectories); here the staging step refuses to reuse it.
        with tempfile.TemporaryDirectory(prefix="mr-inno-kept-") as directory:
            root = Path(directory)
            fixture = self.compile_fixture(root)
            app = root / "kept"
            backup = app / ".mr-upgrade-previous"
            (backup / "qml").mkdir(parents=True)
            (backup / "qml" / "old.txt").write_bytes(b"previous version")
            (app / "desktop.exe").write_bytes(b"old executable")
            result = self.run_setup(fixture, app, root / "kept.log")
            self.assertNotEqual(0, result.returncode)
            self.assertEqual(b"previous version", (backup / "qml" / "old.txt").read_bytes())
            self.assertEqual(b"old executable", (app / "desktop.exe").read_bytes())


class EarlierInstallationTests(unittest.TestCase):
    def setUp(self):
        self.code = pascal_code()

    def test_the_app_id_the_uninstall_entry_is_named_after_is_unchanged(self):
        setup = dict(line.split("=", 1) for line in installer_sections()["setup"] if "=" in line)
        self.assertEqual(APP_ID, setup["AppId"].strip())

    def test_the_uninstall_entry_of_this_app_id_is_what_is_read(self):
        registered = routine(self.code, "IsRegisteredInstallDir")
        self.assertRegex(registered, r"RegQueryStringValue\(HKEY_LOCAL_MACHINE,")
        self.assertIn(f"'{APP_PATH_VALUE}'", registered)
        key = re.search(r"ExpandConstant\('([^']*)'\)", registered)
        self.assertTrue(key, "the key must be built from the AppId with ExpandConstant")
        self.assertIn('{#SetupSetting("AppId")}', key.group(1))
        preprocessed = key.group(1).replace('{#SetupSetting("AppId")}', APP_ID)
        self.assertEqual(UNINSTALL_KEY, expand_constant(preprocessed))
        # The folder is compared, not merely the existence of an entry: an entry for another
        # folder says nothing about this one.
        self.assertRegex(registered, r"CompareText\(RemoveBackslashUnlessRoot\(\w+\),\s*"
                                     r"RemoveBackslashUnlessRoot\(Dir\)\)\s*=\s*0")

    def test_a_file_name_alone_no_longer_makes_a_folder_an_earlier_installation(self):
        holds = routine(self.code, "HoldsThisApplication")
        assignment = re.search(r"Result\s*:=\s*(.*?);", holds, re.S)
        self.assertTrue(assignment)
        expression = assignment.group(1)
        expression = re.sub(r"IsRegisteredInstallDir\(Dir\)", " R ", expression)
        expression = re.sub(r"FileExists\(AddBackslash\(Dir\)\s*\+\s*'[^']*'\)", " E ", expression)
        expression = re.sub(r"HoldsOnlyNoteImages\(Dir\)", " N ", expression)
        tokens = re.findall(r"\(|\)|\w+", expression)
        self.assertTrue(set(tokens) <= {"(", ")", "R", "E", "N", "and", "or", "not"}, expression)

        def holds_for(registered, exe, only_images):
            values = {"R": registered, "E": exe, "N": only_images}
            return evaluate_boolean(tokens, values)

        self.assertFalse(holds_for(False, True, False), "a planted exe alone must not pass")
        self.assertFalse(holds_for(False, False, False))
        self.assertTrue(holds_for(True, True, False), "a registered earlier install must pass")
        self.assertTrue(holds_for(False, False, True), "what an uninstall leaves must pass")

    def test_the_value_read_is_where_setup_records_an_installation_here(self):
        # Read-only look at this machine's registry: when this application is installed here,
        # the entry and value the installer reads must exist. Skipped where it is not.
        if winreg is None:
            self.skipTest("not Windows")
        try:
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, UNINSTALL_KEY, 0,
                                winreg.KEY_READ | winreg.KEY_WOW64_64KEY) as key:
                value, kind = winreg.QueryValueEx(key, APP_PATH_VALUE)
        except OSError:
            self.skipTest("this application is not installed on this machine")
        self.assertEqual(winreg.REG_SZ, kind)
        self.assertTrue(value)


class InstallerLanguageTests(unittest.TestCase):
    def test_interactive_language_choice_follows_the_windows_display_language(self):
        # The chooser is always shown, preset to the Windows display language; a language none of
        # the entries is falls back to the first entry, English, so nobody who cannot read Chinese
        # is met by a Chinese dialog.
        sections = installer_sections()
        setup = dict(line.split("=", 1) for line in sections["setup"] if "=" in line)
        self.assertEqual("yes", setup["ShowLanguageDialog"].strip())
        self.assertEqual("uilanguage", setup["LanguageDetectionMethod"].strip())
        self.assertEqual("no", setup["UsePreviousLanguage"].strip())
        names = [re.search(r'Name:\s*"([^"]+)"', line).group(1)
                 for line in sections["languages"] if line.lstrip().startswith("Name:")]
        self.assertEqual(["english", "chinesesimplified", "chinesetraditional", "japanese"], names)

    def test_language_default_is_machine_local_and_removed_on_uninstall(self):
        sections = installer_sections()
        self.assertEqual(1, len(sections["ini"]))
        entry = sections["ini"][0]
        self.assertIn('Filename: "{app}\\installer-language.ini"', entry)
        self.assertIn('Section: "Installer"; Key: "Language"', entry)
        self.assertIn('String: "{code:SelectedApplicationLanguage}"', entry)
        self.assertIn('Type: files; Name: "{app}\\installer-language.ini"',
                      sections["uninstalldelete"])
        code = routine(pascal_code(), "SelectedApplicationLanguage")
        for language, app_code in (("chinesetraditional", "zh-TW"),
                                   ("english", "en"), ("japanese", "ja")):
            self.assertRegex(code, rf"ActiveLanguage = '{language}' then\s*"
                                   rf"Result := '{app_code}'")
        self.assertRegex(code, r"else\s*Result := 'zh-CN'")

    def test_the_chinese_entries_carry_the_ids_the_preset_matches_other_chinese_regions_by(self):
        # Audit 2026-11-19 M-2: no entry has zh-HK, zh-MO or zh-SG's own LanguageID; Setup's primary-language
        # step then picks the entry of the same script (Inno help, "[Languages] section"), and it can do so
        # only while each Chinese entry carries exactly one ID of its own script.
        for name, expected in (("ChineseSimplified.isl", "$0804"), ("ChineseTraditional.isl", "$0404")):
            with self.subTest(name=name):
                lines = (REPO / "installer" / name).read_text(encoding="utf-8-sig").splitlines()
                ids = [line.split("=", 1)[1].strip() for line in lines
                       if line.strip().lower().startswith("languageid=")]
                self.assertEqual([expected], ids)

    def test_an_upgrade_in_another_language_leaves_one_uninstall_shortcut(self):
        # Only the four shipped uninstall name translations can be removed.
        sections = installer_sections()
        setup = dict(line.split("=", 1) for line in sections["setup"] if "=" in line)
        self.assertEqual("{#AppName}", setup["DefaultGroupName"].strip())
        self.assertEqual("yes", setup["DisableProgramGroupPage"].strip())
        cleared = [entry for entry in install_delete_entries() if entry["name"].startswith("{group}")]
        self.assertCountEqual(cleared, [
            {"type": "files", "name": "{group}\\Uninstall {#AppName}.lnk"},
            {"type": "files", "name": "{group}\\卸载 {#AppName}.lnk"},
            {"type": "files", "name": "{group}\\解除安裝 {#AppName}.lnk"},
            {"type": "files", "name": "{group}\\{#AppName} をアンインストールする.lnk"},
        ])
        icons = [line for line in sections["icons"] if line.startswith('Name: "{group}\\')]
        self.assertTrue(any("{cm:UninstallProgram," in line for line in icons))
        self.assertTrue(any('Filename: "{app}\\{#AppExe}"' in line for line in icons))

    def test_all_custom_messages_have_translations_and_matching_placeholders(self):
        messages = custom_messages()
        expected = {key.split(".", 1)[1]: value for key, value in messages.items()
                    if key.startswith("english.")}
        self.assertGreaterEqual(len(expected), 21)
        for language in ("chinesesimplified", "chinesetraditional", "english", "japanese"):
            translated = {key.split(".", 1)[1]: value for key, value in messages.items()
                          if key.startswith(language + ".")}
            self.assertEqual(expected.keys(), translated.keys(), language)
            for key, source in expected.items():
                with self.subTest(language=language, key=key):
                    self.assertTrue(translated[key].strip())
                    normalise = lambda text: text.replace("{#AppNameEn}", "{#AppName}")
                    tokens = lambda text: sorted(token.rstrip(".") for token in re.findall(
                        r"%[0-9n]|\{#[^}]+\}|https://[A-Za-z0-9._~:/?#\[\]@!$&'()*+,;=%-]+",
                        normalise(text)))
                    self.assertEqual(tokens(source), tokens(translated[key]))

if __name__ == "__main__":
    unittest.main(verbosity=2)
