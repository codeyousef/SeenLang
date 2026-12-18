#!/usr/bin/env bash
# Shared software-reference driver and test-only SDK probe setup.
[ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" = 1 ] || {
    echo 'RESOURCE STOP: Vulkan reference fixtures require an attested capped regression' >&2
    exit 126
}
# Preparation is separate so explicit native fixture clients can install their
# shared sources into the owning manifest project before the frozen compile.
seen_prepare_vulkan_fixture_project() {
    local fixtures="$ROOT_DIR/tests/production_gpu_runtime"
    local project="$TMP_DIR/vulkan-native-project"
    if [ ! -d "$project" ]; then
        mkdir -- "$project" || return
        printf '%s\n' 'manifest-version = 1' '[project]' \
            'name = "vulkan_native_fixture"' 'version = "0.23.0"' 'language = "en"' \
            '[dependencies]' \
            "seen_compute = { path = \"$ROOT_DIR/packages/seen_compute\", allow = [\"unsafe\"] }" \
            "seen_inference = { path = \"$ROOT_DIR/packages/seen_inference\", allow = [\"unsafe\"] }" \
            "seen_vulkan_compute = { path = \"$ROOT_DIR/packages/seen_vulkan_compute\", allow = [\"ffi\", \"unsafe\", \"file\"] }" \
            '[package-grants]' '"seen/compute" = ["unsafe"]' '"seen/inference" = ["unsafe"]' \
            '"seen/vulkan-compute" = ["ffi", "file", "unsafe"]' \
            '[native.dependencies]' 'vulkan = {}' > "$project/Seen.toml" || return
        cp -- "$fixtures/"*_fixture_support.seen "$fixtures/resource_assertions.seen" "$project/" || return
    fi
}
# Native execution opts into the loader through a real project manifest.
# CPU import/ABI fixtures keep compile_fixture and never enter this project.
compile_vulkan_fixture() {
    local profile=$1 name=$2 source=$3
    local fixtures="$ROOT_DIR/tests/production_gpu_runtime"
    local project="$TMP_DIR/vulkan-native-project"
    if [ "${source%/*}" != "$fixtures" ] || [ ! -f "$source" ]; then
        echo 'FAIL: native Vulkan fixture must belong to the shared fixture directory' >&2
        return 126
    fi
    seen_prepare_vulkan_fixture_project || return
    cp -- "$source" "$project/${source##*/}" || return
    if [ ! -f "$project/Seen.lock" ]; then
        (cd -- "$project" && run_compiler pkg fetch --offline) \
            > "$TMP_DIR/vulkan-native-project-prepare.log" 2>&1 || {
            cat -- "$TMP_DIR/vulkan-native-project-prepare.log" >&2
            return 1
        }
    fi
    compile_fixture "$profile" "$name" "$project/${source##*/}"
}
seen_prepare_vulkan_reference() {
    local candidate reference_icd="${SEEN_VULKAN_REFERENCE_ICD:-}"
    if [ -n "$reference_icd" ]; then
        case "$reference_icd" in /*) ;; *) echo 'FAIL: explicit Vulkan reference ICD must be absolute' >&2; return 1 ;; esac
        [ -f "$reference_icd" ] && [ ! -L "$reference_icd" ] || { echo 'FAIL: explicit Vulkan reference ICD is not a regular manifest' >&2; return 1; }
    else
        for candidate in /usr/share/vulkan/icd.d/lvp_icd.json /usr/share/vulkan/icd.d/lvp_icd.x86_64.json; do
            if [ -f "$candidate" ] && [ ! -L "$candidate" ]; then reference_icd=$candidate; break; fi
        done
        [ -n "$reference_icd" ] || { echo 'FAIL: explicit Mesa Vulkan reference ICD is unavailable' >&2; return 1; }
    fi
    export VK_DRIVER_FILES="$reference_icd" LP_NUM_THREADS=1
    timeout --foreground --kill-after=5s 60s clang -std=c11 -Wall -Wextra -Werror \
        "$ROOT_DIR/tests/production_gpu_runtime/vulkan_abi_oracle.c" -o "$TMP_DIR/vulkan-abi-oracle" || return
    "$TMP_DIR/vulkan-abi-oracle" > "$TMP_DIR/vulkan-abi-oracle.log" || return
    timeout --foreground --kill-after=5s 60s clang -std=c11 -O1 -g -Wall -Wextra -Werror \
        -fPIC -shared "$ROOT_DIR/tests/production_gpu_runtime/vulkan_fault_driver.c" -ldl \
        -o "$TMP_DIR/vulkan-fault-driver.so" || return
    timeout --foreground --kill-after=5s 60s clang -std=c11 -O1 -g -Wall -Wextra -Werror \
        -fno-omit-frame-pointer -fsanitize=address -fPIC -shared \
        "$ROOT_DIR/tests/production_gpu_runtime/vulkan_fault_driver.c" -ldl \
        -o "$TMP_DIR/vulkan-fault-driver-address.so" || return
    FIXTURE_ASAN_PRELOAD_LIBRARY="$TMP_DIR/vulkan-fault-driver-address.so"
    # Owner-approved scoped driver leak attribution (FEL-1111), as Gate D uses:
    # the installed loader/ICD leaks on instance teardown without any Seen
    # code, so ASan runs accept only leaks from approved driver modules that
    # are no larger than this same-driver SDK-only control. A failed control
    # build leaves strict leak checking unchanged.
    seen_use_vulkan_leak_control 1
}
# Select the SDK-only control for the next ASan runs: it repeats the instance
# lifecycle <cycles> times, matching a fixture that tears down that many
# instances, so the bound stays "no more than the same-run control".
seen_use_vulkan_leak_control() {
    local cycles=$1 control="$TMP_DIR/vulkan-driver-leak-control-$1"
    case "$cycles" in ''|*[!0-9]*|0) echo 'FAIL: Vulkan leak control cycles must be positive' >&2; return 1 ;; esac
    FIXTURE_ASAN_DRIVER_LEAK_PROFILE=
    FIXTURE_ASAN_DRIVER_LEAK_CONTROL=
    if [ -x "$control" ] || timeout --foreground --kill-after=5s 60s clang -std=c11 -O1 -g \
        -fno-omit-frame-pointer -fsanitize=address -Wall -Wextra -Werror -DSEEN_CONTROL_CYCLES="$cycles" \
        "$ROOT_DIR/tests/expanded_gate_0_accelerator_certification/driver_leak_controls/vulkan_instance_control.c" \
        -lvulkan -o "$control" > "$control.log" 2>&1; then
        FIXTURE_ASAN_DRIVER_LEAK_PROFILE=vulkan
        FIXTURE_ASAN_DRIVER_LEAK_CONTROL=$control
    fi
}
seen_verify_vulkan_sanitizer_library_rejections() {
    local name=$1 status case_name library digest expected
    [ "${SEEN_VULKAN_ASAN_PREFLIGHT_ROOT:-}" != "$TMP_DIR" ] || return 0
    ln -s -- "$FIXTURE_ASAN_PRELOAD_LIBRARY" "$TMP_DIR/sanitizer-probe-link.so" || return
    for case_name in missing-hash wrong-hash foreign-root symlink not-elf; do
        library=$FIXTURE_ASAN_PRELOAD_LIBRARY
        digest=$(sha256sum -- "$library" | cut -d ' ' -f1)
        case "$case_name" in
            missing-hash) digest=none; expected='requires a SHA-256 identity' ;;
            wrong-hash) digest=$(printf '%064d' 0); expected='SHA-256 mismatch' ;;
            foreign-root) library=/usr/lib/libm.so.6; expected='escaped the exact target root' ;;
            symlink) library="$TMP_DIR/sanitizer-probe-link.so"; expected='escaped the exact target root' ;;
            not-elf) library="$TMP_DIR/vulkan-abi-oracle.log"; digest=$(sha256sum -- "$library" | cut -d ' ' -f1); expected='is not ELF' ;;
        esac
        status=0
        bash "$ROOT_DIR/scripts/run_asan_in_hard_memory_scope.sh" \
            --target-root "$TMP_DIR" --compile-log "$TMP_DIR/$name-address.log" \
            --fixture-preload "$library" --fixture-preload-sha256 "$digest" \
            -- "$TMP_DIR/$name-address" > "$TMP_DIR/sanitizer-library-rejection-$case_name.log" 2>&1 || status=$?
        [ "$status" = 126 ] && rg -Fq "$expected" "$TMP_DIR/sanitizer-library-rejection-$case_name.log" || {
            echo "FAIL: sanitizer fixture library rejection $case_name (status $status)" >&2; return 1;
        }
    done
    SEEN_VULKAN_ASAN_PREFLIGHT_ROOT=$TMP_DIR
    echo 'PASS: sanitizer fixture library identity root symlink and ELF rejections'
}
seen_run_vulkan_fault() {
    local profile=$1 name=$2 mode=$3 expected=$4
    if [ "$profile" = address ]; then seen_verify_vulkan_sanitizer_library_rejections "$name" || return; fi
    SEEN_VULKAN_FIXTURE_FAULT="$mode" LD_PRELOAD="$TMP_DIR/vulkan-fault-driver.so" \
        LLVM_PROFILE_FILE="$TMP_DIR/fault-$name-$mode.profraw" \
        run_fixture "$profile" "$name" "$mode" "$expected" || return
    cp -- "$TMP_DIR/$name-$profile.log" "$TMP_DIR/fault-$name-$mode-$profile.log" || return
    cp -- "$TMP_DIR/$name-$profile.run.status" "$TMP_DIR/fault-$name-$mode-$profile.status" || return
}
seen_run_vulkan_reference() {
    SEEN_VULKAN_FIXTURE_FAULT=none LD_PRELOAD="$TMP_DIR/vulkan-fault-driver.so" \
        run_fixture "$@"
}
