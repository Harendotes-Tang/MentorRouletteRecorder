"""Stage generator outputs beside their destinations and roll back failed replacements."""

import os
from pathlib import Path
import secrets
import stat


def _stage(target, prefix, body):
    # os.open applies the caller's umask to new outputs. A replacement inherits the
    # existing file's access bits, including when a backup is moved back on rollback.
    try:
        access = stat.S_IMODE(target.stat().st_mode) & 0o777
    except FileNotFoundError:
        access = None
    path = target.with_name(prefix + secrets.token_hex(16))
    flags = os.O_CREAT | os.O_EXCL | os.O_WRONLY | getattr(os, "O_BINARY", 0)
    handle = os.open(path, flags, 0o666 if access is None else 0o600)
    try:
        with os.fdopen(handle, "wb") as stream:
            stream.write(body)
            stream.flush()
            if access is not None and os.name == "posix":
                os.fchmod(stream.fileno(), access)
            os.fsync(stream.fileno())
    except BaseException:
        path.unlink(missing_ok=True)
        raise
    return path


def write_files(files):
    """Replace a mapping of paths to bytes after all contents and needed backups are staged.

    Each replacement is atomic. For a group, a failed replacement restores the files already
    replaced. If restoring a file also fails, its backup remains available beside it.
    """
    staged = {}
    backups = {}
    replaced = []
    retained = set()
    try:
        for name, body in files.items():
            target = Path(name)
            target.parent.mkdir(parents=True, exist_ok=True)
            staged[target] = _stage(target, ".new_", body)

        if len(staged) > 1:
            for target in staged:
                if target.exists():
                    backups[target] = _stage(target, ".old_", target.read_bytes())

        try:
            for target, temporary in staged.items():
                os.replace(temporary, target)
                replaced.append(target)
        except BaseException as error:
            failed = []
            for target in reversed(replaced):
                backup = backups.get(target)
                try:
                    if backup is None:
                        target.unlink()
                    else:
                        os.replace(backup, target)
                except OSError:
                    if backup is None:
                        failed.append(str(target))
                    else:
                        retained.add(backup)
                        failed.append(f"{target} (backup: {backup})")
            if failed:
                raise OSError("could not restore %s; run the generator again or restore the "
                              "listed backups" % ", ".join(failed)) from error
            raise
    finally:
        for path in (*staged.values(), *backups.values()):
            if path not in retained:
                path.unlink(missing_ok=True)
