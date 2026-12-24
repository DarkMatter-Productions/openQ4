#!/usr/bin/env python3
"""Check which CI runs the macOS runner retry reruns, and its workflow's limits."""

from __future__ import annotations

import re
import sys
from datetime import datetime, timezone
from pathlib import Path
from typing import Any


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
    expect(not retry.jobs_refusal([passed, job(), job(runner_name=None)]), "unacquired macOS jobs must be retried")
    for label, other in {
        "a real macOS failure": job(conclusion="failure", runner_name="r", steps=[{}]),
        "a macOS job cancelled while running": job(runner_name="r", steps=[{}]),
        "a Linux failure": job(name="Linux", conclusion="failure", labels=["ubuntu-24.04"], runner_name="r"),
        "an unacquired job on another image": job(labels=["macos-15-intel"]),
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
    }.items():
        expect(bool(retry.run_refusal(value, NOW)), f"{label} must not be retried")

    fork = {"full_name": "someone/openQ4", "owner": {"login": "someone"}}
    expect(not retry.is_superseded(run(), [run(), run(run_number=9)]), "older runs must not block the retry")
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
    for name in retry.WORKFLOWS:
        workflow = (workflows / name).read_text(encoding="utf-8")
        title = re.search(r"^name: (.+)$", workflow, re.MULTILINE)
        expect(title is not None and f"      - {title.group(1)}\n" in source, f"the retry must watch {name}")
        expect(f"runs-on: {retry.RUNNER_LABEL}\n" in workflow, f"{name} no longer uses {retry.RUNNER_LABEL}")
        expect("python tools/tests/macos_runner_retry.py" in workflow, f"{name} must run this check")


def main() -> None:
    validate_decisions()
    validate_workflow()
    print("macos_runner_retry: ok")


if __name__ == "__main__":
    main()
