"""Read the checked-in Inno Setup script and locate the compiler for isolated installer tests."""

from functools import lru_cache
import os
from pathlib import Path
import re
import shutil
import unittest


INSTALLER = Path(__file__).resolve().parents[2] / "installer/MentorRecorder.iss"

# Every folder a released package (1.3.1 through 1.10.1-beta.3) put directly in {app}. An upgrade
# over any of them finds these folders in place; if one ever stopped being a known name, that upgrade
# would be refused. Taken from the packages under artifacts/ on 2026-10-20 and compared again with
# every zip there on 2026-12-06. test_installer_note_images.py reads the same set.
FOLDERS_EARLIER_PACKAGES_SHIPPED = {
    "docs", "generic", "iconengines", "imageformats", "multimedia", "networkinformation", "ocr",
    "platforminputcontexts", "platforms", "protocol-profiles", "qml", "qmltooling", "styles",
    "texttospeech", "tls", "vectorimageformats",
}

@lru_cache(maxsize=1)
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


@lru_cache(maxsize=1)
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


def find_compiler():
    candidates = [shutil.which("ISCC.exe")] + [
        str(Path(os.environ.get(name, "")) / suffix / "ISCC.exe")
        for name, suffix in (("LOCALAPPDATA", "Programs/Inno Setup 6"),
                             ("ProgramFiles(x86)", "Inno Setup 6"))]
    compiler = next((name for name in candidates if name and Path(name).is_file()), None)
    if not compiler or os.name != "nt":
        raise unittest.SkipTest("Inno Setup compiler required for the isolated Windows installer")
    return compiler
