#!/usr/bin/env bash
# Build the pinned SDL3 shared library into an empty directory. Ubuntu 24.04
# has no SDL3 package; the WP-11 package contracts need its dummy video and
# audio drivers and its virtual gamepad, so no desktop backend is built.
set -euo pipefail
VERSION=3.4.22
SHA256=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
fail() { echo "ci-sdl3: $*" >&2; exit 1; }
[ "$#" -eq 1 ] || fail "usage: build_ci_sdl3.sh <empty output directory>"
OUTPUT=$(cd -P -- "$1" && pwd -P) || fail "output directory is missing"
[ -z "$(ls -A -- "$OUTPUT")" ] || fail "output directory is not empty"

archive="$OUTPUT/SDL3-$VERSION.tar.gz"
curl --fail --silent --show-error --location --proto '=https' --retry 3 --max-time 180 \
    --output "$archive" \
    "https://github.com/libsdl-org/SDL/releases/download/release-$VERSION/SDL3-$VERSION.tar.gz" ||
    fail "could not download SDL $VERSION"
printf '%s  %s\n' "$SHA256" "$archive" | sha256sum --check --status ||
    fail "SDL $VERSION source does not match its pinned SHA-256"
tar -xzf "$archive" -C "$OUTPUT"
cmake -S "$OUTPUT/SDL3-$VERSION" -B "$OUTPUT/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_UNIX_CONSOLE_BUILD=ON \
    -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_KMSDRM=OFF -DSDL_VULKAN=OFF -DSDL_OPENGL=OFF \
    -DSDL_OPENGLES=OFF -DSDL_GPU=OFF -DSDL_CAMERA=OFF \
    -DSDL_HIDAPI=ON -DSDL_HIDAPI_LIBUSB=OFF -DSDL_VIRTUAL_JOYSTICK=ON >"$OUTPUT/cmake.log" 2>&1 ||
    { tail -n 40 "$OUTPUT/cmake.log" >&2; fail "SDL $VERSION did not configure"; }
# The CI scope allows 24 tasks.
ninja -C "$OUTPUT/build" -j 4 >"$OUTPUT/build.log" 2>&1 ||
    { tail -n 40 "$OUTPUT/build.log" >&2; fail "SDL $VERSION did not build"; }
mkdir -- "$OUTPUT/lib"
cp -a -- "$OUTPUT"/build/libSDL3.so* "$OUTPUT/lib/"
[ -L "$OUTPUT/lib/libSDL3.so" ] && [ -e "$OUTPUT/lib/libSDL3.so.0" ] ||
    fail "SDL $VERSION produced no shared library"
echo "PASS: SDL $VERSION"
