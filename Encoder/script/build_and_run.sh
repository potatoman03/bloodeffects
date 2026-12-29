#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
. ../script/build-cache.sh
export BLOOD_DB="${BLOOD_DB:-$BLOODEFFECTS_CACHE/encoder.db}"
MODE="${1:-run}"
BUNDLE="dist/Blood Encoder.app"
ID="local.bloodencoder.BloodDesk"
CONTENTS="$BUNDLE/Contents"
# Packaging never closes a running queue.
if [[ "$MODE" != "--package" ]] && pgrep -x BloodDesk >/dev/null; then
    echo "Let your export finish, then quit Blood Encoder before relaunching." >&2
    exit 2
fi
if command -v blood >/dev/null; then ./build.sh; else test -x bin/blood-encoder || { echo 'Build the Blood engine first.'; exit 2; }; fi
if command -v blood >/dev/null; then
    (cd ../Verifier && if [[ -n "${BLOOD_DB:-}" ]]; then export BLOOD_DB="$BLOOD_DB.compare"; fi && ./build.sh)
    cp ../Verifier/build/blood-compare bin/blood-compare
fi
test -x bin/blood-compare || { echo 'Build the comparison tool first.' >&2;exit 2; }
swift build -c release --jobs 2
mkdir -p "$CONTENTS/MacOS" "$CONTENTS/Resources/Tools"
cp "$(swift build -c release --show-bin-path)/BloodDesk" "$CONTENTS/MacOS/BloodDesk"
# Remove temporary object paths from the distributable binary before signing.
xcrun strip -S "$CONTENTS/MacOS/BloodDesk"
cp bin/blood-encoder bin/blood-revise bin/blood-compare bin/blood-sound bin/premiere-export "$CONTENTS/Resources/Tools"
cp bin/blood-premiere bin/render-preset bin/render-session.jsx bin/join-aac "$CONTENTS/Resources/Tools"
format="Blood Render H.264.bundle"
module="../Native/dist/$format"
if [[ ! -d "$module" ]]; then
    echo 'Build the app from the repository root with PRH set and ./rebuild.sh first.' >&2
    exit 2
fi
codesign --verify --deep --strict "$module"
exports="$CONTENTS/Resources/Exporters"
mkdir -p "$exports"
if [[ -e "$exports/$format" ]]; then
    test "$(/usr/libexec/PlistBuddy -c 'Print CFBundleIdentifier' "$exports/$format/Contents/Info.plist")" = local.bloodencoder.render
    rm -rf "$exports/$format"
fi
cp -cR "$module" "$exports/" || cp -R "$module" "$exports/"
codesign --verify --deep --strict "$exports/$format"
python3 -B script/make-reader.py adobe "$CONTENTS/Resources/ReadProject.jsx"
mkdir -p build
swift script/Icon.swift build/BloodEncoder.iconset
iconutil -c icns build/BloodEncoder.iconset -o "$CONTENTS/Resources/BloodEncoder.icns"
cat >"$CONTENTS/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>BloodDesk</string>
<key>CFBundleIdentifier</key><string>$ID</string>
<key>CFBundleName</key><string>Blood Encoder</string>
<key>CFBundleIconFile</key><string>BloodEncoder.icns</string>
<key>CFBundleShortVersionString</key><string>0.10.0</string>
<key>CFBundleVersion</key><string>10</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSMinimumSystemVersion</key><string>26.0</string>
<key>NSAppleEventsUsageDescription</key><string>Read edit points in the saved After Effects project you open for a fresh export.</string>
<key>NSPrincipalClass</key><string>NSApplication</string>
<key>CFBundleURLTypes</key><array><dict>
<key>CFBundleURLName</key><string>local.bloodencoder.project</string>
<key>CFBundleURLSchemes</key><array><string>bloodencoder</string></array>
</dict></array>
<key>CFBundleDocumentTypes</key><array>
<dict><key>CFBundleTypeExtensions</key><array><string>mp4</string><string>mov</string><string>m4v</string><string>prproj</string><string>aep</string></array><key>CFBundleTypeRole</key><string>Viewer</string><key>LSHandlerRank</key><string>Alternate</string><key>CFBundleTypeName</key><string>Movie or Adobe video project</string></dict>
</array>
</dict></plist>
PLIST
codesign --force --sign - "$CONTENTS/Resources/Tools/blood-encoder"
codesign --force --sign - "$CONTENTS/Resources/Tools/blood-revise"
codesign --force --sign - "$CONTENTS/Resources/Tools/blood-compare"
codesign --force --sign - "$BUNDLE"
codesign --verify --deep --strict "$BUNDLE"
launch(){ /usr/bin/open -n "$BUNDLE"; }
case "$MODE" in
  run) launch ;;
  --debug) lldb -- "$CONTENTS/MacOS/BloodDesk" ;;
  --logs) launch; /usr/bin/log stream --info --style compact --predicate 'process == "BloodDesk"' ;;
  --telemetry) launch; /usr/bin/log stream --info --style compact --predicate "subsystem == \"$ID\"" ;;
  --verify) launch; sleep 2; pgrep -x BloodDesk ;;
  --package) echo "Built $BUNDLE" ;;
  *) echo 'Use run, --package, --verify, --logs, --telemetry or --debug';exit 2;;
esac
