#!/bin/bash
# OpenSKY's installer for a Mac: double-click it (the first time: right-click > Open > Open - it isn't signed).
# It lets the installer program beside it run (macOS holds back downloaded programs) and starts it: a checklist of
# what's ready, and the steps as a menu - make the data from your own game, copy it and the program to the Vita.
cd "$(dirname "$0")" || exit 1
TOOL=""
for f in opensky-data-macos-arm64 opensky-data-macos; do [ -f "$f" ] && TOOL="$f" && break; done
if [ -z "$TOOL" ]; then
	echo "The installer program (opensky-data-macos-arm64) isn't in this folder: put it beside this file."
	read -r -p "Press Enter to close." _
	exit 1
fi
xattr -d com.apple.quarantine "$TOOL" 2>/dev/null
chmod +x "$TOOL"
"./$TOOL" "$@"
