#!/usr/bin/env python3
"""Install the pinned Qt and VC++ runtime used by the xwin MSI build."""

import hashlib
import io
import json
import os
import pathlib
import subprocess
import sys
import urllib.request
import zipfile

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
    print(f"{path}: {size} bytes {digest}")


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
    entry = qt["windows"]
    target = root / "qt-win" / qt["version"] / "msvc2022_64"
    subprocess.run(
        [str(aqt), "install-qt", "windows", entry["target"], qt["version"],
         entry["arch"], "--archives", entry["archive"],
         "-O", str(root / "qt-win")],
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
    return target


def install_native_runtime(qt_bin, crt):
    """Wine's builtin MSVC runtime aborts on the Qt tools; use the native one."""
    for name in CRT_NAMES:
        (qt_bin / name).write_bytes((crt / name).read_bytes())
    print(f"copied the native VC++ runtime into {qt_bin}")


def smoke_test(qt_bin):
    env = {
        **os.environ,
        "WINEPREFIX": "/tmp/mozc-wine-qt",
        "WINEDEBUG": "-all",
        "WINEDLLOVERRIDES": "msvcp140=n,b;msvcp140_1=n,b;msvcp140_2=n,b;vcruntime140=n,b;vcruntime140_1=n,b",
    }
    for command in (["moc.exe", "-v"], ["uic.exe", "-v"], ["rcc.exe", "--version"]):
        result = subprocess.run(
            ["wine", str(qt_bin / command[0]), *command[1:]],
            capture_output=True, text=True, env=env, timeout=300,
        )
        if result.returncode != 0:
            raise SystemExit(
                f"{command[0]} failed under Wine ({result.returncode}): "
                f"{result.stdout} {result.stderr}"
            )
        text = (result.stdout + result.stderr).strip()
        print("wine", command[0], "ok:", text.splitlines()[-1] if text else "(no output)")


def verify_qt(root):
    qt = PIN["qt"]
    base = {"windows": root / "qt-win" / qt["version"] / "msvc2022_64"}
    for key, expected in qt["files"].items():
        source, relative = key.split("/", 1)
        check(base[source] / relative, expected)


def main():
    root = pathlib.Path(sys.argv[1]).resolve()
    root.mkdir(parents=True, exist_ok=True)
    install_qt(root)
    verify_qt(root)
    crt = install_vc_redist(root)
    qt_bin = root / "qt-win" / PIN["qt"]["version"] / "msvc2022_64" / "bin"
    install_native_runtime(qt_bin, crt)
    smoke_test(qt_bin)
    print(f"Windows MSI inputs are ready under {root}")


if __name__ == "__main__":
    main()
