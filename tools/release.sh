#!/bin/bash
# The beta's programs, stamped with the release's name (the title screen shows it): dist/OpenSKY_Native.vpk (the native
# build, OSKY00003: its own drawing, no shader compiler needed on the Vita) and dist/opensky.vpk (the vitaGL build,
# OSKY00001), both git-ignored, and what's in them listed - the program, its parameters, its icon, the native one's
# shaders, nothing else.
#   tools/release.sh beta-1
set -e
cd "$(dirname "$0")/.."
NAME="${1:?usage: tools/release.sh beta-1}"
sed -i '' "s/^#define BUILD_STAMP .*/#define BUILD_STAMP \"$NAME\"/" engine/src/buildstamp.h
(cd engine/build && make -j8 > /tmp/opensky-make.log 2>&1) || { grep error /tmp/opensky-make.log | head; sed -i '' "s/^#define BUILD_STAMP .*/#define BUILD_STAMP \"dev\"/" engine/src/buildstamp.h; echo "BUILD FAILED"; exit 1; }
if [ ! -d engine/build-native ]; then cmake -S engine -B engine/build-native -DOPENSKY_NATIVE=ON > /dev/null; fi
cmake -S engine -B engine/build-native -DOPENSKY_NATIVE=ON > /dev/null # (its shader set's file list read again)
(cd engine/build-native && make -j8 > /tmp/opensky-make-native.log 2>&1) || { grep error /tmp/opensky-make-native.log | head; sed -i '' "s/^#define BUILD_STAMP .*/#define BUILD_STAMP \"dev\"/" engine/src/buildstamp.h; echo "NATIVE BUILD FAILED"; exit 1; }
mkdir -p dist
cp engine/build/opensky.vpk dist/opensky.vpk
cp engine/build-native/opensky.vpk dist/OpenSKY_Native.vpk
sed -i '' "s/^#define BUILD_STAMP .*/#define BUILD_STAMP \"dev\"/" engine/src/buildstamp.h  # (the repo keeps "dev")
unzip -l dist/opensky.vpk
unzip -l dist/OpenSKY_Native.vpk | tail -3
(cd dist && shasum -a 256 OpenSKY_Native.vpk opensky.vpk > SHA256SUMS.txt)
echo "dist/OpenSKY_Native.vpk and dist/opensky.vpk: build $NAME"
