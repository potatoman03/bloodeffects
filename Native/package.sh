#!/bin/bash
# Apple-silicon local development bundles. Adobe SDK files are read at build time only.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build dist
. ./Flags.sh
case "${1:-both}" in
  premiere|ae|both) task="${1:-both}" ;;
  *) echo 'Usage: ./package.sh [premiere|ae|both]' >&2;exit 2 ;;
esac
if [[ "$task" != ae ]]; then
  : "${PRH:?Set PRH to the Premiere SDK Examples/Headers folder}"
  test -f "$PRH/PrSDKExport.h"
fi
if [[ "$task" != premiere ]]; then
  : "${AE_EX:?Set AE_EX to the After Effects SDK Examples folder}"
  test -f "$AE_EX/Headers/AE_IO.h"
fi
./Stream/build.sh
"${CXX[@]}" -c Mac/Movie.mm -o build/Movie.o
temp=$(mktemp -d "$PWD/dist/work.XXXXXX")
trap 'rm -rf "$temp"' EXIT
pack(){
  local name="$1" ext="$2" kind="$3" sig="$4" id="$5" entry="$6" obj="$7"
  local file="$name.$ext" bundle="$temp/$name.$ext" c="$temp/$name.$ext/Contents"
  mkdir -p "$c/MacOS" "$c/Resources"
  local extras=()
  local version=4 short=0.4.0
  if [[ "$ext" = bundle ]]; then
    version=10
    short=0.10.0
    extras=(build/Compressed.o build/Fresh.o -framework CoreGraphics)
    test -x ../Encoder/bin/blood-encoder || { echo 'Build the sibling Encoder folder first.' >&2;exit 1; }
    mkdir -p "$c/Resources/bin"
    cp ../Encoder/bin/blood-encoder "$c/Resources/bin/blood-encoder"
    codesign --force --sign - "$c/Resources/bin/blood-encoder"
  fi
  "${CXX[@]}" -bundle -Wl,-exported_symbol,_"${entry}" "$obj" ${extras[@]+"${extras[@]}"} "${MEDIA[@]}" -o "$c/MacOS/$name"
  mkdir -p "$c/Resources/bin"
  cp ../Encoder/bin/blood-sound Mac/host-audio Mac/join-aac "$c/Resources/bin/"
  if [[ "$ext" = plugin ]]; then
    cp build/Module.rsrc "$c/Resources/$name.rsrc"
  fi
  cat > "$c/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundlePackageType</key><string>$kind</string>
<key>CFBundleSignature</key><string>$sig</string>
<key>CFBundleExecutable</key><string>$name</string>
<key>CFBundleName</key><string>$name</string>
<key>CFBundleDisplayName</key><string>$name</string>
<key>CFBundleDevelopmentRegion</key><string>en</string>
<key>CFBundleIdentifier</key><string>$id</string>
<key>CFBundleVersion</key><string>$version</string>
<key>CFBundleShortVersionString</key><string>$short</string>
<key>LSMinimumSystemVersion</key><string>26.0</string>
<key>CSResourcesFileMapped</key><true/>
</dict></plist>
PLIST
  printf '%s%s' "$kind" "$sig" > "$c/PkgInfo"
  plutil -lint "$c/Info.plist"
  codesign --force --sign - "$bundle"
  codesign --verify --deep --strict "$bundle"
  if [[ -e "dist/$file" ]]; then
    test "$(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "dist/$file/Contents/Info.plist")" = "$id"
    mv "dist/$file" "$temp/old-$file"
  fi
  mv "$bundle" dist/
  echo "Verified dist/$file"
}
if [[ "$task" != ae ]]; then
  ./Premiere/compile.sh
  pack 'Blood Render H.264' bundle BNDL '????' local.bloodencoder.render xSDKExport build/Export.o
fi
if [[ "$task" != premiere ]]; then
  ./AfterEffects/compile.sh
  pack 'Blood Output' plugin AEgx FXTC local.bloodencoder.output EntryPointFunc build/Module.o
fi
