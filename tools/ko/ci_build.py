"""Watch GitHub Actions for a pushed branch and download its artifact archives.

Pushes go only to the `github` remote. Never pushes to Gitea origin or master.
Requires the GitHub CLI (`gh`) authenticated for REO2248/mozc-ko.
"""

import argparse
from datetime import datetime
import json
import os
from pathlib import Path
import subprocess
import sys
import time


ROOT = Path(__file__).resolve().parents[2]
REMOTE = "github"
REPO = "REO2248/mozc-ko"
WORKFLOWS = {"linux": "CI for Linux", "windows": "CI for Windows"}


def git(*args, input_text=None):
    env = {**os.environ, "GIT_TERMINAL_PROMPT": "0", "GCM_INTERACTIVE": "Never"}
    return subprocess.run(
        ["git", *args], input=input_text, text=True, check=True,
        cwd=ROOT, env=env, stdout=subprocess.PIPE,
    ).stdout.strip()


def git_visible(*args):
    env = {**os.environ, "GIT_TERMINAL_PROMPT": "0", "GCM_INTERACTIVE": "Never"}
    subprocess.run(["git", *args], check=True, cwd=ROOT, env=env)


def gh(*args, check=True):
    env = {**os.environ}
    return subprocess.run(
        ["gh", *args], text=True, check=check, cwd=ROOT, env=env,
        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )


def gh_json(*args):
    result = gh(*args)
    return json.loads(result.stdout) if result.stdout.strip() else None


def describe(run):
    status = run.get("conclusion") or run["status"]
    created = run.get("createdAt")
    updated = run.get("updatedAt")
    if run["status"] == "completed" and created and updated:
        start = datetime.fromisoformat(created.replace("Z", "+00:00"))
        end = datetime.fromisoformat(updated.replace("Z", "+00:00"))
        if end >= start:
            status += f", {end - start}"
    return f"{status}  {run.get('url')}"


def find_runs(branch, sha, workflow_names):
    runs = {}
    for name in workflow_names:
        batch = gh_json(
            "run", "list", "--repo", REPO, "--branch", branch,
            "--workflow", name, "--limit", "20", "--json",
            "databaseId,status,conclusion,url,headSha,createdAt,updatedAt,displayTitle,workflowName,event",
        ) or []
        for run in batch:
            if run.get("headSha") != sha:
                continue
            previous = runs.get(name)
            if previous is None or run["databaseId"] > previous["databaseId"]:
                runs[name] = run
    return runs


def dispatch(workflow, ref, inputs=None):
    args = ["workflow", "run", workflow, "--repo", REPO, "--ref", ref]
    for key, value in (inputs or {}).items():
        args.extend(["-f", f"{key}={value}"])
    gh(*args)


def download(run, output):
    output.mkdir(parents=True, exist_ok=True)
    result = gh(
        "run", "download", str(run["databaseId"]), "--repo", REPO,
        "--dir", str(output), check=False,
    )
    if result.returncode != 0:
        print(f"Artifact download skipped/failed for {run['url']}: {result.stderr.strip()}", flush=True)
        return
    print(output, flush=True)


def wait_for_runs(branch, sha, workflows, deadline, status_only, previous_ids,
                  start_missing=False, inputs=None):
    shown = {}
    started = False
    start_after = time.monotonic() + 45
    while True:
        runs = find_runs(branch, sha, workflows)
        runs = {
            name: run for name, run in runs.items()
            if run["databaseId"] not in previous_ids
        }
        if start_missing and not started and time.monotonic() >= start_after:
            for name in workflows:
                if name not in runs:
                    dispatch(name, branch, inputs=inputs)
                    print(f"Started {name} on {branch}", flush=True)
            started = True
        for name in workflows:
            state = describe(runs[name]) if name in runs else "waiting for workflow run"
            if shown.get(name) != state:
                print(f"{name}: {state}", flush=True)
                shown[name] = state
        if status_only or (
            len(runs) == len(workflows) and all(run["status"] == "completed" for run in runs.values())
        ):
            return runs
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(f"GitHub Actions did not finish {branch} ({sha[:12]}) before the deadline")
        time.sleep(min(15, remaining))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--branch", help="Pushed branch, defaults to the current branch")
    parser.add_argument("--workflow", choices=["both", *WORKFLOWS], default="both")
    parser.add_argument("--timeout", type=int, default=360, help="Maximum wait in minutes")
    parser.add_argument("--output", type=Path, help="Artifact directory")
    parser.add_argument("--status", action="store_true", help="Report current state and exit")
    parser.add_argument("--rerun", action="store_true", help="Rerun completed workflows to check the warm cache")
    parser.add_argument("--push", action="store_true", help="Push the current branch to github before waiting")
    parser.add_argument("--dispatch", action="store_true",
                        help="Start workflow_dispatch runs for workflows without a live run")
    parser.add_argument("--input", action="append", default=[], metavar="KEY=VALUE",
                        help="workflow_dispatch input for --dispatch or --push")
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    if args.status and args.rerun:
        parser.error("--status and --rerun cannot be combined")
    if args.status and (args.push or args.dispatch):
        parser.error("--status cannot be combined with --push or --dispatch")
    if args.rerun and (args.push or args.dispatch):
        parser.error("--rerun cannot be combined with --push or --dispatch")
    if args.input and not (args.push or args.dispatch):
        parser.error("--input requires --push or --dispatch")
    inputs = {}
    for entry in args.input:
        key, separator, value = entry.partition("=")
        if not separator or not key:
            parser.error(f"--input expects KEY=VALUE, got {entry!r}")
        inputs[key] = value

    current = git("branch", "--show-current")
    branch = args.branch or current
    if not branch:
        parser.error("--branch is required on a detached HEAD")
    git("check-ref-format", f"refs/heads/{branch}")
    if args.push:
        if branch != current:
            parser.error("--push requires --branch to name the current branch")
        if branch == "master":
            parser.error("--push refuses to push master")
        git_visible("push", "-u", REMOTE, f"refs/heads/{branch}:refs/heads/{branch}")
    ref = f"refs/heads/{branch}"
    remote_head = git("ls-remote", "--exit-code", "--heads", REMOTE, ref)
    sha, _ = remote_head.split("\t", 1)
    output = args.output or Path(git("rev-parse", "--path-format=absolute", "--git-path", "github-ci"))
    names = list(WORKFLOWS.values()) if args.workflow == "both" else [WORKFLOWS[args.workflow]]
    print(f"{branch} @ {sha}", flush=True)
    deadline = time.monotonic() + args.timeout * 60
    previous_ids = set()
    if args.dispatch:
        existing = find_runs(branch, sha, names)
        for name in names:
            run = existing.get(name)
            if run and run["status"] != "completed":
                print(f"{name} is already {run['status']}: {run['url']}", flush=True)
                continue
            if run:
                previous_ids.add(run["databaseId"])
            dispatch(name, branch, inputs=inputs)
            print(f"Started {name} on {branch}", flush=True)
    if args.rerun:
        runs = find_runs(branch, sha, names)
        if len(runs) != len(names) or any(run["status"] != "completed" for run in runs.values()):
            parser.error("--rerun requires a completed run for each selected workflow")
        for run in runs.values():
            previous_ids.add(run["databaseId"])
            gh("run", "rerun", str(run["databaseId"]), "--repo", REPO)
            print(f"Requested rerun: {run['url']}", flush=True)
    runs = wait_for_runs(branch, sha, names, deadline, args.status, previous_ids,
                         start_missing=args.push, inputs=inputs)
    if args.status:
        return 0
    for run in runs.values():
        download(run, output / sha / f"{run['databaseId']}")
    return int(any(run.get("conclusion") != "success" for run in runs.values()))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, TimeoutError, subprocess.CalledProcessError, json.JSONDecodeError) as error:
        print(f"ci_build: {error}", file=sys.stderr)
        if isinstance(error, subprocess.CalledProcessError) and error.stderr:
            print(error.stderr, file=sys.stderr)
        sys.exit(1)
