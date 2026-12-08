"""Validate the disposable checkout before a publisher can change it."""

import os
from pathlib import Path
import subprocess
import sys

PUBLIC_REPO = "Harendotes-Tang/MentorRecorder-Calibrations"
CHECKOUT_PATH = "calibration-checkout"
ERROR = "Use the dedicated GitHub Actions checkout of the public calibration repository."


def require_checkout(*workflows):
    """Return the public repository name after checking the runner, workflow and Git root."""
    repo = os.environ.get("GITHUB_REPOSITORY", "")
    workspace = os.environ.get("GITHUB_WORKSPACE")
    workflow_path, _, ref = os.environ.get("GITHUB_WORKFLOW_REF", "").partition("@")
    if (os.environ.get("CI") != "true" or os.environ.get("GITHUB_ACTIONS") != "true"
            or repo.casefold() != PUBLIC_REPO.casefold() or os.environ.get("GH_REPO") != repo
            or not workspace or not Path(workspace).is_absolute() or not ref
            or workflow_path not in {f"{repo}/.github/workflows/{name}.yml" for name in workflows}):
        raise RuntimeError(ERROR)

    checkout = Path(workspace).resolve() / CHECKOUT_PATH
    if Path.cwd().resolve() != checkout:
        raise RuntimeError(ERROR)

    def git(*args):
        result = subprocess.run(("git", *args), capture_output=True, encoding="utf-8", timeout=15)
        if result.returncode:
            raise RuntimeError(ERROR)
        return result.stdout.strip()

    root, git_dir = git("rev-parse", "--show-toplevel", "--absolute-git-dir").splitlines()
    if (Path(root).resolve() != checkout or Path(git_dir).resolve() != checkout / ".git"
            or git("symbolic-ref", "HEAD") != "refs/heads/main"
            or git("config", "--local", "--get", "remote.origin.url").casefold() != f"https://github.com/{repo}".casefold()):
        raise RuntimeError(ERROR)
    return repo


if __name__ == "__main__":
    try:
        require_checkout("publish-calibration")
    except (RuntimeError, OSError, ValueError, subprocess.SubprocessError):
        sys.exit(ERROR)
