#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
command -v cargo >/dev/null || { echo 'Rust and Cargo are required for this optional plug-in.' >&2;exit 2; }
export CARGO_TARGET_DIR="${CARGO_TARGET_DIR:-$PWD/build/target}"
cargo build --locked --release
name='Blood Encoder'
bin="$CARGO_TARGET_DIR/release"
root="$PWD/dist"
mkdir -p "$root"
job="$(mktemp -d "$root/package.XXXXXX")"
trap 'rm -rf "$job"' EXIT
bundle="$job/$name.plugin"
c="$bundle/Contents"
mkdir -p "$c/MacOS" "$c/Resources/adobe" "$c/Resources/bin"
cp "$bin/libblood_menu.dylib" "$c/MacOS/Blood Encoder"
# Keep Cargo's private build path out of the published Mach-O install name.
xcrun install_name_tool -id '@rpath/Blood Encoder' "$c/MacOS/Blood Encoder"
cp "$bin/blood_menu.rsrc" "$c/Resources/Blood Encoder.rsrc"
cp ../Encoder/adobe/Blood*.jsx "$c/Resources/adobe/"
for tool in blood-revise blood-encoder; do
  cp "../Encoder/bin/$tool" "$c/Resources/bin/$tool"
  codesign --force --sign - "$c/Resources/bin/$tool"
done
cat > "$c/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundlePackageType</key><string>AEgx</string>
<key>CFBundleSignature</key><string>FXTC</string>
<key>CFBundleName</key><string>Blood Encoder</string>
<key>CFBundleDisplayName</key><string>Blood Encoder</string>
<key>CFBundleVersion</key><string>7</string>
<key>CFBundleShortVersionString</key><string>0.1.6</string>
<key>CFBundleExecutable</key><string>Blood Encoder</string>
<key>CFBundleIdentifier</key><string>local.bloodencoder.aegp</string>
<key>CFBundleDevelopmentRegion</key><string>en</string>
<key>LSMinimumSystemVersion</key><string>26.0</string>
</dict></plist>
PLIST
printf 'AEgxFXTC' > "$c/PkgInfo"
plutil -lint "$c/Info.plist"
codesign --force --sign - "$bundle"
codesign --verify --deep --strict "$bundle"
if [[ -e "$root/$name.plugin" ]]; then
  test "$(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "$root/$name.plugin/Contents/Info.plist")" = 'local.bloodencoder.aegp'
  mv "$root/$name.plugin" "$job/previous.plugin"
fi
mv "$bundle" "$root/"
echo "$root/$name.plugin"
