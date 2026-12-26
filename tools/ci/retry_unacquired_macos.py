#!/usr/bin/env python3
"""Rerun CI runs that failed only because GitHub never supplied a macOS runner.

GitHub cancels a hosted job that no runner picks up, which marks the whole run
failed although none of the job's steps ran. This finds those runs and reruns
their failed jobs. A run with any other failure is left alone.
"""

from __future__ import annotations

import argparse
import json
import subprocess
from datetime import datetime, timedelta, timezone
from typing import Any
from urllib.parse import quote


WORKFLOWS = ("push-verification.yml", "commit-validation.yml")
RUNNER_LABELS = ("macos-15", "macos-15-intel")
MAX_ATTEMPTS = 5
MAX_AGE = timedelta(hours=24)
PASSING_CONCLUSIONS = {"success", "skipped", "neutral"}


def job_was_never_acquired(job: dict[str, Any]) -> bool:
    return (
        job["conclusion"] == "cancelled"
        and len(job["labels"]) == 1
        and job["labels"][0] in RUNNER_LABELS
        and not job["runner_name"]
        and not job["steps"]
    )


def source_branch(run: dict[str, Any]) -> tuple[str, str]:
    """The repository and branch a run belongs to; forks reuse branch names."""
    return ((run.get("head_repository") or {}).get("full_name", ""), run.get("head_branch") or "")


def is_superseded(run: dict[str, Any], branch_runs: list[dict[str, Any]]) -> bool:
    """Both workflows use cancel-in-progress, so a rerun would cancel a newer run."""
    return any(
        other["run_number"] > run["run_number"] and source_branch(other) == source_branch(run)
        for other in branch_runs
    )


def run_refusal(run: dict[str, Any], now: datetime) -> str:
    """Why a run cannot be retried, judged from the run alone; empty if it can."""
    if run["status"] != "completed" or run["conclusion"] != "failure":
        return "it did not fail"
    if run["run_attempt"] >= MAX_ATTEMPTS:
        return f"it already ran {run['run_attempt']} times"
    if now - datetime.fromisoformat(run["created_at"].replace("Z", "+00:00")) > MAX_AGE:
        return "it is too old"
    if not run.get("head_branch"):
        return "it has no head branch"
    return ""


def jobs_refusal(jobs: list[dict[str, Any]]) -> str:
    unsuccessful = [job for job in jobs if job["conclusion"] not in PASSING_CONCLUSIONS]
    if not unsuccessful:
        return "it has no unsuccessful jobs"
    others = [job["name"] for job in unsuccessful if not job_was_never_acquired(job)]
    if others:
        return "these jobs failed for another reason: " + ", ".join(others)
    return ""


def pull_request_refusal(run: dict[str, Any], open_pulls: list[dict[str, Any]]) -> str:
    if run["event"] != "pull_request":
        return ""
    if any(pull["head"]["sha"] == run["head_sha"] for pull in open_pulls):
        return ""
    return "its pull request is closed or has newer commits"


def gh_api(path: str, method: str = "GET") -> Any:
    completed = subprocess.run(
        ["gh", "api", "--method", method, path], check=True, stdout=subprocess.PIPE, text=True, encoding="utf-8"
    )
    return json.loads(completed.stdout) if completed.stdout.strip() else None


def refusal(repo: str, workflow: str, run: dict[str, Any], now: datetime) -> str:
    reason = run_refusal(run, now)
    if reason:
        return reason
    branch = quote(run["head_branch"], safe="")
    branch_runs = gh_api(f"repos/{repo}/actions/workflows/{workflow}/runs?branch={branch}&per_page=50")
    if is_superseded(run, branch_runs["workflow_runs"]):
        return "its branch has a newer run"
    if run["event"] == "pull_request":
        owner = ((run.get("head_repository") or {}).get("owner") or {}).get("login", "")
        pulls = gh_api(f"repos/{repo}/pulls?state=open&head={owner}:{branch}") if owner else []
        reason = pull_request_refusal(run, pulls)
        if reason:
            return reason
    jobs = gh_api(f"repos/{repo}/actions/runs/{run['id']}/jobs?filter=latest&per_page=100")
    if jobs["total_count"] > len(jobs["jobs"]):
        return "it has more jobs than one page lists"
    return jobs_refusal(jobs["jobs"])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", required=True, help="owner/name")
    parser.add_argument("--dry-run", action="store_true", help="Report decisions without rerunning anything.")
    args = parser.parse_args()

    now = datetime.now(timezone.utc)
    failed = False
    for workflow in WORKFLOWS:
        runs = gh_api(f"repos/{args.repo}/actions/workflows/{workflow}/runs?status=failure&per_page=20")
        for run in runs["workflow_runs"]:
            label = f"{workflow} run {run['id']} attempt {run['run_attempt']} ({run.get('head_branch')})"
            try:
                reason = refusal(args.repo, workflow, run, now)
                if reason:
                    print(f"skip {label}: {reason}")
                    continue
                if args.dry_run:
                    print(f"would rerun {label}")
                    continue
                gh_api(f"repos/{args.repo}/actions/runs/{run['id']}/rerun-failed-jobs", method="POST")
                print(f"rerun {label}")
            except subprocess.CalledProcessError as error:
                # gh has printed the API error; one bad run must not stop the rest.
                print(f"error {label}: gh exited with code {error.returncode}")
                failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
