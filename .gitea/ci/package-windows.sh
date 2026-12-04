#!/usr/bin/env bash
set -euo pipefail

root=$PWD
out="$root/dist"
summary=${GITHUB_STEP_SUMMARY:-/dev/null}
pin=$(python3 -c '
import json, re, sys
with open(".gitea/ci/windows-inputs.json") as stream:
    pin = json.load(stream)["windows_x64_msi"]
if pin is None:
    sys.exit(0)
if not re.fullmatch(r"[a-fA-F0-9]{64}", pin["sha256"]):
    raise ValueError("Invalid Windows input SHA-256")
if not re.fullmatch(r"native-deps/[A-Za-z0-9._-]+", pin["tag"]):
    raise ValueError("Invalid Windows input release tag")
print(pin["tag"], pin["sha256"])
')
if [[ -z "$pin" ]]; then
  echo 'MSI skipped. A Windows //:package reference MSI must be pinned in windows-inputs.json.' | tee -a "$summary"
  exit 0
fi
read -r tag sha256 <<< "$pin"
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
reference="$work/windows-reference.msi"
tag_path=${tag//\//%2F}
curl -fsSL --retry 3 -H "Authorization: token ${GITEA_TOKEN:?}" \
  "$GITHUB_SERVER_URL/$GITHUB_REPOSITORY/releases/download/$tag_path/mozc-ko.msi" -o "$reference"
printf '%s  %s\n' "$sha256" "$reference" | sha256sum -c
mkdir -p "$work/extracted" "$work/qt/bin" "$work/qt/plugins/platforms" "$work/dotnet" "$work/wix"
msiextract -C "$work/extracted" "$reference"
native_tool=$(find "$work/extracted" -type f -name mozc_tool.exe -print -quit)
test -n "$native_tool"
native_dir=${native_tool%/*}
cp "$native_dir"/Qt6{Core,Gui,Widgets}.dll "$work/qt/bin/"
cp "$native_dir/platforms/qwindows.dll" "$work/qt/plugins/platforms/"

curl -fsSL --retry 3 https://api.nuget.org/v3-flatcontainer/wix/5.0.2/wix.5.0.2.nupkg -o "$work/wix.zip"
printf '%s  %s\n' f30ef0c74e2a986126539c5780be93ac24e8136eaf723b1937b26272703ae173 "$work/wix.zip" | sha256sum -c
unzip -q "$work/wix.zip" -d "$work/wix"
curl -fsSL --retry 3 https://builds.dotnet.microsoft.com/dotnet/Runtime/6.0.36/dotnet-runtime-6.0.36-win-x64.zip -o "$work/dotnet.zip"
printf '%s  %s\n' 935db5c6cee19f2c016e67168bfae7b491044735de76c673abb3b125dd325fd5e779d7efe12ba80178d46689ae70a25e558a3fa846417d44c5f4ca256e7f4bf2 "$work/dotnet.zip" | sha512sum -c
unzip -q "$work/dotnet.zip" -d "$work/dotnet"

cd src
export PYTHONPATH=$PWD
export WINEPREFIX="$work/wine"
timeout 5m xvfb-run -a python3 win32/installer/build_installer.py \
  --arch=x64 --branding=Mozc --version_file=bazel-bin/base/mozc_version.txt \
  --wxs_path=win32/installer/installer_oss_64bit.wxs \
  --output="$work/mozc-ko.msi" \
  --wix_path="$work/wix/tools/net6.0/any/wix.dll" --wine_dotnet="$work/dotnet/dotnet.exe" \
  --crt_redist_dir="$native_dir" --mozc_tool="$native_tool" --qt_core_dll="$work/qt/bin/Qt6Core.dll" \
  --mozc_tip32="$out/windows/mozc_tip32.dll" --mozc_tip64="$out/windows/mozc_tip64.dll" \
  --mozc_server="$out/windows/mozc_server_win.exe" --mozc_renderer="$out/windows/win32_renderer_main.exe" \
  --mozc_broker="$out/windows/mozc_broker_main.exe" --mozc_cache_service="$out/windows/mozc_cache_service.exe" \
  --custom_action="$out/windows/custom_action.dll" \
  --hanja_data=bazel-bin/hanja/hanja.bin --symbol_data=bazel-bin/hanja/symbols.bin \
  --hanja_notice=data/libhangul/NOTICE --context_notice=hanja/context_NOTICE \
  --unicode_notice=ko_rewriter/data/LICENSE.unicode \
  --prediction_bundle=ko_predict/korean_prediction_bundle.bin \
  --credit_file=data/installer/credits_en.html --icon_path=data/images/win/product_icon.ico

python3 "$root/.gitea/ci/compare-msi.py" "$reference" "$work/mozc-ko.msi"
mv "$work/mozc-ko.msi" "$out/"
echo 'MSI file list and installation tables match the Windows reference.' | tee -a "$summary"
echo 'available=true' >> "$GITHUB_OUTPUT"
