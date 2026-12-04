#!/usr/bin/env python3
"""Install the pinned Qt and VC++ runtime used by the xwin MSI build."""

import hashlib
import json
import pathlib
import subprocess
import sys
import urllib.request
import zipfile
import io

ROOT = pathlib.Path(__file__).resolve().parents[2]
PIN = json.loads((ROOT / ".gitea/ci/qt-inputs.json").read_text())
UA = {"User-Agent": "mozc-ko-ci/1.0"}
CHANNEL = "https://aka.ms/vs/17/release/channel"
CRT_NAMES = sorted(PIN["vc_redist"]["files"])


def download(url, timeout=600):
    request = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(request, timeout=timeout) as response:
        return response.read()


def check(path, expected):
    size = path.stat().st_size
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    if size != expected["size"] or digest != expected["sha256"]:
        raise SystemExit(
            f"{path}: size {size} sha256 {digest} does not match the pin"
        )
    print(f"{path.relative_to(ROOT)}: {size} bytes {digest}")


def install_qt(root):
    venv = root / "aqt"
    aqt = venv / "bin" / "aqt"
    if not aqt.exists():
        subprocess.run([sys.executable, "-m", "venv", str(venv)], check=True)
        subprocess.run(
            [str(venv / "bin" / "pip"), "install", "--disable-pip-version-check",
             "-q", f"aqtinstall=={PIN['aqt']['version']}"],
            check=True,
        )
    qt = PIN["qt"]
    for key, host, arch_key in (
        ("windows", "windows", "windows"),
        ("linux", "linux", "linux"),
    ):
        entry = qt[arch_key]
        target = root / f"qt-{key}" / qt["version"] / (
            "msvc2022_64" if key == "windows" else "gcc_64"
        )
        subprocess.run(
            [str(aqt), "install-qt", host, entry["target"], qt["version"],
             entry["arch"], "--archives", entry["archive"],
             "-O", str(root / f"qt-{key}")],
            check=True,
        )
        if not target.is_dir():
            raise SystemExit(f"Qt install did not create {target}")


def install_vc_redist(root):
    channel = json.loads(download(CHANNEL))
    item = next(
        i for i in channel["channelItems"]
        if i.get("id") == "Microsoft.VisualStudio.Manifests.VisualStudio"
    )
    manifest = json.loads(download(item["payloads"][0]["url"]))
    wanted = PIN["vc_redist"]["package"]
    package = next(
        (p for p in manifest["packages"] if p.get("id") == wanted), None
    )
    if package is None:
        raise SystemExit(f"{wanted} is not in the Visual Studio manifest")
    payload = package["payloads"][0]
    if payload.get("sha256") != PIN["vc_redist"]["sha256"]:
        raise SystemExit(f"{wanted} payload hash changed")
    blob = download(payload["url"])
    digest = hashlib.sha256(blob).hexdigest()
    if digest != PIN["vc_redist"]["sha256"]:
        raise SystemExit(f"{wanted} download hash mismatch: {digest}")
    target = root / "crt-redist"
    target.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(io.BytesIO(blob)) as archive:
        found = {}
        for name in archive.namelist():
            base = name.rsplit("/", 1)[-1]
            if "/x64/Microsoft.VC143.CRT/" in name and base in PIN["vc_redist"]["files"]:
                found[base] = archive.read(name)
        missing = set(CRT_NAMES) - set(found)
        if missing:
            raise SystemExit(f"CRT files missing from the payload: {sorted(missing)}")
        for name, data in found.items():
            digest = hashlib.sha256(data).hexdigest()
            if digest != PIN["vc_redist"]["files"][name]:
                raise SystemExit(f"{name}: hash {digest} does not match the pin")
            (target / name).write_bytes(data)
            print(f"crt-redist/{name}: {len(data)} bytes {digest}")


def verify_qt(root):
    qt = PIN["qt"]
    base = {
        "linux": root / "qt-host" / qt["version"] / "gcc_64",
        "windows": root / "qt-win" / qt["version"] / "msvc2022_64",
    }
    for key, expected in qt["files"].items():
        source, relative = key.split("/", 1)
        check(base[source] / relative, expected)


def main():
    root = pathlib.Path(sys.argv[1]).resolve()
    root.mkdir(parents=True, exist_ok=True)
    install_qt(root)
    verify_qt(root)
    install_vc_redist(root)
    print(f"Windows MSI inputs are ready under {root}")


if __name__ == "__main__":
    main()
