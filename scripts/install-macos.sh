#!/bin/bash
# Install or update the alantian/moonlight-qt ("vibe" fork) macOS build without the
# Gatekeeper "unidentified developer" prompt.
#
# Builds are not Developer-ID signed/notarized. Browsers mark downloads as quarantined, which
# makes macOS block them; downloads made with curl/gh are not quarantined, and this script also
# clears the flag explicitly.
#
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/alantian/moonlight-qt/vibe/scripts/install-macos.sh | bash
#   bash install-macos.sh                 # latest GitHub Release (no login needed)
#   bash install-macos.sh --tag v6.2.0-vibe.2
#   bash install-macos.sh --ci [branch]   # newest successful CI build of a branch (default: vibe); needs `gh auth login`
#   bash install-macos.sh --run <run-id>  # a specific CI run; needs `gh auth login`
#   bash install-macos.sh --dmg <file>    # install a DMG you already have
# Options: --dest <dir> (default /Applications), --no-launch
set -euo pipefail

REPO="alantian/moonlight-qt"
DEST="/Applications"
MODE="release"; ARG=""; LAUNCH=1

die() { echo "error: $*" >&2; exit 1; }
need() { command -v "$1" >/dev/null 2>&1 || die "$1 is required${2:+ ($2)}"; }

while [ $# -gt 0 ]; do
  case "$1" in
    --tag) MODE="tag"; ARG="${2:?--tag needs a value}"; shift 2 ;;
    --ci) MODE="ci"; if [ $# -gt 1 ] && [ "${2#-}" = "$2" ]; then ARG="$2"; shift; fi; shift ;;
    --run) MODE="run"; ARG="${2:?--run needs a run id}"; shift 2 ;;
    --dmg) MODE="dmg"; ARG="${2:?--dmg needs a file}"; shift 2 ;;
    --dest) DEST="${2:?--dest needs a directory}"; shift 2 ;;
    --no-launch) LAUNCH=0; shift ;;
    -h|--help) sed -n '2,20p' "$0" 2>/dev/null || true; exit 0 ;;
    *) die "unknown option: $1 (see --help)" ;;
  esac
done

[ "$(uname -s)" = "Darwin" ] || die "this script is for macOS"
need hdiutil; need ditto; need xattr

WORK="$(mktemp -d "${TMPDIR:-/tmp}/moonlight-install.XXXXXX")"
MOUNT=""
cleanup() {
  if [ -n "$MOUNT" ]; then hdiutil detach -quiet "$MOUNT" >/dev/null 2>&1 || true; fi
  rm -rf "$WORK"
}
trap cleanup EXIT

download_release() {  # $1 = "latest" or "tags/<tag>"
  need curl
  local api="https://api.github.com/repos/$REPO/releases/$1" url
  # The unsigned build (Moonlight.app); the signed "Moonlight-Vibe-<tag>.dmg" is a plain download
  url="$(curl -fsSL "$api" | grep -o '"browser_download_url": *"[^"]*\.dmg"' | { grep -v '/Moonlight-Vibe-[^/"]*\.dmg"' || true; } | head -n1 | sed 's/.*"\(https[^"]*\)"/\1/')" \
    || die "could not query $api"
  [ -n "$url" ] || die "no .dmg asset found in release ($1)"
  echo ">> downloading $url"
  curl -fL --progress-bar -o "$WORK/Moonlight.dmg" "$url"
  DMG="$WORK/Moonlight.dmg"
}

download_ci() {  # $1 = run id (may be empty), $2 = branch
  need gh "brew install gh && gh auth login"
  local run="$1"
  if [ -z "$run" ]; then
    run="$(gh run list -R "$REPO" --workflow Build --branch "$2" --status success --limit 1 --json databaseId --jq '.[0].databaseId')"
    [ -n "$run" ] && [ "$run" != "null" ] || die "no successful CI build found for branch '$2'"
  fi
  echo ">> downloading macOS artifact from CI run $run"
  gh run download -R "$REPO" "$run" --pattern 'Moonlight-macOS-*' -D "$WORK/ci"
  DMG="$(find "$WORK/ci" -name '*.dmg' -print | head -n1)"
  [ -n "$DMG" ] || die "no .dmg in the macOS artifact of run $run"
}

DMG=""
case "$MODE" in
  release) download_release latest ;;
  tag) download_release "tags/$ARG" ;;
  ci) download_ci "" "${ARG:-vibe}" ;;
  run) download_ci "$ARG" "" ;;
  dmg) [ -f "$ARG" ] || die "no such file: $ARG"; DMG="$ARG" ;;
esac

echo ">> mounting $(basename "$DMG")"
MOUNT="$(hdiutil attach -nobrowse -readonly -noautoopen "$DMG" | grep -o '/Volumes/.*$' | head -n1)"
[ -n "$MOUNT" ] && [ -d "$MOUNT" ] || die "failed to mount the DMG"
APP="$(find "$MOUNT" -maxdepth 2 -name 'Moonlight.app' -type d | head -n1)"
[ -n "$APP" ] || die "Moonlight.app not found in the DMG"

if pgrep -xq Moonlight; then
  echo ">> quitting the running Moonlight"
  osascript -e 'tell application "Moonlight" to quit' >/dev/null 2>&1 || true
  for _ in 1 2 3 4 5 6 7 8 9 10; do pgrep -xq Moonlight || break; sleep 1; done
  pgrep -xq Moonlight && die "Moonlight is still running; quit it and re-run"
fi

TARGET="$DEST/Moonlight.app"
if [ ! -e "$TARGET" ] && [ -d "$DEST/.Moonlight.app.old" ]; then
  echo ">> restoring the app left aside by an interrupted run"
  mv "$DEST/.Moonlight.app.old" "$TARGET" 2>/dev/null || sudo mv "$DEST/.Moonlight.app.old" "$TARGET"
fi
SUDO=""
if [ ! -w "$DEST" ] || { [ -e "$TARGET" ] && [ ! -w "$TARGET" ]; }; then
  echo ">> $DEST is not writable; using sudo"
  SUDO="sudo"
fi
# Re-run safe: copy next to the target first, then swap, so an interruption never leaves
# /Applications without a working Moonlight.app. Leftovers from an interrupted run are removed.
STAGE="$DEST/.Moonlight.app.installing"
OLD="$DEST/.Moonlight.app.old"
$SUDO rm -rf "$STAGE" "$OLD"
echo ">> installing to $TARGET"
$SUDO ditto "$APP" "$STAGE"
$SUDO xattr -dr com.apple.quarantine "$STAGE" 2>/dev/null || true
if [ -e "$TARGET" ]; then
  $SUDO mv "$TARGET" "$OLD"
fi
if ! $SUDO mv "$STAGE" "$TARGET"; then
  # Put the previous version back if the swap failed
  [ -e "$OLD" ] && $SUDO mv "$OLD" "$TARGET"
  die "failed to move the new app into place"
fi
$SUDO rm -rf "$OLD"

VERSION="$(defaults read "$TARGET/Contents/Info" CFBundleShortVersionString 2>/dev/null || echo '?')"
echo ">> installed Moonlight $VERSION"
if [ "$LAUNCH" = 1 ]; then open "$TARGET"; fi
