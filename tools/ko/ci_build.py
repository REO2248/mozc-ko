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

    def request(self, path, method="GET"):
        request = Request(self.api + path, headers={"User-Agent": "mozc-ko-ci/1.0"}, method=method)
        request.add_unredirected_header("Authorization", self.auth)
        return urlopen(request, timeout=60)

    def get(self, path):
        with self.request(path) as response:
            return json.load(response)

    def find_runs(self, branch, sha, workflows):
        runs = {}
        for page in range(1, 11):
            query = urlencode(dict(branch=branch, head_sha=sha, page=page, limit=50))
            batch = self.get(f"/runs?{query}")["workflow_runs"]
            for run in batch:
                flow = run["path"].split("@", 1)[0].rsplit("/", 1)[-1]
                if flow in workflows:
                    runs.setdefault(flow, run)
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


def wait_for_runs(client, branch, sha, workflows, deadline, status_only, previous_attempts):
    shown = {}
    while True:
        runs = client.find_runs(branch, sha, workflows)
        runs = {
            flow: run for flow, run in runs.items()
            if run["run_attempt"] > previous_attempts.get(run["id"], 0)
        }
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
    args = parser.parse_args()
    if args.timeout <= 0:
        parser.error("--timeout must be positive")
    if args.status and args.rerun:
        parser.error("--status and --rerun cannot be combined")

    branch = args.branch or git("branch", "--show-current")
    if not branch:
        parser.error("--branch is required on a detached HEAD")
    git("check-ref-format", f"refs/heads/{branch}")
    ref = f"refs/heads/{branch}"
    remote_head = git("ls-remote", "--exit-code", "--heads", "origin", ref)
    sha, _ = remote_head.split("\t", 1)
    output = args.output or Path(git("rev-parse", "--path-format=absolute", "--git-path", "gitea-ci"))
    names = list(WORKFLOWS.values()) if args.workflow == "both" else [WORKFLOWS[args.workflow]]
    client = Gitea(git("remote", "get-url", "origin"))
    print(f"{branch} @ {sha}", flush=True)
    deadline = time.monotonic() + args.timeout * 60
    attempts = {}
    if args.rerun:
        runs = client.find_runs(branch, sha, names)
        if len(runs) != len(names) or any(run["status"] != "completed" for run in runs.values()):
            parser.error("--rerun requires a completed run for each selected workflow")
        for run in runs.values():
            attempts[run["id"]] = run["run_attempt"]
            with client.request(f"/runs/{run['id']}/rerun", method="POST"):
                print(f"Requested rerun: {run['html_url']}", flush=True)
    runs = wait_for_runs(client, branch, sha, names, deadline, args.status, attempts)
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
