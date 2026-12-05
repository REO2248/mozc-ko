# Worker builds and tests (GitHub Actions)

Push work branches to the `github` remote only (`https://github.com/REO2248/mozc-ko`).
Do not push to Gitea `origin` (it still has old runners and must not run duplicate CI).
Never push to `master` on either remote.

Workflows live under `.github/workflows/`:

| Workflow | Runner | What it does |
| --- | --- | --- |
| Linux | `ubuntu-26.04` | Fcitx5 addon + server, Korean Bazel tests, `.deb`, headless install check |
| Windows | `windows-2025` | Native `//:package` MSI, Korean Windows tests including `korean_tsf_test` |

Triggers: `push` to `master`, `pull_request`, and `workflow_dispatch`. Path filters skip docs-only changes for Linux/Windows. Concurrent runs for the same ref cancel in progress.

## Usage

```powershell
# Push the current branch to GitHub and open/watch the PR checks
git push -u github HEAD
gh pr create --base master --fill   # if needed
gh pr checks --watch

# Manual dispatch
gh workflow run "CI for Linux" --ref "$(git branch --show-current)"
gh workflow run "CI for Windows" --ref "$(git branch --show-current)"

# Re-run a completed run to measure warm cache time
gh run rerun <run-id>
gh run watch <run-id>
```

Helper CLI (pushes only to `github`):

```powershell
pwsh -NoProfile -File tools/ko/ci_build.ps1 --push
pwsh -NoProfile -File tools/ko/ci_build.ps1 --workflow windows --status
pwsh -NoProfile -File tools/ko/ci_build.ps1 --workflow linux --dispatch --input headless_repeat=30
```

| Option | Behavior |
| --- | --- |
| `--push` | Push the current branch to `github` (never `master`). |
| `--dispatch` | Start `workflow_dispatch` for workflows without a live run on that SHA. |
| `--status` | Print run status/URLs and exit. |
| `--rerun` | Re-run completed workflows for warm-cache timing. |
| `--workflow both\|linux\|windows` | Select workflows (default both). |
| `--input KEY=VALUE` | Dispatch inputs (`headless_repeat` on Linux). |
| `--timeout MIN` | Wait limit in minutes (default 360). |
| `--output DIR` | Artifact directory (default `.git/github-ci/<sha>/...`). |

## Artifacts

| Workflow | Artifacts |
| --- | --- |
| Linux | `linux-test-logs`, `fcitx5-mozc-ko-deb` |
| Windows | `test-logs-Windows-X64` (on failure), `mozc-ko-msi` |

## Targets

Linux (`bazelisk test -c opt`):

- `//unix/fcitx5:fcitx5-mozc-ko.so` `//unix/fcitx5:mozc-ko-server` `//unix/fcitx5:runtime_licenses` `//unix/fcitx5:key_event_test`
- `//session:korean_session_test` `//session:korean_suggestions_test`
- `//hangul:all` `//hanja:all` `//ko_morph:all` `//ko_predict:all` `//ko_rewriter:tests` `//ko_spacing:all` `//ko_typo:all`
- then `packaging/linux/build-deb.sh` and `src/unix/fcitx5/headless_test.sh`

Windows (`--config release_build`):

- build `//:package` → `src/bazel-bin/win32/installer/mozc-ko.msi`
- test `//hangul:all` `//hanja:dictionary_test` `//session:korean_session_test` `//session:korean_suggestions_test` `//win32/tip:korean_replay_keyboard_test` `//win32/tip:korean_tsf_test` `//win32/tip:tip_hanja_range_test`

## Caching

Both jobs cache Bazel's disk and repository caches with `actions/cache`; Windows
also caches `src/third_party_cache` from `update_deps.py` (Qt sources download)
and keeps upstream's Qt build cache. The cache key is the Bazel configuration
files; `restore-keys` lets a later commit reuse the newest entry, while the
current commit still saves its own cache on success.

Record cold vs warm wall times from the Actions UI (`gh run view <id> --json updatedAt,createdAt,status,conclusion,displayTitle,url`).

## Headless production timing

Default push/PR runs headless once with relaxed timing. For production budgets:

```powershell
pwsh -NoProfile -File tools/ko/ci_build.ps1 --workflow linux --dispatch --input headless_repeat=30 --timeout 60
```

## Windows-only checks still outside CI

Install/upgrade/rollback, ICE validation, and interactive TSF in real apps still need a local Windows machine or VM after downloading the `mozc-ko-msi` artifact.
