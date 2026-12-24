#!/usr/bin/env bash
# 0.24 WP-11: the direct-FFI media/platform packages (seen/lua, seen/openal,
# seen/sdl3, seen/gamepad, seen/window, seen/audio) compile and run their
# contracts against the real system libraries, headless: OpenAL Soft's null
# output, SDL3's dummy video/audio drivers and an SDL virtual gamepad.
# seen/steam is verified to LLVM IR and run against a stand-in library
# (Steamworks is proprietary and not installed on test hosts). X11 and Wayland
# run on private servers without a screen. A missing system library is a
# failure, not a skip.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
COMPILER="${COMPILER:-${SEEN_BIN:-$ROOT_DIR/compiler_seen/target/seen}}"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-wp11-media-packages

if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != "1" ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0" "$@"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER_PREFIX=(bash "${SEEN_ATTESTED_COMPILER_RUNNER:?}")
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/seen-wp11-media.XXXXXX")"
case "$TMP_DIR" in
    "$SEEN_ARTIFACT_ROOT"/seen-wp11-media.*) ;;
    *) echo "Error: unsafe WP-11 artifact path: $TMP_DIR" >&2; exit 1 ;;
esac
cleanup() {
    local status=$?
    if [ "$status" -ne 0 ] || [ -n "${SEEN_KEEP_TMP:-}" ]; then
        echo "Preserved WP-11 package artifacts: $TMP_DIR (status $status)" >&2
        exit "$status"
    fi
    [ -d "$TMP_DIR" ] && [ ! -L "$TMP_DIR" ] &&
        [ "$(dirname -- "$TMP_DIR")" = "$SEEN_ARTIFACT_ROOT" ] || exit 1
    rm -rf -- "$TMP_DIR"
}
trap cleanup EXIT

# Zero-stub policy: no unbacked seen_al_*/seen_gamepad_*/seen_lua_* symbols.
if grep -rnE '\bseen_(al|gamepad|lua)_' "$ROOT_DIR/seen_std" "$ROOT_DIR/packages" \
    --include='*.seen' >"$TMP_DIR/stubs.txt"; then
    cat "$TMP_DIR/stubs.txt" >&2
    echo "FAIL: unbacked stub symbols remain" >&2
    exit 1
fi

for lib in liblua5.4.so libopenal.so libSDL3.so; do
    ldconfig -p 2>/dev/null | grep -Fq " $lib " || [ -e "/usr/lib/$lib" ] ||
        [ -e "/usr/lib/x86_64-linux-gnu/$lib" ] || {
        echo "FAIL: $lib is not installed (needed by the WP-11 package contracts)" >&2
        exit 1
    }
done

compile_package_test() {
    local package="$1" source="$2" output="$3"
    ( cd "$ROOT_DIR/packages/$package" &&
        timeout --foreground --kill-after=10s 600s \
            "${COMPILER_PREFIX[@]}" "$COMPILER" compile "$source" "$output" --fast \
            ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --no-fork \
            >"$output.compile.log" 2>&1 ) || {
        tail -c 32768 "$output.compile.log" >&2
        echo "FAIL: $package: $source did not compile" >&2
        exit 1
    }
}

run_contract() {
    local name="$1" expected="$2"; shift 2
    local output
    output="$(env "$@" timeout --foreground --kill-after=5s 120s "$TMP_DIR/$name" 2>&1)" || {
        printf '%s\n' "$output" >&2
        echo "FAIL: $name exited non-zero" >&2
        exit 1
    }
    printf '%s\n' "$output" | grep -Fxq "$expected" || {
        printf '%s\n' "$output" >&2
        echo "FAIL: $name did not report: $expected" >&2
        exit 1
    }
    echo "$expected"
}

python3 - "$TMP_DIR/tone.wav" <<'PY'
import struct, sys, wave
with wave.open(sys.argv[1], "wb") as out:
    out.setnchannels(2)
    out.setsampwidth(2)
    out.setframerate(22050)
    out.writeframes(struct.pack("<4h", 1000, -1000, 8192, -8192))
PY

compile_package_test seen_lua tests/lua_contract.seen "$TMP_DIR/lua"
compile_package_test seen_openal tests/openal_contract.seen "$TMP_DIR/openal"
compile_package_test seen_sdl3 tests/sdl3_contract.seen "$TMP_DIR/sdl3"
compile_package_test seen_gamepad tests/gamepad_contract.seen "$TMP_DIR/gamepad"
compile_package_test seen_window tests/window_contract.seen "$TMP_DIR/window"
compile_package_test seen_audio tests/audio_contract.seen "$TMP_DIR/audio"

for binary in lua openal sdl3 gamepad window audio; do
    readelf -d "$TMP_DIR/$binary" | grep -q NEEDED || {
        echo "FAIL: $binary has no dynamic library dependencies" >&2
        exit 1
    }
done
readelf -d "$TMP_DIR/lua" | grep -Fq 'liblua5.4.so' || { echo "FAIL: seen/lua is not linked to liblua5.4" >&2; exit 1; }
readelf -d "$TMP_DIR/openal" | grep -Fq 'libopenal.so' || { echo "FAIL: seen/openal is not linked to libopenal" >&2; exit 1; }
readelf -d "$TMP_DIR/gamepad" | grep -Fq 'libSDL3.so' || { echo "FAIL: seen/gamepad is not linked to libSDL3" >&2; exit 1; }

SDL_HEADLESS=(SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy)
run_contract lua "PASS: seen/lua runs Lua 5.4 code through the C API"
run_contract openal "PASS: seen/openal runs the OpenAL device, buffer and source lifecycle" \
    ALSOFT_DRIVERS=null
run_contract sdl3 "PASS: seen/sdl3 runs windows, events and audio streams headless" "${SDL_HEADLESS[@]}"
run_contract gamepad "PASS: seen/gamepad normalizes, edges and polls an SDL3 gamepad" "${SDL_HEADLESS[@]}"
run_contract window "PASS: seen/window opens, resizes and decodes SDL3 events headless" "${SDL_HEADLESS[@]}"
run_contract audio "PASS: seen/audio decodes WAV, mixes exactly and feeds an SDL3 device" \
    "${SDL_HEADLESS[@]}" SEEN_AUDIO_TEST_WAV="$TMP_DIR/tone.wav"

# seen/steam: emitted IR verifies and calls the real SteamAPI_* entry points.
( cd "$ROOT_DIR/packages/seen_steam" &&
    timeout --foreground --kill-after=10s 600s \
        "${COMPILER_PREFIX[@]}" "$COMPILER" compile tests/steam_ir_contract.seen \
        "$TMP_DIR/steam" --fast --no-cache --no-fork \
        --emit-module-ir-dir "$TMP_DIR/steam-ir" --stop-after-ir \
        >"$TMP_DIR/steam.compile.log" 2>&1 ) || {
    tail -c 32768 "$TMP_DIR/steam.compile.log" >&2
    echo "FAIL: seen/steam did not compile to IR" >&2
    exit 1
}
bash "$ROOT_DIR/scripts/seen_ir_verify.sh" "$TMP_DIR"/steam-ir/*.ll >/dev/null
for symbol in SteamAPI_Init SteamAPI_RunCallbacks SteamAPI_Shutdown SteamAPI_IsSteamRunning; do
    # grep reads the files itself: `cat | grep -q` fails under pipefail
    # when grep stops early and cat takes SIGPIPE.
    grep -Eqh "^declare .*@$symbol\(" "$TMP_DIR"/steam-ir/*.ll || {
        echo "FAIL: seen/steam IR does not declare $symbol" >&2
        exit 1
    }
done
echo "PASS: seen/steam emits verified IR against the SteamAPI C ABI"

# The same package run against a stand-in library with that C ABI.
mkdir -p "$TMP_DIR/steam-lib"
clang++ -O1 -shared -fPIC -Wall -Werror \
    "$ROOT_DIR/packages/seen_steam/tests/steam_api_stub.cpp" \
    -o "$TMP_DIR/steam-lib/libsteam_api.so"
LIBRARY_PATH="$TMP_DIR/steam-lib${LIBRARY_PATH:+:$LIBRARY_PATH}" \
    compile_package_test seen_steam tests/steam_abi_contract.seen "$TMP_DIR/steam-abi"
cat >"$TMP_DIR/steam.want" <<'EOF'
false false false true
false false true true true true false
0.25 true 3.5 false
-7 true 12
false false true false false 4096 true
false true false
EOF
LD_LIBRARY_PATH="$TMP_DIR/steam-lib" timeout --foreground --kill-after=5s 120s \
    "$TMP_DIR/steam-abi" >"$TMP_DIR/steam.got" 2>&1 || {
    tail -c 4096 "$TMP_DIR/steam.got" >&2
    echo "FAIL: seen/steam contract exited non-zero" >&2
    exit 1
}
diff -u "$TMP_DIR/steam.want" "$TMP_DIR/steam.got" || {
    echo "FAIL: seen/steam reads C bool or float values wrongly" >&2
    exit 1
}
echo "PASS: seen/steam reads one-byte bools and 32-bit floats"

# seen/platform-linux: ALSA null PCM, PipeWire, libevdev; X11 on a private Xvfb.
compile_package_test seen_platform_linux tests/platform_linux_contract.seen "$TMP_DIR/platform-linux"
compile_package_test seen_platform_linux tests/x11_contract.seen "$TMP_DIR/x11"
run_contract platform-linux "PASS: seen/platform-linux drives ALSA, PipeWire and libevdev directly"
command -v Xvfb >/dev/null 2>&1 || { echo "FAIL: Xvfb is required for the X11 contract" >&2; exit 1; }
XVFB_DISPLAY=""
for candidate in $(seq 97 140); do
    [ -e "/tmp/.X11-unix/X$candidate" ] || [ -e "/tmp/.X$candidate-lock" ] && continue
    XVFB_DISPLAY=":$candidate"
    break
done
[ -n "$XVFB_DISPLAY" ] || { echo "FAIL: no free X display number for Xvfb" >&2; exit 1; }
Xvfb "$XVFB_DISPLAY" -screen 0 640x480x24 -nolisten tcp -ac >"$TMP_DIR/xvfb.log" 2>&1 &
XVFB_PID=$!
stop_xvfb() { kill "$XVFB_PID" 2>/dev/null || true; wait "$XVFB_PID" 2>/dev/null || true; }
if ! python3 - "$XVFB_PID" "${XVFB_DISPLAY#:}" <<'PY'
import os
import socket
import sys
import time

pid = int(sys.argv[1])
path = "/tmp/.X11-unix/X" + sys.argv[2]
for _ in range(400):
    try:
        os.kill(pid, 0)
    except OSError:
        sys.exit(2)
    sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        sock.settimeout(0.2)
        sock.connect(path)
        sys.exit(0)
    except OSError:
        pass
    finally:
        sock.close()
    time.sleep(0.05)
sys.exit(1)
PY
then
    stop_xvfb
    cat "$TMP_DIR/xvfb.log" >&2 || true
    echo "FAIL: Xvfb did not become ready on $XVFB_DISPLAY" >&2
    exit 1
fi
if ! run_contract x11 "PASS: seen/platform-linux X11 drives libxcb directly" \
    SEEN_X11_TEST_DISPLAY="$XVFB_DISPLAY" DISPLAY=; then
    stop_xvfb
    exit 1
fi
stop_xvfb

# Wayland: the package against a private compositor that has no screen.
XDG_SHELL="$(pkg-config --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml"
wayland-scanner server-header "$XDG_SHELL" "$TMP_DIR/xdg-shell-server.h"
wayland-scanner private-code "$XDG_SHELL" "$TMP_DIR/xdg-shell.c"
read -ra WAYLAND_FLAGS <<<"$(pkg-config --cflags --libs wayland-server)"
clang -O1 -Wall -Wextra -Wno-unused-parameter -Werror -I"$TMP_DIR" \
    "$ROOT_DIR/packages/seen_platform_linux/tests/wayland_compositor.c" "$TMP_DIR/xdg-shell.c" \
    -o "$TMP_DIR/compositor" "${WAYLAND_FLAGS[@]}"
compile_package_test seen_platform_linux tests/wayland_contract.seen "$TMP_DIR/wayland"
# A socket path has room for 107 characters, so the directory must be short.
WAYLAND_RUNTIME="$(mktemp -d /tmp/seen-wl.XXXXXX)"
XDG_RUNTIME_DIR="$WAYLAND_RUNTIME" timeout --foreground --kill-after=5s 60s \
    "$TMP_DIR/compositor" seen-test >"$TMP_DIR/compositor.got" 2>"$TMP_DIR/compositor.err" &
COMPOSITOR_PID=$!
for _ in $(seq 1 100); do
    [ -S "$WAYLAND_RUNTIME/seen-test" ] && break
    sleep 0.05
done
wayland_status=0
( run_contract wayland "PASS: seen/platform-linux Wayland drives libwayland-client directly" \
    XDG_RUNTIME_DIR="$WAYLAND_RUNTIME" WAYLAND_DISPLAY= SEEN_WAYLAND_TEST_DISPLAY=seen-test ) ||
    wayland_status=$?
if [ "$wayland_status" = 0 ]; then
    # The compositor ends when its client leaves.
    wait "$COMPOSITOR_PID" || wayland_status=$?
else
    kill "$COMPOSITOR_PID" 2>/dev/null || true
    wait "$COMPOSITOR_PID" 2>/dev/null || true
fi
rm -rf -- "${WAYLAND_RUNTIME:?}"
[ "$wayland_status" = 0 ] || {
    cat "$TMP_DIR/compositor.err" >&2
    echo "FAIL: the Wayland contract or its compositor failed" >&2
    exit 1
}
diff -u "$ROOT_DIR/packages/seen_platform_linux/tests/wayland_requests.txt" "$TMP_DIR/compositor.got" || {
    echo "FAIL: the compositor saw other requests" >&2
    exit 1
}

# seen/platform-windows: cross-compiled for Windows x64 (executed on Windows CI;
# Wine needs more than the verified 24-task scope).
( cd "$ROOT_DIR/packages/seen_platform_windows" &&
    timeout --foreground --kill-after=10s 600s \
        "${COMPILER_PREFIX[@]}" "$COMPILER" compile tests/windows_contract.seen \
        "$TMP_DIR/windows-contract.exe" --fast --target windows-x86_64 --no-cache --no-fork \
        >"$TMP_DIR/windows.compile.log" 2>&1 ) || {
    tail -c 32768 "$TMP_DIR/windows.compile.log" >&2
    echo "FAIL: seen/platform-windows did not cross-compile" >&2
    exit 1
}
# Read the import table once: `objdump | grep -q` under pipefail fails when
# grep exits early and objdump takes SIGPIPE.
x86_64-w64-mingw32-objdump -p "$TMP_DIR/windows-contract.exe" >"$TMP_DIR/windows-imports.txt"
for dll in USER32.dll KERNEL32.dll xinput1_4.dll; do
    grep -Fiq "DLL Name: $dll" "$TMP_DIR/windows-imports.txt" || {
        echo "FAIL: the Windows contract does not import $dll" >&2
        exit 1
    }
done
echo "PASS: seen/platform-windows cross-compiles against User32, Kernel32 and XInput"
echo "PASS: 0.24 WP-11 direct-FFI media packages"
