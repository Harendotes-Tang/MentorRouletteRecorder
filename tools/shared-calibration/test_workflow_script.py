#!/usr/bin/env python3
"""The three shell scripts of the Action, run for real against local git repositories.

A bare repository stands in for GitHub, a stub ``gh`` records every call, and a pre-push hook in the
runner's clone lets a "maintainer" push first, so the start-again-from-the-new-main loop runs the way
a lost race happens on GitHub. Skipped when bash or git is missing; on Windows, bash is taken from Git
for Windows, never from WSL.
"""

from __future__ import annotations

from contextlib import chdir
import datetime as dt
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path
from unittest.mock import patch

import community_publish as community
import testsupport
import index as repo_index
import sharecode
import sync_public_repo
from workflow_checkout import CHECKOUT_PATH, PUBLIC_REPO

GH_STUB = """#!/usr/bin/env bash
printf '%s\\n' "$*" >> "$STUB_DIR/gh.log"
if [ -e "$STUB_DIR/fail-$1-$2-$3" ]; then
  exit 1
fi
if [ "$1" = issue ] && [ "$2" = view ]; then
  case "$*" in
    *labels*)
      if [ -e "$STUB_DIR/live-$3.json" ]; then cat "$STUB_DIR/live-$3.json"; else echo '{"state":"OPEN","labels":[]}'; fi ;;
    *)
      if [ -e "$STUB_DIR/state-$3" ]; then cat "$STUB_DIR/state-$3"; else echo OPEN; fi ;;
  esac
elif [ "$1" = issue ] && [ "$2" = comment ]; then
  if [ "$4" = --body-file ]; then cat "$5" >> "$STUB_DIR/comment-$3.md"; else printf '%s\\n' "$5" >> "$STUB_DIR/comment-$3.md"; fi
  issue_stub="$STUB_DIR/repos_$(printf '%s' "$GH_REPO" | tr '/' '_')_issues_$3.json"
  if [ -e "$issue_stub" ]; then
    python -c 'import json,sys; p=sys.argv[1]; d=json.load(open(p)); d["updated_at"]="2026-09-16T08:00:01Z"; open(p,"w").write(json.dumps(d))' "$issue_stub"
    if [ -e "$STUB_DIR/after-comment-$3.json" ]; then
      cp "$STUB_DIR/after-comment-$3.json" "$issue_stub"
    fi
  fi
elif [ "$1" = issue ] && [ "$2" = close ]; then
  echo CLOSED > "$STUB_DIR/state-$3"
elif [ "$1" = api ] && [ "$2" = --paginate ]; then
  cat "$STUB_DIR/open.json"
elif [ "$1" = api ]; then
  name="$(printf '%s' "$2" | tr '/' '_')"
  case "$2" in
    repos/*/issues/*)
      number="${2##*/}"
      count=0
      if [ -e "$STUB_DIR/reads-$number" ]; then read -r count < "$STUB_DIR/reads-$number"; fi
      count=$((count + 1))
      echo "$count" > "$STUB_DIR/reads-$number"
      if [ -e "$STUB_DIR/issue-$number-read-$count.json" ]; then
        cp "$STUB_DIR/issue-$number-read-$count.json" "$STUB_DIR/$name.json"
      fi
      if [ -e "$STUB_DIR/state-$number" ]; then
        python -c 'import json,sys; p=sys.argv[1]; d=json.load(open(p)); d["state"]=open(sys.argv[2]).read().strip().lower(); open(p,"w").write(json.dumps(d))' "$STUB_DIR/$name.json" "$STUB_DIR/state-$number"
      fi ;;
  esac
  if [ -e "$STUB_DIR/$name.json" ]; then cat "$STUB_DIR/$name.json"; else echo '{"message":"Not Found"}'; exit 1; fi
fi
"""

PRE_PUSH = """#!/usr/bin/env bash
cat > /dev/null
unset GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_PREFIX GIT_OBJECT_DIRECTORY GIT_ALTERNATE_OBJECT_DIRECTORIES GIT_QUARANTINE_PATH
if [ -n "${RACE_CLONE:-}" ] && [ ! -e "$RACE_CLONE.raced" ]; then
  : > "$RACE_CLONE.raced"
  git -C "$RACE_CLONE" push --quiet origin HEAD:main
fi
exit 0
"""


def _find_bash() -> str | None:
    if os.name != "nt":
        return shutil.which("bash")
    git = shutil.which("git")
    if git is None:
        return None
    for parent in list(Path(git).resolve().parents)[:3]:
        candidate = parent / "bin" / "bash.exe"
        if candidate.is_file():
            return str(candidate)
    return None


BASH = _find_bash()
GIT = shutil.which("git")


def workflow_ref(name):
    return f"{PUBLIC_REPO}/.github/workflows/{name}.yml@refs/heads/main"


def _write_script(path: Path, text: str) -> None:
    path.write_bytes(text.encode("utf-8"))
    path.chmod(path.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)


@unittest.skipIf(BASH is None or GIT is None, "bash and git are needed to run the workflow scripts")
class WorkflowScriptTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="mr-workflow-", ignore_cleanup_errors=True)
        self.addCleanup(self._remove_tree)
        self.root = Path(self.temp.name)
        self.stub = self.root / "stub"
        self.stub.mkdir()
        bin_directory = self.root / "bin"
        bin_directory.mkdir()
        _write_script(bin_directory / "gh", GH_STUB)
        self.runner = self.root / "runner"
        self.runner.mkdir()
        workspace = self.root / "workspace"
        workspace.mkdir()
        config = self.root / "gitconfig"
        config.write_text("[user]\n\tname = Test\n\temail = test@example.invalid\n[init]\n\tdefaultBranch = main\n", encoding="utf-8")
        self.env = dict(os.environ)
        self.env.pop("PYTHONPATH", None)
        self.env.update(
            PATH=os.pathsep.join([str(bin_directory), str(Path(sys.executable).parent), os.environ.get("PATH", "")]),
            GIT_CONFIG_GLOBAL=str(config), GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_COUNT="0", GIT_TERMINAL_PROMPT="0",
            RUNNER_TEMP=self.runner.as_posix(), STUB_DIR=self.stub.as_posix(),
            GH_REPO=PUBLIC_REPO, GH_TOKEN="not-a-token", PYTHONUTF8="1",
            CI="true", GITHUB_ACTIONS="true", GITHUB_REPOSITORY=PUBLIC_REPO,
            GITHUB_WORKFLOW_REF=workflow_ref("publish-calibration"), GITHUB_WORKSPACE=workspace.as_posix(),
        )
        self.origin = self.root / "origin.git"
        self.git("init", "--quiet", "--bare", str(self.origin))
        seed = self.root / "seed"
        sync_public_repo.sync(seed)
        self.git("init", "--quiet", cwd=seed)
        self.git("add", "-A", cwd=seed)
        self.git("commit", "--quiet", "-m", "seed", cwd=seed)
        self.git("push", "--quiet", self.origin.as_posix(), "HEAD:refs/heads/main", cwd=seed)
        self.work = workspace / CHECKOUT_PATH
        remote = f"https://github.com/{PUBLIC_REPO}"
        self.git("config", "--file", str(config), f"url.{self.origin.as_posix()}.insteadOf", remote)
        self.git("clone", "--quiet", remote, str(self.work))

    def _remove_tree(self):
        def make_writable(function, path, _):
            os.chmod(path, stat.S_IWRITE)
            function(path)

        handler = {"onexc": make_writable} if sys.version_info >= (3, 12) else {"onerror": make_writable}
        shutil.rmtree(self.temp.name, **handler)
        self.temp.cleanup()

    def git(self, *args, cwd=None) -> subprocess.CompletedProcess:
        return subprocess.run([GIT, *args], cwd=cwd, env=self.env, check=True, capture_output=True, text=True, encoding="utf-8")

    def origin_show(self, spec: str) -> bytes:
        return subprocess.run([GIT, "--git-dir", str(self.origin), "show", spec], env=self.env, check=True, capture_output=True).stdout

    def origin_log(self) -> list:
        return [line.split(" ", 1) for line in self.git("--git-dir", str(self.origin), "log", "--format=%H %s", "main").stdout.splitlines()]

    def issue_stub(self, number):
        return self.stub / f"repos_{PUBLIC_REPO.replace('/', '_')}_issues_{number}.json"

    def submission(self, number, user_id, login, code, created="2020-01-01T00:00:00Z", with_account=True) -> tuple:
        issue = {"number": number, "state": "open", "title": "[共享校准] CN " + testsupport.BUILD,
                 "body": testsupport.issue_body(code), "labels": [{"name": "share-calibration"}],
                 "user": {"id": user_id, "login": login, "type": "User"}, "updated_at": "2026-09-16T08:00:00Z"}
        if with_account:
            account = {"id": user_id, "login": login, "type": "User", "created_at": created}
            (self.stub / ("users_%s.json" % login)).write_text(json.dumps(account), encoding="utf-8")
        self.issue_stub(number).write_text(json.dumps(issue, ensure_ascii=False), encoding="utf-8")
        event = self.root / ("event-%d.json" % number)
        event.write_text(json.dumps({"action": "opened", "issue": issue}, ensure_ascii=False), encoding="utf-8")
        self.set_live(number, ("share-calibration",))
        return issue, event

    def run_bash(self, script: str, *args, **env) -> subprocess.CompletedProcess:
        return subprocess.run([BASH, script, *args], cwd=self.work, env=dict(self.env, **env), capture_output=True,
                              text=True, encoding="utf-8", errors="replace", timeout=900)

    def dirty_checkout(self):
        (self.work / "index.json").write_bytes(b"staged change\n")
        self.git("add", "index.json", cwd=self.work)
        (self.work / "index.json").write_bytes(b"worktree change\n")
        (self.work / "untracked.txt").write_bytes(b"untracked change\n")
        return self.checkout_state()

    def checkout_state(self):
        return (self.git("rev-parse", "HEAD", cwd=self.work).stdout,
                self.git("show", ":index.json", cwd=self.work).stdout,
                (self.work / "index.json").read_bytes(), (self.work / "untracked.txt").read_bytes(),
                (self.work / ".git/config").read_bytes())

    def test_publication_and_sweep_refuse_an_ordinary_checkout_before_changing_it(self):
        _, event = self.submission(22, 125, "Test-Player", sharecode.encode(testsupport.payload()))
        for name in ("publish-22", "sweep"):
            (self.runner / name).mkdir()
            (self.runner / name / "keep.txt").touch()
        state = self.dirty_checkout()
        commands = (("tools/publish_issue.sh", event.as_posix()), ("tools/sweep_issues.sh",))
        for command in commands:
            for env in ({"GITHUB_ACTIONS": ""}, {"GITHUB_WORKSPACE": self.work.as_posix()},
                        {"GITHUB_WORKFLOW_REF": workflow_ref("evidence-calibration")}):
                with self.subTest(command=command, env=env):
                    failed = self.run_bash(*command, **env)
                    self.assertEqual(1, failed.returncode, failed.stderr)
                    self.assertIn("dedicated GitHub Actions checkout", failed.stderr)
                    self.assertEqual(state, self.checkout_state())
        self.assertEqual([], self.gh_calls())
        for name in ("publish-22", "sweep"):
            self.assertTrue((self.runner / name / "keep.txt").is_file())

    def test_community_quota_failure_retries_on_later_utc_edit_and_publishes_only_once(self):
        number, author = 24, 201
        identifier = "241ff32e-2e0f-4730-9f70-558a9308297b"
        draft = dict(schema_version=1, id=identifier, type="macro", content_id=4, region="CN",
                     language="zh-Hans", title="开场提醒", body="/p 开场 <t>", boss="", phase="", role="",
                     tags=[], game_version="7.3", links=[], source="")
        submission = dict(schema_version=1, consent=True, license="CC-BY-4.0", items=[draft], base_revisions={})
        issue = dict(number=number, state="open", title="Contribution", updated_at="2026-11-18T11:00:00Z",
                     user={"id": author, "type": "User", "login": "player-name"}, labels=[{"name": "community-failed"}],
                     body=community.MARKER + "\n\n```json\n" + json.dumps(submission) + "\n```")
        digest = community.fingerprint(issue)
        legacy = {"status": "failed", "detail": "This account has published 5 submissions today. Edit this Issue again tomorrow."}
        tally = {"2026-11-18": 5, "2026-11-19": 5}
        ledger = dict(schema_version=1, issues={str(number): community.ledger_record(issue, digest, legacy)}, daily={str(author): tally})
        bot = {"type": "Bot", "login": "github-actions[bot]"}
        issue_url = f"https://api.github.com/repos/{PUBLIC_REPO}/issues/{number}"
        comments = [dict(user=bot, issue_url=issue_url, body=community.receipt_marker(number, digest) + "\n" + community.receipt(legacy))]
        events = [[], []]
        event_reads = 0
        events_outage = False
        comment_outage = False
        checked = community.checked

        def rename(actor, created_at):
            return dict(event="renamed", actor=actor, created_at=created_at,
                        rename={"from": "Previous title", "to": "Edited title"})

        def api(repo, route, *args):
            nonlocal event_reads
            self.assertEqual(PUBLIC_REPO, repo)
            if route.startswith("issues?"):
                return [issue]
            if route.startswith("issues/comments?"):
                return comments
            if route.startswith(f"issues/{number}/comments?"):
                return [comments]
            if route == f"issues/{number}/events?per_page=100":
                self.assertEqual(("--paginate", "--slurp"), args)
                event_reads += 1
                if events_outage:
                    raise subprocess.CalledProcessError(1, ("gh", "api", route))
                return events
            self.assertEqual(f"issues/{number}", route)
            return issue

        def command(*args, **kwargs):
            if args[0] == "git":
                return checked(*args, **kwargs)
            if args[:3] == ("gh", "issue", "comment"):
                if comment_outage:
                    raise subprocess.CalledProcessError(1, args)
                comments.append(dict(user=bot, issue_url=issue_url, body=args[-1]))
            else:
                self.assertEqual(("gh", "issue", "edit"), args[:3])
                flag, label = args[-2:]
                if flag == "--add-label":
                    issue["labels"].append({"name": label})
                else:
                    issue["labels"].remove({"name": label})

        env = self.env | {"GITHUB_WORKFLOW_REF": workflow_ref("publish-community-content")}
        run = subprocess.run

        def run_in_checkout(args, **kwargs):
            return run(args, env=env, **kwargs)

        with chdir(self.work), patch.object(os, "environ", env), patch.object(subprocess, "run", run_in_checkout), \
                patch.object(community, "api", api), patch.object(community, "checked", command):
            community.write(community.LEDGER, ledger)
            community.git("add", "--", community.LEDGER.as_posix())
            community.git("commit", "-m", "Seed legacy quota failure")
            community.git("push", "origin", "HEAD:main")
            original_head = community.git("rev-parse", "HEAD")

            issue.update(title="Same UTC day", updated_at="2026-11-18T23:59:59Z")
            events[0].append(rename(issue["user"], issue["updated_at"]))
            community.process(PUBLIC_REPO, number)
            self.assertEqual(original_head, community.git("rev-parse", "HEAD"))
            self.assertEqual(1, len(comments))
            self.assertEqual(0, event_reads)

            issue["updated_at"] = "2026-11-19T00:00:00Z"  # A comment has no corresponding rename event.
            community.sweep(PUBLIC_REPO)
            self.assertEqual(original_head, community.git("rev-parse", "HEAD"))

            issue.update(title="Maintainer edit", updated_at="2026-11-19T00:00:01Z")
            events[0].extend((rename({"id": 307, "type": "User"}, "2026-11-19T00:00:00Z"),
                              rename({"id": 41898282, "type": "Bot"}, "2026-11-19T00:00:01Z"),
                              {"event": "labeled", "actor": issue["user"], "created_at": issue["updated_at"]}))
            community.sweep(PUBLIC_REPO)
            self.assertEqual(original_head, community.git("rev-parse", "HEAD"))
            self.assertEqual(1, len(comments))

            issue.update(title="Retry at midnight", updated_at="2026-11-20T00:00:00Z")
            events[0].extend({"event": "labeled"} for _ in range(100 - len(events[0])))
            events[1].append(rename(issue["user"], "2026-11-19T00:00:02Z"))
            events_outage = True
            with self.assertRaisesRegex(RuntimeError, f"Community issues to retry: \\[{number}\\]"):
                community.sweep(PUBLIC_REPO)
            self.assertEqual(original_head, community.git("rev-parse", "HEAD"))
            events_outage = False
            comment_outage = True
            with self.assertRaisesRegex(RuntimeError, f"Community issues to retry: \\[{number}\\]"):
                community.sweep(PUBLIC_REPO)
            comment_outage = False
            community.sweep(PUBLIC_REPO)
            _, loaded, entries = community.load()
            self.assertEqual({}, entries)
            self.assertEqual(community.DAILY_LIMIT, loaded["issues"][str(number)]["result"]["reason"])
            self.assertEqual(community.receipt_marker(number, digest, 2), community.bot_comment_header(comments[-1]))
            self.assertEqual(2, len(comments))

            issue.update(title="Try again", updated_at="2026-11-21T00:00:00Z")
            events[1].append(rename(issue["user"], "2026-11-20T00:00:00Z"))
            community.process(PUBLIC_REPO, number)
            published_head = community.git("rev-parse", "HEAD")
            issue.update(title="Later edit after success", updated_at="2026-11-22T00:00:00Z")
            previous_reads = event_reads
            community.sweep(PUBLIC_REPO)
            community.process(PUBLIC_REPO, number)
            self.assertEqual(previous_reads, event_reads)
            self.assertEqual(published_head, community.git("rev-parse", "HEAD"))
            self.assertEqual(3, len(comments))
            self.assertEqual(community.receipt_marker(number, digest, 3), community.bot_comment_header(comments[-1]))
            index, loaded, entries = community.load()
            self.assertEqual({identifier}, set(entries))
            self.assertEqual(1, index["generation"])
            self.assertEqual(tally | {"2026-11-20": 1}, loaded["daily"][str(author)])
            self.assertEqual([{"name": "community-published"}], issue["labels"])

            # Reverting to the original body after a successful edit can now fail at the
            # daily limit. Neither of the old success/failure receipts should mask it.
            original_body = issue["body"]
            issue["body"] = original_body.replace(json.dumps(draft["title"]), '"Second"')
            self.assertNotEqual(original_body, issue["body"])
            community.process(PUBLIC_REPO, number)
            issue["body"] = original_body
            comment_outage = True
            with patch.object(community, "MAX_ACCOUNT_DAILY", 1), self.assertRaises(subprocess.CalledProcessError):
                community.process(PUBLIC_REPO, number)
            comment_outage = False
            community.sweep(PUBLIC_REPO)
            community.sweep(PUBLIC_REPO)
            community.process(PUBLIC_REPO, number)
            _, loaded, entries = community.load()
            self.assertEqual("Second", entries[identifier]["title"])
            self.assertEqual(5, len(comments))
            self.assertEqual(community.receipt_marker(number, digest, 5), community.bot_comment_header(comments[-1]))
            self.assertIn("tomorrow", comments[-1]["body"])
            self.assertEqual(community.DAILY_LIMIT, loaded["issues"][str(number)]["result"]["reason"])

    def gh_calls(self) -> list:
        log = self.stub / "gh.log"
        return log.read_text(encoding="utf-8").splitlines() if log.exists() else []

    def comment(self, number: int) -> str:
        return (self.stub / ("comment-%d.md" % number)).read_text(encoding="utf-8")

    def edited_submission(self, issue, code, *, at_read=None, after_comment=False):
        current = dict(issue, body=testsupport.issue_body(code), updated_at="2026-09-16T08:00:02Z")
        number = issue["number"]
        name = ("after-comment-%d.json" % number if after_comment else
                "issue-%d-read-%d.json" % (number, at_read) if at_read is not None else
                self.issue_stub(number).name)
        (self.stub / name).write_text(json.dumps(current), encoding="utf-8")
        return current

    def active_shas(self):
        state = repo_index.read_index(self.origin_show("main:index.json"))
        return [entry["code_sha256"] for entry in state.entries if not entry["revoked"]]

    def failed_snapshot(self, issue):
        work = self.runner / ("publish-%d" % issue["number"])
        work.mkdir()
        (work / "live.json").write_text(json.dumps(issue), encoding="utf-8")
        return work

    def run_failure_fallback(self, number):
        # Run the exact Bash block shipped in the workflow, rather than a duplicate test version.
        workflow = self.work / ".github" / "workflows" / "publish-calibration.yml"
        lines = workflow.read_text(encoding="utf-8").splitlines()
        step = lines.index("      - name: Tell the submitter that the workflow failed")
        start = lines.index("        run: |", step) + 1
        end = start
        while end < len(lines) and (not lines[end].strip() or lines[end].startswith("          ")):
            end += 1
        script = self.root / "failure-fallback.sh"
        _write_script(script, textwrap.dedent("\n".join(lines[start:end])) + "\n")
        return self.run_bash(script.as_posix(), ISSUE_NUMBER=str(number))

    def test_failure_fallback_answers_an_unchanged_submission_only_once(self):
        issue, _ = self.submission(35, 4242, "Octo-Cat", sharecode.encode(testsupport.payload()))
        work = self.failed_snapshot(issue)

        completed = self.run_failure_fallback(35)

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("issue edit 35 --add-label needs-maintainer", self.gh_calls())
        self.assertTrue((work / "replied").exists())
        self.assertEqual(1, self.comment(35).count("自动发布没有完成"))
        completed = self.run_failure_fallback(35)
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual(1, self.comment(35).count("自动发布没有完成"))

    def test_failure_fallback_cannot_answer_or_label_an_edit_after_the_failed_decision(self):
        issue, event = self.submission(36, 4242, "Octo-Cat", sharecode.encode(testsupport.payload()))
        self.failed_snapshot(issue)
        latest = testsupport.payload("MARKER_OFFSET", 2)
        self.edited_submission(issue, sharecode.encode(latest))

        completed = self.run_failure_fallback(36)

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertFalse(any(call.startswith(("issue comment 36", "issue edit 36")) for call in self.gh_calls()))
        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual([sharecode.code_sha256(latest)], self.active_shas())

    def test_failure_fallback_rechecks_after_its_comment_before_labelling(self):
        issue, _ = self.submission(37, 4242, "Octo-Cat", sharecode.encode(testsupport.payload()))
        self.failed_snapshot(issue)
        self.edited_submission(issue, sharecode.encode(testsupport.payload("MARKER_OFFSET", 2)), after_comment=True)

        completed = self.run_failure_fallback(37)

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("自动发布没有完成", self.comment(37))
        self.assertFalse(any(call.startswith("issue edit 37") for call in self.gh_calls()))

    def test_failure_fallback_leaves_missing_or_unreadable_snapshots_unanswered(self):
        issue, _ = self.submission(38, 4242, "Octo-Cat", sharecode.encode(testsupport.payload()))
        # A failure before the main script recorded its Issue, then a partial/corrupt snapshot.
        self.assertEqual(0, self.run_failure_fallback(38).returncode)
        work = self.failed_snapshot(issue)
        for contents in ("not JSON", '{"state":"open","labels":[{"name":"share-calibration"}]}'):
            (work / "live.json").write_text(contents, encoding="utf-8")
            completed = self.run_failure_fallback(38)
            self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertFalse(any(call.startswith(("issue comment 38", "issue edit 38")) for call in self.gh_calls()))

    def test_failure_fallback_leaves_an_unreadable_current_issue_unanswered(self):
        issue, _ = self.submission(39, 4242, "Octo-Cat", sharecode.encode(testsupport.payload()))
        self.failed_snapshot(issue)
        self.issue_stub(39).unlink()

        completed = self.run_failure_fallback(39)

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertFalse(any(call.startswith(("issue comment 39", "issue edit 39")) for call in self.gh_calls()))

    def test_five_failed_pushes_leave_an_open_maintainer_issue_and_fallback_does_not_reply_twice(self):
        _, event = self.submission(40, 4242, "Octo-Cat", sharecode.encode(testsupport.payload()))
        _write_script(self.work / ".git" / "hooks" / "pre-push", "#!/usr/bin/env bash\nexit 1\n")
        # Exercise all production retries without waiting for their network backoff in a local stub.
        _write_script(self.root / "bin" / "sleep", "#!/usr/bin/env bash\nexit 0\n")

        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())

        self.assertEqual(1, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual(5, completed.stdout.count("starting again from the new main"))
        self.assertEqual(["seed"], [subject for _, subject in self.origin_log()])
        self.assertIn("PUSH_FAILED", self.comment(40))
        self.assertNotIn("**已发布", self.comment(40))
        self.assertIn("issue edit 40 --add-label needs-maintainer", self.gh_calls())
        self.assertFalse(any(call.startswith("issue close 40") for call in self.gh_calls()))
        self.assertTrue((self.runner / "publish-40" / "replied").exists())
        before = self.comment(40), len(self.gh_calls())
        fallback = self.run_failure_fallback(40)
        self.assertEqual(0, fallback.returncode, fallback.stdout + fallback.stderr)
        self.assertEqual(before, (self.comment(40), len(self.gh_calls())))

    def test_a_queued_old_event_publishes_only_the_latest_body_and_redeliveries_do_nothing(self):
        old_payload, latest_payload = testsupport.payload("ANNOUNCEMENT", 1), testsupport.payload("MARKER_OFFSET", 2)
        issue, event = self.submission(31, 4242, "Octo-Cat", sharecode.encode(old_payload))
        current = self.edited_submission(issue, sharecode.encode(latest_payload))

        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual([sharecode.code_sha256(latest_payload)], self.active_shas())
        self.assertNotIn(sharecode.code_sha256(old_payload)[:12], self.comment(31))
        self.assertIn("issue close 31 --reason completed", self.gh_calls())
        before = self.origin_log(), self.comment(31)
        fresh_event = self.root / "event-31-edited.json"
        fresh_event.write_text(json.dumps({"action": "edited", "issue": current}), encoding="utf-8")
        for delivery in (event, fresh_event):
            completed = self.run_bash("tools/publish_issue.sh", delivery.as_posix())
            self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
            self.assertIn("nothing to do", completed.stdout)
        self.assertEqual(before, (self.origin_log(), self.comment(31)))

    def test_an_edit_before_push_discards_the_old_commits_and_restarts_from_current_contents(self):
        old_payload, latest_payload = testsupport.payload("ANNOUNCEMENT", 1), testsupport.payload("MARKER_OFFSET", 2)
        issue, event = self.submission(32, 4242, "Octo-Cat", sharecode.encode(old_payload))
        self.edited_submission(issue, sharecode.encode(latest_payload), at_read=2)

        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("changed before push", completed.stdout)
        self.assertEqual([sharecode.code_sha256(latest_payload)], self.active_shas())
        self.assertEqual(3, len(self.origin_log()), "only the latest code and its index reach main")
        self.assertNotIn(sharecode.code_sha256(old_payload)[:12], self.comment(32))

    def test_an_edit_after_push_prevents_the_old_reply_close_and_label(self):
        old_payload, latest_payload = testsupport.payload("ANNOUNCEMENT", 1), testsupport.payload("MARKER_OFFSET", 2)
        issue, event = self.submission(33, 4242, "Octo-Cat", sharecode.encode(old_payload))
        self.edited_submission(issue, sharecode.encode(latest_payload), at_read=3)

        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("changed before reply", completed.stdout)
        self.assertFalse(any(call.startswith(("issue comment 33", "issue close 33", "issue edit 33")) for call in self.gh_calls()))
        self.assertEqual([sharecode.code_sha256(old_payload)], self.active_shas())
        # Even redelivery of the original event takes the current Issue and replaces the old code.
        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual([sharecode.code_sha256(latest_payload)], self.active_shas())

    def test_an_edit_during_the_comment_cannot_close_or_answer_label_the_changed_issue(self):
        old_payload, latest_payload = testsupport.payload("ANNOUNCEMENT", 1), testsupport.payload("MARKER_OFFSET", 2)
        issue, event = self.submission(34, 4242, "Octo-Cat", sharecode.encode(old_payload))
        self.edited_submission(issue, sharecode.encode(latest_payload), after_comment=True)

        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("changed while replying", completed.stdout)
        self.assertFalse(any(call.startswith(("issue close 34", "issue edit 34")) for call in self.gh_calls()))
        self.assertTrue((self.runner / "publish-34" / "replied").exists())
        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual([sharecode.code_sha256(latest_payload)], self.active_shas())
        self.assertIn("issue close 34 --reason completed", self.gh_calls())

    def test_a_new_code_is_published_even_when_a_maintainer_pushes_first(self):
        other = self.root / "other"
        self.git("clone", "--quiet", self.origin.as_posix(), str(other))
        (other / "README.md").write_bytes((other / "README.md").read_bytes() + b"\nmaintainer edit\n")
        self.git("commit", "--quiet", "-am", "maintainer edit", cwd=other)
        _write_script(self.work / ".git" / "hooks" / "pre-push", PRE_PUSH)
        code = sharecode.encode(testsupport.payload("MARKER_OFFSET", 3))
        _, event = self.submission(7, 4242, "Octo-Cat", code)

        completed = self.run_bash("tools/publish_issue.sh", event.as_posix(), RACE_CLONE=other.as_posix())

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("attempt 1 of 5", completed.stdout)
        log = self.origin_log()
        self.assertEqual(["index: published", "calibration: add", "maintainer edit", "seed"],
                         [subject.rsplit(" CN ", 1)[0] for _, subject in log])
        entry = repo_index.read_index(self.origin_show("main:index.json")).entries[0]
        self.assertEqual(log[1][0], entry["commit"])
        self.assertEqual(code.encode("ascii"), self.origin_show("%s:%s" % (entry["commit"], entry["path"])))
        calls = self.gh_calls()
        for expected in (f"api repos/{PUBLIC_REPO}/issues/7", "api users/Octo-Cat", "issue edit 7 --add-label published",
                         "issue close 7 --reason completed"):
            self.assertIn(expected, calls)
        self.assertTrue(any(call.startswith("issue comment 7 --body-file ") for call in calls))
        self.assertIn("已发布", self.comment(7))
        self.assertTrue((self.runner / "publish-7" / "replied").exists())

    def test_a_sweep_answers_every_unanswered_submission_one_after_another(self):
        code = sharecode.encode(testsupport.payload("REPLY_STATE", 5))
        first, _ = self.submission(8, 1001, "first-player", code)
        second, _ = self.submission(9, 1002, "second-player", code)
        answered = dict(first, number=10, labels=[{"name": "share-calibration"}, {"name": "published"}])

        # Audit 2026-12-06 N1-2: the listing is reduced by `gh api --jq` to what `pending` reads, one array per
        # page, so Issue bodies no longer count toward its size cap. The stub returns that reduced shape.
        def listed(issue):
            return {"number": issue["number"], "state": issue["state"],
                    "labels": [{"name": label["name"]} for label in issue["labels"]]}

        (self.stub / "open.json").write_text(json.dumps([listed(first), listed(answered)]) + json.dumps([listed(second)]),
                                             encoding="utf-8")

        completed = self.run_bash("tools/sweep_issues.sh")

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual([2], [entry["submitters"] for entry in repo_index.read_index(self.origin_show("main:index.json")).entries])
        calls = self.gh_calls()
        listing = [call for call in calls if call.startswith("api --paginate ")]
        self.assertEqual(1, len(listing), calls)
        self.assertTrue(listing[0].startswith('api --paginate --jq map(select(has("pull_request") | not) | '
                                              '{number, state, labels: [.labels[]? | {name}]}) repos/'), listing[0])
        for field in ("body", "title", "user"):
            self.assertNotIn(field, listing[0])
        self.assertIn("issue close 8 --reason completed", calls)
        self.assertIn("issue close 9 --reason completed", calls)
        self.assertFalse(any(" 10 " in call for call in calls))
        self.assertIn("已发布", self.comment(8))
        self.assertIn("已计入", self.comment(9))

    def publish_code(self, number, user_id, login, payload) -> subprocess.CompletedProcess:
        _, event = self.submission(number, user_id, login, sharecode.encode(payload))
        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        return completed

    def test_a_disputing_code_tells_the_rival_issue_and_labels_both_and_an_agreeing_one_does_neither(self):
        """Plan section 20.4: the second code disagrees with the first on the match; the MARKER_OFFSET one on nothing."""
        shared = dict(zone_opcode=1001, territory_opcode=3001, job_opcode=4001)
        first, agreeing = testsupport.payload("ANNOUNCEMENT", 1), testsupport.payload("MARKER_OFFSET", 2, **shared)
        disputing = testsupport.payload("ANNOUNCEMENT", 3, **shared)
        self.publish_code(41, 4101, "first-player", first)
        self.publish_code(42, 4102, "second-player", agreeing)
        self.assertEqual([], [call for call in self.gh_calls() if "conflict" in call])

        self.publish_code(43, 4103, "third-player", disputing)

        calls = self.gh_calls()
        for expected in ("label create conflicting", "issue edit 43 --add-label conflicting",
                         "issue edit 41 --add-label conflicting", "issue edit 43 --add-label published"):
            self.assertIn(expected, calls)
        self.assertEqual(["issue comment 41 --body-file %s/publish-43/out/conflict-41.md" % self.runner.as_posix()],
                         [call for call in calls if "conflict-" in call])
        self.assertFalse(any(" 42 " in call and "conflict" in call for call in calls), "the agreeing code is left alone")
        self.assertIn("**提示：后来提交的校准码（Issue #43）与你这份在「匹配报文」上不一致。**", self.comment(41))
        self.assertIn("在「匹配报文」上不一致**（Issue #41）。", self.comment(43))
        self.assertNotIn("**提示", self.comment(42))
        marks = {entry["code_sha256"]: entry.get("conflicting")
                 for entry in repo_index.read_index(self.origin_show("main:index.json")).entries}
        self.assertEqual({sharecode.code_sha256(first): True, sharecode.code_sha256(agreeing): None,
                          sharecode.code_sha256(disputing): True}, marks)

        # One more account for the disputing code: its own issue is told and labelled, the closed rival is not
        # commented on or labelled again.
        before = len(calls)
        self.publish_code(46, 4106, "fourth-player", disputing)

        later = self.gh_calls()[before:]
        self.assertIn("issue edit 46 --add-label conflicting", later)
        self.assertIn("issue close 46 --reason completed", later)
        self.assertEqual([], [call for call in later if "conflict-" in call or call.startswith(("issue comment 41", "issue edit 41"))])
        # Written ＃41, not #41: a link would add one more cross-reference on issue 41's timeline per account.
        self.assertIn("在「匹配报文」上不一致**（Issue ＃41）。", self.comment(46))
        self.assertNotIn("#41", self.comment(46))
        self.assertEqual(1, self.comment(41).count("**提示：后来提交的校准码"))

    def test_a_notice_that_cannot_be_posted_is_only_a_warning(self):
        shared = dict(zone_opcode=1001, territory_opcode=3001, job_opcode=4001)
        self.publish_code(44, 4401, "first-player", testsupport.payload("ANNOUNCEMENT", 1))
        (self.stub / "fail-issue-comment-44").touch()
        (self.stub / "fail-issue-edit-44").touch()

        completed = self.publish_code(45, 4402, "second-player", testsupport.payload("ANNOUNCEMENT", 3, **shared))

        self.assertIn("::warning::issue #44: could not leave the notice about issue #45", completed.stdout)
        self.assertIn("::warning::issue #44: could not add the conflicting label", completed.stdout)
        calls = self.gh_calls()
        self.assertIn("issue close 45 --reason completed", calls)
        self.assertIn("issue edit 45 --add-label conflicting", calls)

    def run_notify_conflicts(self, number, out) -> subprocess.CompletedProcess:
        """The shipped `py` and `notify_conflicts` functions of publish_issue.sh, run alone against ``out``."""
        lines = (self.work / "tools" / "publish_issue.sh").read_text(encoding="utf-8").splitlines()
        functions = []
        for name in ("py() {", "notify_conflicts() {"):
            start = lines.index(name)
            end = lines.index("}", start)
            functions += lines[start:end + 1]
        script = self.root / "notify-conflicts.sh"
        _write_script(script, "#!/usr/bin/env bash\nset -euo pipefail\n" + "\n".join(functions) +
                      '\nnotify_conflicts "$1" "$2"; exit "$?"\n')
        return self.run_bash(script.as_posix(), str(number), out.as_posix())

    def test_conflict_notices_that_cannot_be_read_are_only_a_warning(self):
        out = self.root / "tampered"
        out.mkdir()
        (out / "conflict-41.md").write_text("never posted\n", encoding="utf-8")
        for result in ({"conflict_label": "conflicting", "conflict_issues": "41; rm -rf /"},
                       {"conflict_label": "needs-maintainer", "conflict_issues": "41"}, None):
            with self.subTest(result=result):
                target = out / "result.json"
                if result is None:
                    target.unlink()
                else:
                    target.write_text(json.dumps(result), encoding="utf-8")
                completed = self.run_notify_conflicts(50, out)
                self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
                self.assertIn("::warning::issue #50: the conflict notices could not be read; nobody was told", completed.stdout)
        self.assertEqual([], self.gh_calls())

    def test_a_submission_changed_before_the_reply_tells_no_rival(self):
        shared = dict(zone_opcode=1001, territory_opcode=3001, job_opcode=4001)
        self.publish_code(47, 4701, "first-player", testsupport.payload("ANNOUNCEMENT", 1))
        before = len(self.gh_calls())
        issue, event = self.submission(48, 4702, "second-player",
                                       sharecode.encode(testsupport.payload("ANNOUNCEMENT", 3, **shared)))
        self.edited_submission(issue, sharecode.encode(testsupport.payload("MARKER_OFFSET", 2, **shared)), at_read=3)

        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("changed before reply", completed.stdout)
        later = self.gh_calls()[before:]
        self.assertEqual([], [call for call in later if "conflict" in call or call.startswith(("issue comment", "issue edit"))])

    def test_a_refused_submission_is_answered_and_closed_without_touching_main(self):
        young = (dt.datetime.now(dt.timezone.utc) - dt.timedelta(days=5)).strftime("%Y-%m-%dT%H:%M:%SZ")
        _, event = self.submission(11, 3003, "new-player", sharecode.encode(testsupport.payload()), created=young)

        completed = self.run_bash("tools/publish_issue.sh", event.as_posix())

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual(["seed"], [subject for _, subject in self.origin_log()])
        calls = self.gh_calls()
        self.assertIn("issue edit 11 --add-label rejected", calls)
        self.assertIn("issue close 11 --reason not planned", calls)
        self.assertIn("没有受理", self.comment(11))

    def test_a_share_issue_in_the_community_format_is_refused_once_by_the_sweep_and_closed(self):
        # Audit 2026-12-02 N1-1: the workflow starts no event job for a body with the community marker, so the
        # sweep answers it: one fixed refusal, `rejected`, closed as not planned. Before, it was skipped and stayed
        # open, and every edit queued another job in the publish-calibration group.
        issue, _ = self.submission(13, 5005, "mixed-player", sharecode.encode(testsupport.payload()))
        issue = dict(issue, body="<!-- mentor-recorder:community-content:v1 -->\n\n" + issue["body"])
        self.issue_stub(13).write_text(json.dumps(issue, ensure_ascii=False), encoding="utf-8")
        (self.stub / "open.json").write_text(json.dumps([issue]), encoding="utf-8")

        completed = self.run_bash("tools/sweep_issues.sh")

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual(["seed"], [subject for _, subject in self.origin_log()])
        calls = self.gh_calls()
        self.assertIn("issue close 13 --reason not planned", calls)
        self.assertIn("issue edit 13 --add-label rejected", calls)
        self.assertEqual(1, self.comment(13).count("不是共享校准码"))
        answered = dict(issue, state="closed", labels=[{"name": "share-calibration"}, {"name": "rejected"}])
        (self.stub / "open.json").write_text(json.dumps([answered]), encoding="utf-8")
        self.assertEqual(0, self.run_bash("tools/sweep_issues.sh").returncode)
        self.assertEqual(1, self.comment(13).count("不是共享校准码"), "answered once")

    def test_a_closed_issue_is_left_alone_and_a_failed_account_lookup_needs_a_maintainer(self):
        _, closed = self.submission(12, 4004, "closed-player", sharecode.encode(testsupport.payload()))
        self.set_live(12, ("share-calibration",), state="CLOSED")
        completed = self.run_bash("tools/publish_issue.sh", closed.as_posix())
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("nothing to do", completed.stdout)
        self.assertEqual([f"api repos/{PUBLIC_REPO}/issues/12"], self.gh_calls())
        self.assertEqual(["seed"], [subject for _, subject in self.origin_log()])

        _, unknown = self.submission(13, 5005, "ghost-player", sharecode.encode(testsupport.payload()), with_account=False)
        completed = self.run_bash("tools/publish_issue.sh", unknown.as_posix())
        self.assertEqual(1, completed.returncode, completed.stdout + completed.stderr)
        calls = self.gh_calls()
        self.assertIn("issue edit 13 --add-label needs-maintainer", calls)
        self.assertFalse(any(call.startswith("issue close 13") for call in calls))
        self.assertIn("维护者会处理", self.comment(13))
        self.assertTrue((self.runner / "publish-13" / "replied").exists())
        self.assertEqual(["seed"], [subject for _, subject in self.origin_log()])

    def test_a_submission_left_open_for_a_maintainer_is_not_answered_again_by_a_later_event(self):
        """ON1-5: the `labeled` event of the same issue, an edit, or a redelivery runs after the first answer."""
        code = sharecode.encode(testsupport.payload())
        issue, event = self.submission(14, 7007, "waiting-player", code, with_account=False)
        self.assertEqual(1, self.run_bash("tools/publish_issue.sh", event.as_posix()).returncode)
        self.assertEqual(1, self.comment(14).count("维护者会处理"))

        # GitHub now carries the label the first run added; the account would even resolve this time.
        self.set_live(14, ("share-calibration", "needs-maintainer"))
        account = {"id": 7007, "login": "waiting-player", "type": "User", "created_at": "2020-01-01T00:00:00Z"}
        (self.stub / "users_waiting-player.json").write_text(json.dumps(account), encoding="utf-8")
        edited = self.root / "event-14-edited.json"
        edited.write_text(json.dumps({"action": "edited", "issue": issue}, ensure_ascii=False), encoding="utf-8")
        for again in (event, edited):
            with self.subTest(again.name):
                completed = self.run_bash("tools/publish_issue.sh", again.as_posix())
                self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
                self.assertIn("nothing to do", completed.stdout)
        self.assertEqual(1, self.comment(14).count("维护者会处理"), "the submission was answered a second time")
        self.assertEqual(["seed"], [subject for _, subject in self.origin_log()], "nothing was published behind the maintainer's back")

    def report(self, number, body=None, labels=("calibration-report",)) -> Path:
        issue = {"number": number, "state": "open", "title": "[校准有误] CN " + testsupport.BUILD,
                 "body": testsupport.report_body() if body is None else body,
                 "labels": [{"name": name} for name in labels],
                 "user": {"id": 6006, "login": "worried-player", "type": "User"}}
        event = self.root / ("report-%d.json" % number)
        event.write_text(json.dumps({"action": "opened", "issue": issue}, ensure_ascii=False), encoding="utf-8")
        self.set_live(number, labels)
        return event

    def set_live(self, number, labels, state="OPEN") -> None:
        """What `gh issue view --json state,labels` will answer from now on: the issue as it is now."""
        live = {"state": state, "labels": [{"name": name} for name in labels]}
        (self.stub / ("live-%d.json" % number)).write_text(json.dumps(live), encoding="utf-8")
        path = self.issue_stub(number)
        if path.exists():
            issue = json.loads(path.read_text(encoding="utf-8"))
            issue.update(state=state.lower(), labels=live["labels"])
            path.write_text(json.dumps(issue), encoding="utf-8")

    def test_a_report_gets_both_labels_one_reply_and_is_left_open(self):
        completed = self.run_bash("tools/report_issue.sh", self.report(21).as_posix())

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual(["seed"], [subject for _, subject in self.origin_log()], "a report changes no file")
        calls = self.gh_calls()
        for expected in ("issue view 21 --json state,labels", "issue edit 21 --add-label calibration-report",
                         "issue edit 21 --add-label evidence-waiting",
                         "label create calibration-report", "label create evidence-waiting"):
            self.assertIn(expected, calls)
        self.assertFalse(any(call.startswith("issue close 21") for call in calls))
        self.assertIn("已自动归类为待补结构化证据，普通文字不计票", self.comment(21))
        self.assertEqual(1, self.comment(21).count("已自动归类"))

    def test_a_redelivered_event_cannot_answer_the_same_report_twice(self):
        """The event still remembers the labels of the moment it fired, so the live ones must decide."""
        event = self.report(24)
        self.assertEqual(0, self.run_bash("tools/report_issue.sh", event.as_posix()).returncode)
        self.assertEqual(1, self.comment(24).count("已自动归类"))

        # GitHub now has the label the first run added; the very same event is delivered again.
        self.set_live(24, ("calibration-report", "needs-maintainer"))
        completed = self.run_bash("tools/report_issue.sh", event.as_posix())

        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertIn("nothing to do", completed.stdout)
        self.assertEqual(1, self.comment(24).count("已自动归类"), "the report was answered a second time")

    def test_an_answered_report_is_left_alone_and_one_that_is_not_the_form_is_still_labelled(self):
        completed = self.run_bash("tools/report_issue.sh",
                                  self.report(22, labels=("calibration-report", "needs-maintainer")).as_posix())
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        self.assertEqual(["issue view 22 --json state,labels"], self.gh_calls())

        completed = self.run_bash("tools/report_issue.sh", self.report(23, body="我随便写的 $(whoami)").as_posix())
        self.assertEqual(0, completed.returncode, completed.stdout + completed.stderr)
        calls = self.gh_calls()
        self.assertIn("issue edit 23 --add-label evidence-waiting", calls)
        self.assertFalse(any(call.startswith("issue close 23") for call in calls))
        self.assertIn("没有读全报告的内容", self.comment(23))
        self.assertNotIn("whoami", self.comment(23))
        self.assertEqual(["seed"], [subject for _, subject in self.origin_log()])


if __name__ == "__main__":
    unittest.main()
