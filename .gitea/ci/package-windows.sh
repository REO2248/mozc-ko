#!/usr/bin/env bash
set -euo pipefail

root=$PWD
out="$root/dist"
# The Windows binaries were stamped during the Bazel build.  Refuse to package
# them with a different ProductVersion: equal versions are what left the old
# mozc_tip64.dll in place on upgrade.
expected_build=${MOZC_VERSION:-$(python3 "$root/tools/ko/mozc_build_number.py")}
# MOZC_VERSION may be a full four-part version; compare the build field.
expected_build=${expected_build#*.*.}
expected_build=${expected_build%%.*}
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
qt_root=${MOZC_XWIN_QT_ROOT:?}
crt_redist=${MOZC_XWIN_CRT_REDIST:?}
mozc_tool="$out/windows/mozc_tool.exe"
test -f "$mozc_tool"
test -f "$qt_root/bin/Qt6Core.dll"
test -f "$crt_redist/vcruntime140.dll"

work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
mkdir -p "$work/dotnet" "$work/wix"

curl -fsSL --retry 3 https://api.nuget.org/v3-flatcontainer/wix/5.0.2/wix.5.0.2.nupkg -o "$work/wix.zip"
printf '%s  %s\n' f30ef0c74e2a986126539c5780be93ac24e8136eaf723b1937b26272703ae173 "$work/wix.zip" | sha256sum -c
unzip -q "$work/wix.zip" -d "$work/wix"
curl -fsSL --retry 3 https://builds.dotnet.microsoft.com/dotnet/Runtime/6.0.36/dotnet-runtime-6.0.36-win-x64.zip -o "$work/dotnet.zip"
printf '%s  %s\n' 935db5c6cee19f2c016e67168bfae7b491044735de76c673abb3b125dd325fd5e779d7efe12ba80178d46689ae70a25e558a3fa846417d44c5f4ca256e7f4bf2 "$work/dotnet.zip" | sha512sum -c
unzip -q "$work/dotnet.zip" -d "$work/dotnet"

cd src
built_build=$(sed -n 's/^BUILD=//p' bazel-bin/base/mozc_version.txt)
if [[ "$built_build" != "$expected_build" ]]; then
  echo "mozc_version.txt BUILD=$built_build does not match $expected_build;" \
    "rebuild the Windows binaries with MOZC_VERSION=$expected_build." >&2
  exit 1
fi
export PYTHONPATH=$PWD
export WINEPREFIX="$work/wine"
timeout 5m xvfb-run -a python3 win32/installer/build_installer.py \
  --arch=x64 --branding=Mozc --version_file=bazel-bin/base/mozc_version.txt \
  --wxs_path=win32/installer/installer_oss_64bit.wxs \
  --output="$work/mozc-ko.msi" \
  --wix_path="$work/wix/tools/net6.0/any/wix.dll" --wine_dotnet="$work/dotnet/dotnet.exe" \
  --crt_redist_dir="$crt_redist" --mozc_tool="$mozc_tool" --qt_core_dll="$qt_root/bin/Qt6Core.dll" \
  --mozc_tip32="$out/windows/mozc_tip32.dll" --mozc_tip64="$out/windows/mozc_tip64.dll" \
  --mozc_server="$out/windows/mozc_server_win.exe" --mozc_renderer="$out/windows/win32_renderer_main.exe" \
  --mozc_broker="$out/windows/mozc_broker_main.exe" --mozc_cache_service="$out/windows/mozc_cache_service.exe" \
  --custom_action="$out/windows/custom_action.dll" \
  --hanja_data=bazel-bin/hanja/hanja.bin --symbol_data=bazel-bin/hanja/symbols.bin \
  --hanja_notice=data/libhangul/NOTICE --context_notice=hanja/context_NOTICE \
  --unicode_notice=ko_rewriter/data/LICENSE.unicode \
  --prediction_bundle=ko_predict/korean_prediction_bundle.bin \
  --credit_file=data/installer/credits_en.html --icon_path=data/images/win/product_icon.ico

if [[ -n "$pin" ]]; then
  read -r tag sha256 <<< "$pin"
  reference="$work/windows-reference.msi"
  tag_path=${tag//\//%2F}
  curl -fsSL --retry 3 -H "Authorization: token ${GITEA_TOKEN:?}" \
    "$GITHUB_SERVER_URL/$GITHUB_REPOSITORY/releases/download/$tag_path/mozc-ko.msi" -o "$reference"
  printf '%s  %s\n' "$sha256" "$reference" | sha256sum -c
  python3 "$root/.gitea/ci/compare-msi.py" "$reference" "$work/mozc-ko.msi"
  echo 'MSI file list and installation tables match the Windows reference.' | tee -a "$summary"
else
  msiextract --list "$work/mozc-ko.msi" | sort > "$work/actual-files.txt"
  if ! diff -u "$root/.gitea/ci/windows-expected-files.txt" "$work/actual-files.txt"; then
    echo 'MSI file list does not match windows-expected-files.txt.' >&2
    exit 1
  fi
  echo 'MSI file list matches windows-expected-files.txt.' | tee -a "$summary"
fi

mv "$work/mozc-ko.msi" "$out/"
ls -l "$out/mozc-ko.msi" | tee -a "$summary"
echo 'available=true' >> "$GITHUB_OUTPUT"
