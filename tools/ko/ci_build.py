"""Watch Gitea CI for a pushed branch and download its artifact archives."""

import argparse
import base64
from datetime import datetime
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time
from urllib.error import HTTPError, URLError
from urllib.parse import urlencode, urlsplit
from urllib.request import Request, urlopen


ROOT = Path(__file__).resolve().parents[2]
WORKFLOWS = {"native": "linux-native.yml", "xwin": "linux-xwin.yml"}


def git(*args, input_text=None):
    env = {**os.environ, "GIT_TERMINAL_PROMPT": "0", "GCM_INTERACTIVE": "Never"}
    return subprocess.run(
        ["git", *args], input=input_text, text=True, check=True,
        cwd=ROOT, env=env, stdout=subprocess.PIPE,
    ).stdout.strip()


def git_visible(*args):
    env = {**os.environ, "GIT_TERMINAL_PROMPT": "0", "GCM_INTERACTIVE": "Never"}
    subprocess.run(["git", *args], check=True, cwd=ROOT, env=env)


class Gitea:
    def __init__(self, remote):
        url = urlsplit(remote)
        path = url.path.rstrip("/").removesuffix(".git")
        if url.scheme != "https" or url.username or not re.fullmatch(r"/[\w.-]+/[\w.-]+", path):
            raise ValueError("origin must be an HTTPS Gitea repository URL")
        credential = dict(
            entry.split("=", 1)
            for entry in git("credential", "fill", input_text=f"url={remote}\n\n").splitlines()
            if "=" in entry
        )
        if not credential.get("username") or not credential.get("password"):
            raise ValueError("No stored Git credential for origin")
        basic = base64.b64encode(
            f"{credential['username']}:{credential['password']}".encode()
        ).decode("ascii")
        self.auth = "Basic " + basic
        self.api = f"{url.scheme}://{url.netloc}/api/v1/repos{path}/actions"

    def request(self, path, method="GET", body=None):
        headers = {"User-Agent": "mozc-ko-ci/1.0"}
        data = None
        if body is not None:
            data = json.dumps(body).encode()
            headers["Content-Type"] = "application/json"
        request = Request(self.api + path, data=data, headers=headers, method=method)
        request.add_unredirected_header("Authorization", self.auth)
        return urlopen(request, timeout=60)

    def get(self, path):
        with self.request(path) as response:
            return json.load(response)

    def dispatch(self, workflow, ref, inputs=None):
        body = {"ref": ref}
        if inputs:
            body["inputs"] = inputs
        with self.request(f"/workflows/{workflow}/dispatches",
                          method="POST", body=body):
            pass

    def find_runs(self, branch, sha, workflows):
        runs = {}
        for page in range(1, 11):
            query = urlencode(dict(branch=branch, head_sha=sha, page=page, limit=50))
            batch = self.get(f"/runs?{query}")["workflow_runs"]
            for run in batch:
                flow = run["path"].split("@", 1)[0].rsplit("/", 1)[-1]
                if flow in workflows:
                    previous = runs.get(flow)
                    if previous is None or run["id"] > previous["id"]:
                        runs[flow] = run
            if len(batch) < 50 or len(runs) == len(workflows):
                break
        return runs

    def download(self, run, output):
        for artifact in self.get(f"/runs/{run['id']}/artifacts")["artifacts"]:
            name, artifact_id = artifact["name"], int(artifact["id"])
            if artifact.get("expired"):
                print(f"Expired artifact: {name}")
                continue
            if not re.fullmatch(r"[a-zA-Z0-9._-]+", name):
                raise ValueError(f"Unsupported artifact name: {name!r}")
            output.mkdir(parents=True, exist_ok=True)
            final = output / f"{artifact_id}-{name}.zip"
            partial = final.with_suffix(".zip.part")
            try:
                with self.request(f"/artifacts/{artifact_id}/zip") as response, partial.open("wb") as stream:
                    shutil.copyfileobj(response, stream)
                partial.replace(final)
            finally:
                partial.unlink(missing_ok=True)
            print(final)


def describe(run):
    status = run.get("conclusion") or run["status"]
    if run["status"] == "completed" and run.get("started_at") and run.get("completed_at"):
        start = datetime.fromisoformat(run["started_at"].replace("Z", "+00:00"))
        end = datetime.fromisoformat(run["completed_at"].replace("Z", "+00:00"))
        if start.year > 1970 and end >= start:
            status += f", {end - start}"
    return f"{status}  {run['html_url']}"


def wait_for_runs(client, branch, sha, workflows, deadline, status_only, previous_attempts,
                  min_ids=None, start_missing=False, inputs=None):
    min_ids = min_ids or {}
    shown = {}
    started = False
    start_after = time.monotonic() + 45
    while True:
        runs = client.find_runs(branch, sha, workflows)
        runs = {
            flow: run for flow, run in runs.items()
            if run["id"] > min_ids.get(flow, 0)
            and run["run_attempt"] > previous_attempts.get(run["id"], 0)
        }
        if start_missing and not started and time.monotonic() >= start_after:
            for flow in workflows:
                if flow not in runs:
                    client.dispatch(flow, branch, inputs=inputs)
                    print(f"Started {flow} on {branch}", flush=True)
            started = True
        for flow in workflows:
            state = describe(runs[flow]) if flow in runs else "waiting for workflow run"
            if shown.get(flow) != state:
                print(f"{flow}: {state}", flush=True)
                shown[flow] = state
        if status_only or (
            len(runs) == len(workflows) and all(run["status"] == "completed" for run in runs.values())
        ):
            return runs
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError(f"Gitea did not finish {branch} ({sha[:12]}) before the deadline")
        time.sleep(min(15, remaining))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--branch", help="Pushed branch, defaults to the current branch")
    parser.add_argument("--workflow", choices=["both", *WORKFLOWS], default="both")
    parser.add_argument("--timeout", type=int, default=90, help="Maximum wait in minutes")
    parser.add_argument("--output", type=Path, help="Artifact directory, defaults to Git's gitea-ci directory")
    parser.add_argument("--status", action="store_true", help="Report current state and exit")
    parser.add_argument("--rerun", action="store_true", help="Rerun completed workflows to check the warm cache")
    parser.add_argument("--push", action="store_true", help="Push the current branch to origin before waiting")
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
        git_visible("push", "origin", f"refs/heads/{branch}:refs/heads/{branch}")
    ref = f"refs/heads/{branch}"
    remote_head = git("ls-remote", "--exit-code", "--heads", "origin", ref)
    sha, _ = remote_head.split("\t", 1)
    output = args.output or Path(git("rev-parse", "--path-format=absolute", "--git-path", "gitea-ci"))
    names = list(WORKFLOWS.values()) if args.workflow == "both" else [WORKFLOWS[args.workflow]]
    client = Gitea(git("remote", "get-url", "origin"))
    print(f"{branch} @ {sha}", flush=True)
    deadline = time.monotonic() + args.timeout * 60
    attempts = {}
    min_ids = {}
    if args.dispatch:
        existing = client.find_runs(branch, sha, names)
        for flow in names:
            run = existing.get(flow)
            if run and run["status"] != "completed":
                print(f"{flow} is already {run['status']}: {run['html_url']}", flush=True)
                continue
            if run:
                min_ids[flow] = run["id"]
            client.dispatch(flow, branch, inputs=inputs)
            print(f"Started {flow} on {branch}", flush=True)
    if args.rerun:
        runs = client.find_runs(branch, sha, names)
        if len(runs) != len(names) or any(run["status"] != "completed" for run in runs.values()):
            parser.error("--rerun requires a completed run for each selected workflow")
        for run in runs.values():
            attempts[run["id"]] = run["run_attempt"]
            with client.request(f"/runs/{run['id']}/rerun", method="POST"):
                print(f"Requested rerun: {run['html_url']}", flush=True)
    runs = wait_for_runs(client, branch, sha, names, deadline, args.status, attempts,
                         min_ids=min_ids, start_missing=args.push, inputs=inputs)
    if args.status:
        return 0
    for run in runs.values():
        client.download(run, output / sha / f"{run['id']}-{run['run_attempt']}")
    return int(any(run["conclusion"] != "success" for run in runs.values()))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (HTTPError, URLError, ValueError, TimeoutError, subprocess.CalledProcessError) as error:
        print(f"ci_build: {error}", file=sys.stderr)
        sys.exit(1)
