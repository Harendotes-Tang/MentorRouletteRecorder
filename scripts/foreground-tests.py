"""Transfer fixed native Qt test requests and results over a private runner share."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time
import uuid
import winreg


ROOT = Path(__file__).resolve().parents[1]
CASES = {
    "MentorRecorderRecordingWarningWindowNative_nativeWarningKeepsTheOtherWindowForeground":
        ("visible-behind-game", "hidden", "minimized"),
    "MentorRecorderRecoveryUiNative_automaticNativeWindowDoesNotStealForeground": ("",),
}
# Read the active Windows name locally, independent of inherited environment variables.
with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE,
                    r"SYSTEM\CurrentControlSet\Control\ComputerName\ActiveComputerName") as key:
    HOST = winreg.QueryValueEx(key, "ComputerName")[0].casefold()


class NativeFailure(ValueError):
    """The worker ran the test but did not get a clean Qt result."""


def fingerprint(binary: Path) -> str:
    # Both suites load Main.qml from an absolute path compiled into the binary.
    qml = ROOT / "src/Desktop/qml"
    if not (qml / "Main.qml").is_file():
        raise ValueError("Missing Main.qml")
    tree = hashlib.sha256(qml.as_posix().casefold().encode())
    for path in sorted(qml.rglob("*")):
        if path.is_file():
            tree.update(path.relative_to(qml).as_posix().encode() + b"\0")
            tree.update(hashlib.sha256(path.read_bytes()).digest())
    return hashlib.sha256(binary.read_bytes()).hexdigest() + "/" + tree.hexdigest()


def check_log(test: str, log: str) -> None:
    suite, slot = test[len("MentorRecorder"):].split("Native_", 1)
    rows = ["initTestCase()", *(f"{slot}({tag})" for tag in CASES[test]), "cleanupTestCase()"]
    passed = re.findall(r"^PASS\s*:\s*(.*?)\r?$", log, re.M)
    totals = re.findall(r"^Totals:\s*(.*)", log, re.M)
    if (passed != [f"{suite}Tests::{row}" for row in rows] or len(totals) != 1
            or not totals[0].startswith(f"{len(rows)} passed, 0 failed, 0 skipped, 0 blacklisted,")
            or re.search(r"^(?:SKIP|FAIL!|XFAIL|XPASS)\s*:", log, re.M)):
        raise NativeFailure(f"Missing or invalid Qt rows for {test}")


def publish(path: Path, message: dict) -> None:
    # Same-directory rename on Windows publishes a complete file without replacing a result.
    temp = path.with_suffix("." + uuid.uuid4().hex + ".tmp")
    try:
        with temp.open("x", encoding="utf-8") as stream:
            json.dump(message, stream, ensure_ascii=False)
        temp.rename(path)
    finally:
        temp.unlink(missing_ok=True)


def read_message(path: Path) -> dict:
    if path.is_symlink():
        raise ValueError("Invalid message link")
    with path.open("rb") as stream:
        data = stream.read(1024 * 1024 + 1)
    if len(data) > 1024 * 1024:
        raise ValueError("Oversized test message")
    obj = json.loads(data)
    if not isinstance(obj, dict):
        raise ValueError("Invalid test message")
    return obj


def submit(share: Path, machine: str, test: str, binary: Path, log: Path) -> None:
    if not machine or machine == HOST or test not in CASES:
        raise ValueError("A separate designated Windows machine is required")
    prefix = share / uuid.uuid4().hex
    job = {"version": 1, "id": prefix.name, "test": test, "machine": machine,
           "client": HOST, "fingerprint": fingerprint(binary)}
    request = prefix.with_suffix(".request")
    result = prefix.with_suffix(".result")
    publish(request, job)
    start = time.monotonic()
    try:
        while not result.exists():
            elapsed = time.monotonic() - start
            # Once claimed, allow for SMB visibility delays when the worker publishes its result.
            if elapsed >= 145 or (elapsed >= 10 and request.exists()):
                raise TimeoutError(f"No timely response from {machine}")
            time.sleep(0.2)
        reply = read_message(result)
        if (reply.get("job") != job or reply.get("worker") != machine
                or not isinstance(reply.get("log"), str)):
            raise ValueError("Mismatched worker response")
        log.write_bytes(reply["log"].encode("utf-8"))
        if reply.get("status") == "failed":
            raise NativeFailure(f"Native test failed on {machine}: {reply.get('reason', 'unknown')}")
        if reply.get("status") != "passed":
            raise ValueError(f"Worker could not verify {test}: {reply.get('reason', 'unknown')}")
        check_log(test, reply["log"])
        if fingerprint(binary) != job["fingerprint"]:
            raise ValueError("Local test input changed during execution")
        print(f"Verified {test} on {machine} ({prefix.name})")
    finally:
        request.unlink(missing_ok=True)
        result.unlink(missing_ok=True)


def run_request(path: Path, build: Path) -> None:
    if not re.fullmatch(r"[a-f0-9]{32}\.request", path.name):
        return
    if abs(time.time() - path.stat().st_mtime) > 15:
        return
    job = read_message(path)
    test = job.get("test")
    if (set(job) != {"version", "id", "test", "machine", "client", "fingerprint"}
            or job["version"] != 1 or job["id"] != path.stem or job["machine"] != HOST
            or not isinstance(job["client"], str) or not job["client"] or job["client"].casefold() == HOST
            or not isinstance(test, str) or test not in CASES):
        return

    # Only the two fixed QtTest functions can be selected. All paths and commands are local configuration.
    active = path.with_suffix(".active")
    path.rename(active)
    reply = {"worker": HOST, "job": job, "status": "incomplete", "log": "", "reason": "worker error"}
    try:
        directory = build / "tests/Desktop.Tests"
        binary = directory / "MentorRecorderDesktopShellTests.exe"
        if fingerprint(binary) != job["fingerprint"]:
            raise ValueError("Worker binary or QML differs")
        suite, slot = test[len("MentorRecorder"):].split("Native_", 1)
        with tempfile.TemporaryDirectory(prefix="mr-foreground-", dir=directory) as scratch:
            qt_log = Path(scratch) / "test.qtlog.txt"
            env = dict(os.environ, QT_QPA_PLATFORM="windows", MR_DISABLE_SHARED_FETCH="1",
                       MR_DISABLE_UPDATE_CHECK="1", MR_DISABLE_ONLINE_SPEECH="1",
                       MR_COLLECTOR_PATH=str(Path(scratch) / "no-such-collector.exe"),
                       MR_DATA_DIR=scratch, MR_TEST_SETTINGS_SCOPE="ctest-" + test)
            # QtTest parses the log argument as a narrow string. Keep the build
            # directory (which may contain non-ASCII characters) out of that argument.
            relative_log = qt_log.relative_to(directory)
            try:
                run = subprocess.run([str(binary), suite, slot, "-o", f"{relative_log},txt"],
                                     cwd=directory, env=env, timeout=120, check=False)
            except subprocess.TimeoutExpired:
                raise NativeFailure("Qt test timed out after 120 seconds") from None
            finally:
                if qt_log.is_file():
                    reply["log"] = qt_log.read_text(encoding="utf-8")
        if fingerprint(binary) != job["fingerprint"]:
            raise ValueError("Worker test input changed during execution")
        if run.returncode:
            raise NativeFailure(f"Qt test exit {run.returncode}")
        check_log(test, reply["log"])
        reply.update(status="passed", reason="")
    except NativeFailure as error:
        reply.update(status="failed", reason=str(error))
    except ValueError as error:
        reply["reason"] = str(error)
    except (OSError, subprocess.SubprocessError) as error:
        print(error, file=sys.stderr)
    try:
        publish(path.with_suffix(".result"), reply)
    finally:
        active.unlink(missing_ok=True)


def check_local_input(path: Path, share: Path) -> None:
    resolved = path.resolve()
    if (not path.is_absolute() or resolved.drive.startswith("\\\\")
            or resolved.is_relative_to(share) or share.is_relative_to(resolved)):
        raise ValueError(f"Preinstall {path} locally, separate from the shared queue")


def configure_runtime(share: Path) -> None:
    """Mirror CTest's Qt and MinGW paths using only the worker's local configuration."""
    qt = Path(os.getenv("MR_QT_PREFIX", ""))
    mingw = Path(os.getenv("MR_MINGW_BIN", ""))
    if not qt.is_absolute() or not mingw.is_absolute():
        raise ValueError("Set MR_QT_PREFIX and MR_MINGW_BIN to local SDK paths")
    for directory in (qt, mingw):
        check_local_input(directory, share)
    for required in (qt / "bin/Qt6Core.dll", qt / "plugins/platforms/qwindows.dll",
                     qt / "qml/QtQuick/qmldir", mingw / "libstdc++-6.dll"):
        if not required.is_file():
            raise ValueError(f"Missing worker runtime: {required}")
    os.environ.update(PATH=os.pathsep.join([str(mingw), str(qt / "bin"), os.environ["PATH"]]),
                      QT_PLUGIN_PATH=str(qt / "plugins"), QML_IMPORT_PATH=str(qt / "qml"))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--share", type=Path, required=True)
    parser.add_argument("--machine", required=True, type=str.casefold)
    parser.add_argument("--serve", action="store_true")
    parser.add_argument("--build", type=Path, default=Path(os.getenv("MR_BUILD_DIR") or ROOT / "build"))
    parser.add_argument("--test", choices=CASES)
    parser.add_argument("--binary", type=Path)
    parser.add_argument("--log", type=Path)
    args = parser.parse_args()
    if not args.share.is_absolute() or not args.share.is_dir():
        parser.error("Provide an existing dedicated share with restricted write access")
    if not args.serve:
        if not all((args.test, args.binary, args.log)):
            parser.error("Expected --test, --binary and --log")
        submit(args.share, args.machine, args.test, args.binary, args.log)
        return 0

    if os.name != "nt" or args.machine != HOST or os.getenv("SESSIONNAME", "").lower() in ("", "services"):
        parser.error("Start the worker inside the dedicated Windows machine's interactive session")
    import msvcrt
    build = args.build.resolve()
    share = args.share.resolve()
    suite_dir = build / "tests/Desktop.Tests"
    binary = suite_dir / "MentorRecorderDesktopShellTests.exe"
    for local in (ROOT, ROOT / "src/Desktop/qml", build, binary):
        check_local_input(local, share)
    configure_runtime(share)
    if not binary.is_file():
        parser.error("Missing preinstalled shell test executable")
    # Prevent two workers using the same build from overlapping native window tests.
    lock = (suite_dir / "foreground-worker.lock").open("a+b")
    lock.seek(0)
    msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
    print(f"Serving native foreground tests on {HOST}. Ctrl+C to stop.", flush=True)
    while True:
        for path in args.share.glob("*.request"):
            try:
                run_request(path, build)
            except (OSError, ValueError, RecursionError) as error:
                print(error, file=sys.stderr)
        time.sleep(0.25)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except NativeFailure as exc:
        print(exc, file=sys.stderr)
        sys.exit(3)
    except (ValueError, OSError) as exc:
        sys.exit(str(exc))

