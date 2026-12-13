#!/bin/sh
# Compile une appli de src/ et copie le .nro dans apps/.  Usage : tools/build.sh HomeLED
set -e
APP="$1"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export DEVKITPRO="${DEVKITPRO:-/opt/devkitpro}" DEVKITA64="${DEVKITA64:-/opt/devkitpro/devkitA64}"
TMP="${TMPDIR:-/tmp}/nolekstore-build/$APP"   # make ne supporte pas les espaces dans les chemins
rm -rf "$TMP" && mkdir -p "$TMP"
cp -R "$ROOT/src/$APP/." "$TMP/"
rm -rf "$TMP/build"
make -C "$TMP" -j8
mkdir -p "$ROOT/apps/$APP"
cp "$TMP/$APP.nro" "$ROOT/apps/$APP/"
echo "OK : apps/$APP/$APP.nro"
