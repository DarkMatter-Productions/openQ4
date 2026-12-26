#!/usr/bin/env python3
"""Check which CI runs the macOS runner retry reruns, and its workflow's limits."""

from __future__ import annotations

import contextlib
import io
import re
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import Any
from unittest import mock


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "ci"))
sys.dont_write_bytecode = True

import retry_unacquired_macos as retry  # noqa: E402


NOW = datetime(2026, 12, 23, 18, 0, tzinfo=timezone.utc)


def expect(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def run(**changes: Any) -> dict[str, Any]:
    value = {
        "id": 1, "run_number": 10, "run_attempt": 1, "status": "completed", "conclusion": "failure",
        "event": "push", "head_branch": "main", "head_sha": "a" * 40,
        "head_repository": {"full_name": "org/openQ4", "owner": {"login": "org"}},
        "created_at": "2026-12-23T16:19:39Z",
    }
    value.update(changes)
    return value


def job(**changes: Any) -> dict[str, Any]:
    value = {"name": "macOS Metal", "conclusion": "cancelled", "labels": ["macos-15"], "runner_name": "", "steps": []}
    value.update(changes)
    return value


def validate_decisions() -> None:
    passed = job(name="Linux", conclusion="success", labels=["ubuntu-24.04"], runner_name="r", steps=[{}])
    intel = job(name="macOS Intel OpenGL", labels=["macos-15-intel"])
    expect(not retry.jobs_refusal([passed, job(), job(runner_name=None)]), "unacquired ARM64 macOS jobs must be retried")
    expect(not retry.jobs_refusal([passed, intel]), "an unacquired Intel macOS job alone must be retried")
    expect(
        not retry.jobs_refusal([passed, job(), job(runner_name=None), intel]),
        "unacquired ARM64 and Intel macOS jobs together must be retried",
    )
    for label, other in {
        "a real macOS failure": job(conclusion="failure", runner_name="r", steps=[{}]),
        "a macOS job cancelled while running": job(runner_name="r", steps=[{}]),
        "a Linux failure": job(name="Linux", conclusion="failure", labels=["ubuntu-24.04"], runner_name="r"),
        "an unacquired job on another image": job(labels=["windows-11-arm"]),
        "an unacquired job with extra labels": job(labels=["macos-15", "self-hosted"]),
        "an unacquired Intel job with extra labels": job(labels=["macos-15-intel", "self-hosted"]),
        "a timed-out job": job(conclusion="timed_out", runner_name="r"),
    }.items():
        expect(bool(retry.jobs_refusal([passed, job(), other])), f"{label} must block the retry")
    expect(bool(retry.jobs_refusal([])), "a run that never started a job must not be retried")

    expect(not retry.run_refusal(run(), NOW), "a recent failed run must be eligible")
    expect(not retry.run_refusal(run(run_attempt=retry.MAX_ATTEMPTS - 1), NOW), "the last allowed attempt must run")
    for label, value in {
        "a run out of attempts": run(run_attempt=retry.MAX_ATTEMPTS),
        "a cancelled run": run(conclusion="cancelled"),
        "a run in progress": run(status="in_progress", conclusion=None),
        "an old run": run(created_at="2026-12-22T16:19:39Z"),
        "a run with no head branch": run(head_branch=None),
        "a run with an empty head branch": run(head_branch=""),
    }.items():
        expect(bool(retry.run_refusal(value, NOW)), f"{label} must not be retried")

    fork = {"full_name": "someone/openQ4", "owner": {"login": "someone"}}
    expect(retry.source_branch(run(head_branch=None)) == ("org/openQ4", ""), "source_branch must handle null head_branch")
    expect(not retry.is_superseded(run(), [run(), run(run_number=9)]), "older runs must not block the retry")
    expect(
        not retry.is_superseded(run(), [run(run_number=11, head_branch=None)]),
        "a newer run with null head_branch must not crash or supersede a branch run",
    )
    expect(retry.is_superseded(run(), [run(run_number=11, conclusion="success")]), "a newer run must block the retry")
    expect(
        not retry.is_superseded(run(), [run(run_number=11, head_repository=fork)]),
        "a fork's branch of the same name must not block the retry",
    )

    pull = run(event="pull_request")
    expect(not retry.pull_request_refusal(run(), []), "a push run needs no pull request")
    expect(not retry.pull_request_refusal(pull, [{"head": {"sha": "a" * 40}}]), "an open pull request must be retried")
    expect(bool(retry.pull_request_refusal(pull, [{"head": {"sha": "b" * 40}}])), "an outdated head must not be retried")
    expect(bool(retry.pull_request_refusal(pull, [])), "a closed pull request must not be retried")


def validate_orchestration() -> None:
    def fail_if_called(path: str, method: str = "GET") -> Any:
        raise AssertionError(f"gh_api should not be called: {method} {path}")

    with mock.patch.object(retry, "gh_api", side_effect=fail_if_called):
        reason = retry.refusal("org/openQ4", "push-verification.yml", run(head_branch=None), NOW)
        expect(reason == "it has no head branch", f"expected no-head-branch refusal, got {reason!r}")

    recent = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    null_branch_run = run(id=101, head_branch=None, created_at=recent)
    intel_run = run(id=102, head_branch="main", created_at=recent)
    intel_job = job(name="macOS Intel OpenGL", labels=["macos-15-intel"])
    posts: list[str] = []

    def fake_gh_api(path: str, method: str = "GET") -> Any:
        if method == "POST":
            posts.append(path)
            return None
        if path == "repos/org/openQ4/actions/workflows/push-verification.yml/runs?status=failure&per_page=20":
            return {"workflow_runs": [null_branch_run, intel_run]}
        if path == "repos/org/openQ4/actions/workflows/commit-validation.yml/runs?status=failure&per_page=20":
            return {"workflow_runs": []}
        if path == "repos/org/openQ4/actions/workflows/push-verification.yml/runs?branch=main&per_page=50":
            return {"workflow_runs": [intel_run]}
        if path == "repos/org/openQ4/actions/runs/102/jobs?filter=latest&per_page=100":
            return {"total_count": 1, "jobs": [intel_job]}
        raise AssertionError(f"unexpected gh_api call: {method} {path}")

    stdout = io.StringIO()
    with (
        mock.patch.object(retry, "gh_api", side_effect=fake_gh_api),
        mock.patch.object(sys, "argv", ["retry_unacquired_macos.py", "--repo", "org/openQ4"]),
        contextlib.redirect_stdout(stdout),
    ):
        rc = retry.main()

    output = stdout.getvalue()
    expect(rc == 0, f"main() must succeed when skipping a null head_branch run, got {rc}")
    expect("skip push-verification.yml run 101 attempt 1 (None): it has no head branch" in output, output)
    expect("rerun push-verification.yml run 102 attempt 1 (main)" in output, output)
    expect(
        posts == ["repos/org/openQ4/actions/runs/102/rerun-failed-jobs"],
        f"expected rerun POST only for run 102, got {posts!r}",
    )


def validate_workflow() -> None:
    workflows = ROOT / ".github" / "workflows"
    source = (workflows / "retry-macos-runners.yml").read_text(encoding="utf-8")
    permissions = source[source.index("\npermissions:\n") + 1 : source.index("\nconcurrency:")]
    expect(
        permissions.split() == ["permissions:", "contents:", "read", "actions:", "write", "pull-requests:", "read"],
        "the retry workflow must hold only the permissions it needs",
    )
    expect("ref: ${{ github.event.repository.default_branch }}" in source, "the retry must run default-branch code")
    expect("persist-credentials: false" in source, "the retry must not store its token in the checkout")
    for token in ("head_sha", "head_ref", "head_branch", "pull_request_target", "download-artifact"):
        expect(token not in source, f"the retry workflow must not use {token}: it has a write token")
    for block in re.findall(r"run: \|\n((?:          .*\n|\n)+)", source):
        expect("${{" not in block, "the retry workflow must pass values through env, not into the script")

    # workflow_run matches the display name, so a rename would silently stop the retry.
    seen_labels: set[str] = set()
    for name in retry.WORKFLOWS:
        workflow = (workflows / name).read_text(encoding="utf-8")
        title = re.search(r"^name: (.+)$", workflow, re.MULTILINE)
        expect(title is not None and f"      - {title.group(1)}\n" in source, f"the retry must watch {name}")
        workflow_labels = {
            runner_label
            for runner_label in retry.RUNNER_LABELS
            if re.search(rf"^\s*(?:runs-on|os): {re.escape(runner_label)}$", workflow, re.MULTILINE) is not None
        }
        expect(bool(workflow_labels), f"{name} no longer uses any retried macOS runner label")
        seen_labels.update(workflow_labels)
        expect("python tools/tests/macos_runner_retry.py" in workflow, f"{name} must run this check")
    for runner_label in retry.RUNNER_LABELS:
        expect(runner_label in seen_labels, f"no watched workflow uses {runner_label}")


def main() -> None:
    validate_decisions()
    validate_orchestration()
    validate_workflow()
    print("macos_runner_retry: ok")


if __name__ == "__main__":
    main()
