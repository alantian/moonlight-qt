#!/bin/bash
# Signs a deployed Moonlight.app for Developer ID distribution / notarization, inside-out:
#   1. every Mach-O file in the bundle except the main executable (dylibs, Qt plugins, QML
#      plugins under Contents/Resources, framework binaries), deepest path first,
#   2. every nested bundle (*.framework, *.app, *.appex, *.xpc), deepest first,
#   3. the app itself, with the optional entitlements file.
# Each signature uses the hardened runtime and a secure timestamp, which notarization requires
# for all nested code. This replaces `codesign --deep`, which does not reach Mach-O files outside
# the standard nested-code locations (e.g. QML plugins in Contents/Resources/qml).
#
# usage: codesign-macos-app.sh <path/to/App.app> <signing identity (name or SHA-1)> [entitlements.plist]
set -euo pipefail

APP=${1:-}
IDENTITY=${2:-}
ENTITLEMENTS=${3:-}

if [ -z "$APP" ] || [ -z "$IDENTITY" ] || [ ! -d "$APP/Contents" ]; then
  echo "usage: $0 <App.app> <identity> [entitlements.plist]" 1>&2
  exit 2
fi
if [ -n "$ENTITLEMENTS" ] && [ ! -f "$ENTITLEMENTS" ]; then
  echo "Entitlements file not found: $ENTITLEMENTS" 1>&2
  exit 2
fi

MAIN_EXE=$(/usr/libexec/PlistBuddy -c "Print :CFBundleExecutable" "$APP/Contents/Info.plist")

sign() {
  codesign --force --options runtime --timestamp --sign "$IDENTITY" "$@"
}

# Sorts newline-separated paths by depth, deepest first (paths may contain spaces).
deepest_first() {
  awk -F/ '{ print NF "\t" $0 }' | sort -t "$(printf '\t')" -k1,1nr | cut -f2-
}

echo "Signing nested Mach-O files"
find "$APP/Contents" -type f ! -path "$APP/Contents/MacOS/$MAIN_EXE" -print | deepest_first |
while IFS= read -r f; do
  case "$(file -b "$f")" in
    Mach-O*) sign "$f" ;;
  esac
done

echo "Signing nested bundles"
find "$APP/Contents" -type d \( -name '*.framework' -o -name '*.app' -o -name '*.appex' -o -name '*.xpc' \) -print | deepest_first |
while IFS= read -r b; do
  sign "$b"
done

echo "Signing $APP"
if [ -n "$ENTITLEMENTS" ]; then
  sign --entitlements "$ENTITLEMENTS" "$APP"
else
  sign "$APP"
fi

codesign --verify --deep --strict --verbose=2 "$APP"
