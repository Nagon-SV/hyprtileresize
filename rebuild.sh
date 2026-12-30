#!/usr/bin/env bash
# Build hyprtileresize against the currently installed Hyprland headers.
# Run after every Hyprland update.
set -euo pipefail

DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
SRC="$DIR/main.cpp"
DEST="$DIR/hyprtileresize.so"

command -v g++ >/dev/null || { echo "g++ not found (install gcc)" >&2; exit 1; }
command -v pkg-config >/dev/null || { echo "pkg-config not found" >&2; exit 1; }
pkg-config --exists hyprland || { echo "Hyprland headers not found (pkg-config package 'hyprland')" >&2; exit 1; }

CXXFLAGS="$(pkg-config --cflags hyprland)"
LIBS="$(pkg-config --libs hyprland)"

g++ -std=c++23 -O2 -shared -fPIC --no-gnu-unique -Wno-narrowing \
    $CXXFLAGS "$SRC" -o "$DEST.tmp" $LIBS
mv -f "$DEST.tmp" "$DEST"

echo "Built: $DEST"
echo "Load:  hyprctl plugin load \"$DEST\""
echo "Reload an already loaded build (new inode, no relogin needed):"
echo "  hyprctl plugin unload \"$DEST\" && hyprctl plugin load \"$DEST\""
