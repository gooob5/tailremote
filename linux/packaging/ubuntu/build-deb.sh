#!/usr/bin/env bash
# Build the Ubuntu .deb from this checkout without modifying it.
#
#   linux/packaging/ubuntu/build-deb.sh [--version X.Y.Z] [--nocheck] [--out DIR]
#                                       [--update-repo OWNER/REPO]
#
# --update-repo: GitHub repository whose releases in-app updates come from
# (default: upstream LewisOrton/tailremote).
#
# Copies the tree to a scratch directory, places debian/ at its root, stamps
# the version into debian/changelog, and runs dpkg-buildpackage -b.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
VERSION=""
OUT="$ROOT/dist"
NOCHECK=0
UPDATE_REPO=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --version) VERSION="$2"; shift 2 ;;
    --out) OUT="$2"; shift 2 ;;
    --nocheck) NOCHECK=1; shift ;;
    --update-repo) UPDATE_REPO="$2"; shift 2 ;;
    *) echo "unknown arg $1" >&2; exit 2 ;;
  esac
done
if [[ -z "$VERSION" ]]; then
  VERSION="$(grep -m1 -oE "^## .*[0-9]+\.[0-9]+\.[0-9]+" "$ROOT/CHANGELOG.md" | grep -oE "[0-9]+\.[0-9]+\.[0-9]+" | head -1 || true)"
  VERSION="${VERSION:-2.2.0}"
fi
CODENAME="$(. /etc/os-release 2>/dev/null && echo "${VERSION_CODENAME:-noble}")"
SERIES_VER="$(. /etc/os-release 2>/dev/null && echo "${VERSION_ID:-24.04}")"
DEBVER="${VERSION}+ubuntu${SERIES_VER}"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
SRC="$WORK/tailremote-$VERSION"
mkdir -p "$SRC"
# Tracked files only (no build dirs, no local state); fall back to a filtered copy.
if git -C "$ROOT" rev-parse >/dev/null 2>&1; then
  # Working-tree state of tracked + untracked-but-not-ignored files; skip
  # files deleted in the working tree but still in the index.
  (cd "$ROOT" && git ls-files -z --cached --others --exclude-standard \
    | perl -0ne 'chop; print "$_\0" if -e $_ && !-d $_' \
    | xargs -0 tar -cf - --no-recursion) | tar -xf - -C "$SRC"
else
  tar -C "$ROOT" --exclude=.git --exclude='build*' --exclude=dist -cf - . | tar -xf - -C "$SRC"
fi
cp -a "$HERE/debian" "$SRC/debian"
if [[ -n "$UPDATE_REPO" ]]; then
  [[ "$UPDATE_REPO" =~ ^[A-Za-z0-9-]+/[A-Za-z0-9._-]+$ ]] || { echo "bad --update-repo '$UPDATE_REPO'" >&2; exit 2; }
  printf '%s\n' "$UPDATE_REPO" > "$SRC/debian/update-repo"
fi
sed -i "1s/.*/tailremote (${DEBVER}) ${CODENAME}; urgency=medium/" "$SRC/debian/changelog"
# Reproducible: fixed timestamp from the changelog/commit.
export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-$(git -C "$ROOT" log -1 --format=%ct 2>/dev/null || date +%s)}"

opts=(-b -us -uc)
[[ $NOCHECK == 1 ]] && export DEB_BUILD_OPTIONS="${DEB_BUILD_OPTIONS:-} nocheck"
(cd "$SRC" && dpkg-buildpackage "${opts[@]}")
mkdir -p "$OUT"
cp "$WORK"/tailremote_*.deb "$OUT"/
ls -l "$OUT"/tailremote_*.deb
