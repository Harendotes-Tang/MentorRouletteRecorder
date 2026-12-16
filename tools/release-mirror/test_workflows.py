#!/usr/bin/env python3
"""Configuration pins for the three GitCode mirror workflows.

These read workflow text; the mirror behaviour itself is tested in selftest.py and
test_prerelease.py. No network, no GitHub Actions runtime.
"""

from pathlib import Path
import unittest

WORKFLOWS = Path(__file__).resolve().parents[2] / ".github" / "workflows"
REPOSITORY_GUARD = "github.repository == 'Harendotes-Tang/MentorRouletteRecorder' && "
# Dependabot-triggered pushes and deletions run without Actions secrets. A scheduled
# run is never skipped, whoever GitHub names as its actor.
NOT_DEPENDABOT = " && (github.event_name == 'schedule' || github.actor != 'dependabot[bot]')"
SHARED_LOCK = "gitcode-mirror-${{ github.repository }}"
# RV4-3 (audit 2026-10-20): one lock for every mirror-release.yml run, whatever its trigger. A
# per-tag lock for release events let a catch-up run upload to the same tag at the same time.
RELEASE_LOCK = "gitcode-release-${{ github.repository }}"


def read(name: str) -> str:
    return (WORKFLOWS / name).read_text(encoding="utf-8").replace("\r\n", "\n")


def block_value(lines: list[str], header: str, key: str) -> str:
    """The value of `key` among the lines indented under `header`."""
    indent = len(header) - len(header.lstrip()) + 2
    prefix = " " * indent + key + ": "
    for line in lines[lines.index(header) + 1:]:
        if line.startswith(prefix):
            return line[len(prefix):]
        if line.strip() and len(line) - len(line.lstrip()) < indent:
            break
    raise AssertionError(f"{header.strip()} has no {key}")


def job_condition(name: str, job: str) -> str:
    lines = read(name).split("\n")
    return block_value(lines[lines.index("jobs:"):], "  " + job + ":", "if")


def concurrency_group(name: str) -> str:
    return block_value(read(name).split("\n"), "concurrency:", "group")


class DependabotTests(unittest.TestCase):
    def test_secret_jobs_skip_dependabot_pushes_and_deletions(self):
        for name, job in (("mirror-repository.yml", "mirror"), ("cleanup-mirror-branches.yml", "cleanup")):
            with self.subTest(workflow=name):
                condition = job_condition(name, job)
                self.assertTrue(condition.startswith(REPOSITORY_GUARD), condition)
                self.assertTrue(condition.endswith(NOT_DEPENDABOT), condition)

    def test_cleanup_still_ignores_tag_deletions(self):
        self.assertIn("(github.event_name != 'delete' || github.event.ref_type == 'branch')",
                      job_condition("cleanup-mirror-branches.yml", "cleanup"))


class TokenEnvironmentTests(unittest.TestCase):
    # Review 2026-12-16 (section 4.4): a push runs the workflow file of the pushed branch, and a
    # repository secret reaches every run, so anyone who could push a branch could read the GitCode
    # token. Every job that reads it names the gitcode-mirror environment, which the owner limits to
    # main and the release tags, and the repository mirror reacts to pushes to main only.
    ENVIRONMENT = "    environment:\n      name: gitcode-mirror\n      deployment: false\n"

    def test_every_job_that_reads_the_token_uses_the_restricted_environment(self):
        readers = [path.name for path in sorted(WORKFLOWS.glob("*.yml"))
                   if "secrets.GITCODE_MIRROR_TOKEN" in read(path.name)]
        self.assertEqual(["cleanup-mirror-branches.yml", "mirror-release.yml", "mirror-repository.yml"], readers)
        for name in readers:
            with self.subTest(workflow=name):
                text = read(name)
                self.assertEqual(1, text.count("\njobs:\n"))
                self.assertIn(self.ENVIRONMENT, text)

    def test_the_repository_mirror_runs_on_pushes_to_main_only(self):
        text = read("mirror-repository.yml")
        self.assertIn("\non:\n  push:\n    branches: [main]\n  workflow_dispatch:\n", text)


class ConcurrencyTests(unittest.TestCase):
    def test_every_release_mirror_run_holds_one_lock_apart_from_the_repository_mirror(self):
        self.assertEqual(concurrency_group("mirror-release.yml"), RELEASE_LOCK)
        self.assertNotEqual(RELEASE_LOCK, SHARED_LOCK)
        for name in ("mirror-repository.yml", "cleanup-mirror-branches.yml"):
            with self.subTest(workflow=name):
                self.assertEqual(concurrency_group(name), SHARED_LOCK)

    def test_the_shared_lock_comments_describe_the_single_release_lock(self):
        # N3-4 (audit 2026-11-03): RV4-3 replaced the per-tag release lock, but the comments above
        # the shared lock still said the release catch-up shares it and a release run locks its tag.
        for name in ("mirror-repository.yml", "cleanup-mirror-branches.yml"):
            with self.subTest(workflow=name):
                lines = read(name).split("\n")
                end = lines.index("concurrency:")
                start = end
                while start > 0 and lines[start - 1].startswith("#"):
                    start -= 1
                comment = " ".join(lines[start:end])
                self.assertNotIn("per-tag", comment)
                self.assertIn("gitcode-release-", comment)

    def test_no_mirror_run_is_cancelled_while_in_progress(self):
        for name in ("mirror-release.yml", "mirror-repository.yml", "cleanup-mirror-branches.yml"):
            with self.subTest(workflow=name):
                self.assertEqual(block_value(read(name).split("\n"), "concurrency:", "cancel-in-progress"), "false")

    def test_release_ref_sync_retries_once_after_losing_a_lease_race(self):
        # No run of this workflow is serialized with the repository mirror.
        command = "python tools/release-mirror/sync_refs.py --repo MentorRouletteRecorder"
        self.assertIn(f"run: {command} || {{ sleep 30; {command}; }}", read("mirror-release.yml"))


class ReleaseWorkflowTests(unittest.TestCase):
    def test_release_workflow_subscribes_to_edits_and_runs_its_tests_from_main(self):
        text = read("mirror-release.yml")
        self.assertIn("\n  release:\n    types: [published, edited]\n", text)
        self.assertNotIn("!github.event.release.prerelease", text)
        for test in ("selftest.py", "test_prerelease.py"):
            self.assertIn("python tools/release-mirror/" + test, text)
        self.assertIn("ref: main", text)
        self.assertIn("timeout-minutes: 360", text)
        self.assertIn("timeout-minutes: 330", text)

    def test_a_change_of_the_rewrite_map_reruns_the_jobs_that_read_it(self):
        # N3-1 (audit 2026-12-06): validate_source and the cleanup plan's test read
        # scripts/rewritten-commits.txt, which lies outside tools/release-mirror/.
        for name, path in (("mirror-release.yml", "scripts/rewritten-commits.txt"),
                           ("cleanup-mirror-branches.yml", "scripts/rewritten-commits.txt"),
                           ("cleanup-mirror-branches.yml", "tools/release-mirror/sync_release.py")):
            with self.subTest(workflow=name, path=path):
                self.assertIn(f"      - '{path}'\n", read(name))


if __name__ == "__main__":
    unittest.main(verbosity=2)
