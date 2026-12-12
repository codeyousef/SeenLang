#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd -P -- "${BASH_SOURCE[0]%/*}/../.." && pwd -P)"
source "$ROOT_DIR/scripts/seen_cache_args.sh"
CAPPED_ENTRY="$ROOT_DIR/scripts/run_capped_regression.sh"
SCOPE=seen-return-snapshot
COMPILER="${COMPILER:-$ROOT_DIR/compiler_seen/target/seen}"
if [ "${SEEN_CAPPED_REGRESSION_ACTIVE:-0}" != 1 ]; then
    exec bash "$CAPPED_ENTRY" "$SCOPE" --compiler "$COMPILER" -- bash "$0"
fi
bash "$CAPPED_ENTRY" --verify-active "$SCOPE" --compiler "$COMPILER"
COMPILER="${SEEN_CAPPED_REGRESSION_COMPILER:-$COMPILER}"
# These allocation baselines require automatic drop and the full reference rules.
unset SEEN_INTERNAL_UNMIGRATED_TESTS
ATTESTED_SEEN="${SEEN_ATTESTED_COMPILER_RUNNER:?}"
run_compiler() { env -u SEEN_INTERNAL_UNMIGRATED_TESTS bash "$ATTESTED_SEEN" "$COMPILER" "$@"; }
TMP_DIR="$(mktemp -d "$SEEN_ARTIFACT_ROOT/return-snapshot.XXXXXX")"
FIXTURE_ARTIFACT_PREFIX=return-snapshot
source "$ROOT_DIR/scripts/compiled_fixture_support.sh"
source="$ROOT_DIR/tests/fixtures/return-snapshot/main.seen"
run_compiler check "$source" > "$TMP_DIR/values-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" values "$source"
done
source="$ROOT_DIR/tests/fixtures/open-generic-receiver/main.seen"
for profile in fast release undefined address; do
    compile_case "$profile" open-receiver "$source"
    compile_case "$profile" open-receiver-moved "$ROOT_DIR/tests/fixtures/open-generic-receiver/moved_fields.seen"
    grep -Fxq 'PASS: open receiver moved fields' "$TMP_DIR/open-receiver-moved-$profile.log"
    compile_case "$profile" open-receiver-dyn "$ROOT_DIR/tests/fixtures/open-generic-receiver/dyn_free.seen"
    grep -Fxq 'PASS: open receiver freed through dyn' "$TMP_DIR/open-receiver-dyn-$profile.log"
done
for invalid in conditional early; do
    status=0
    run_compiler compile "$ROOT_DIR/tests/fixtures/open-generic-receiver/$invalid.seen" \
        "$TMP_DIR/open-receiver-$invalid" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 \
        >"$TMP_DIR/open-receiver-$invalid.log" 2>&1 || status=$?
    case "$status" in
        0) echo "FAIL: unproved open generic receiver exit accepted: $invalid" >&2; exit 1 ;;
        124|137|143) exit "$status" ;;
    esac
    grep -Fq 'error[E_GENERIC_RECEIVER_CLEANUP]' "$TMP_DIR/open-receiver-$invalid.log"
done
source="$ROOT_DIR/tests/fixtures/try-propagate-ownership/main.seen"
run_compiler check "$source" > "$TMP_DIR/propagation-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" propagation "$source"
done
source="$ROOT_DIR/tests/fixtures/result-payload-detach/main.seen"
run_compiler check "$source" > "$TMP_DIR/detach-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" detach "$source"
    # The fixture checks both selections and exact bytes over 250 rounds; a
    # concrete user Result moves its payload in its own body, not via F20.
    rg -q -F "PASS: migrated Result storage transfers only its selected payload" "$TMP_DIR/detach-$profile.log" || {
        echo "FAIL: $profile does not detach the selected Result payload" >&2
        exit 1
    }
done
source="$ROOT_DIR/tests/fixtures/result-array-payload-detach/main.seen"
run_compiler check "$source" > "$TMP_DIR/array-detach-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" array-detach "$source"
    rg -q -F "PASS: migrated Result storage transfers only its selected array payload" "$TMP_DIR/array-detach-$profile.log" || {
        echo "FAIL: $profile does not detach the selected Result array payload" >&2
        exit 1
    }
done
source="$ROOT_DIR/tests/fixtures/array-relocation-layout/main.seen"
run_compiler check "$source" > "$TMP_DIR/relocation-layout-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" relocation-layout "$source"
done
source="$ROOT_DIR/tests/fixtures/array-pop-layout/main.seen"
run_compiler check "$source" > "$TMP_DIR/pop-layout-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" pop-layout "$source"
done

source="$ROOT_DIR/tests/fixtures/inline-storage-alignment/main.seen"
run_compiler check "$source" > "$TMP_DIR/inline-alignment-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" inline-alignment "$source"
    rg -q -F '@seen_arr_new_typed_ptr' "$TMP_DIR/inline-alignment-$profile-ir"/seen_module_*.ll || {
        echo "FAIL: $profile omitted typed Array layout allocation" >&2
        exit 1
    }
    rg -q -F 'getelementptr { i8, %WideValue }' "$TMP_DIR/inline-alignment-$profile-ir"/seen_module_*.ll || {
        echo "FAIL: $profile did not derive wide inline alignment from LLVM" >&2
        exit 1
    }
done

source="$ROOT_DIR/tests/fixtures/array-partial-construction/main.seen"
run_compiler check "$source" > "$TMP_DIR/array-partial-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" array-partial "$source"
done
echo 'PASS: deferred return snapshots, propagated owners, and inline storage'

# Preserve the original cyclic region oracle in every generated-code profile.
# Its heap String fields also require actual ownership cleanup at region exit.
source="$ROOT_DIR/tests/memory/test_region_cycle.seen"
run_compiler check "$source" > "$TMP_DIR/region-cycle-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" region-cycle "$source"
    rg -q -F 'ROUTED: cyclic graph of 5000 rooms released with its region' \
        "$TMP_DIR/region-cycle-$profile.log" || {
        echo "FAIL: $profile did not route the cyclic region regression" >&2
        exit 1
    }
done

source="$ROOT_DIR/tests/fixtures/native-linkedlist-strings/main.seen"
run_compiler check "$source" > "$TMP_DIR/linkedlist-strings-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" linkedlist-strings "$source"
done

source="$ROOT_DIR/tests/fixtures/regional-owner-finalization/main.seen"
run_compiler check "$source" > "$TMP_DIR/regional-owners-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" regional-owners "$source"
done

source="$ROOT_DIR/tests/fixtures/typed-branch-results/main.seen"
run_compiler check "$source" > "$TMP_DIR/typed-branches-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" typed-branches "$source"
done

source="$ROOT_DIR/tests/fixtures/async-value-lifetimes/main.seen"
run_compiler check "$source" > "$TMP_DIR/async-values-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" async-values "$source"
    rg -q -F '@seen_async_context_suspend' "$TMP_DIR/async-values-$profile-ir"/seen_module_*.ll || {
        echo "FAIL: $profile omitted coroutine allocator context switching" >&2
        exit 1
    }
done

source="$ROOT_DIR/tests/fixtures/boxed-owner-lifetimes/main.seen"
run_compiler check "$source" > "$TMP_DIR/boxed-owners-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" boxed-owners "$source"
done
for case in option_after_transfer result_after_transfer; do
    source="$ROOT_DIR/tests/fixtures/boxed-owner-lifetimes/invalid/$case.seen"
    if run_compiler check "$source" > "$TMP_DIR/$case.log" 2>&1; then
        echo "FAIL: $case allowed reuse of transferred boxed storage" >&2
        exit 1
    else
        rejection_status=$?
    fi
    case "$rejection_status" in
        124|125|126|127|137|143) exit "$rejection_status" ;;
    esac
    rg -q -F E_OWNERSHIP_USE_AFTER_MOVE "$TMP_DIR/$case.log" || {
        echo "FAIL: $case omitted the owner transfer diagnostic" >&2
        exit 1
    }
done

source="$ROOT_DIR/tests/fixtures/copy-region-escape/main.seen"
run_compiler check "$source" > "$TMP_DIR/copy-region-escape-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" copy-region-escape "$source"
done

source="$ROOT_DIR/tests/fixtures/native-branch-owner-sinks/main.seen"
run_compiler check "$source" > "$TMP_DIR/native-branch-owners-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" native-branch-owners "$source"
    grep -Fxq 'PASS: native owning branches preserve caller counts and release stored copies' \
        "$TMP_DIR/native-branch-owners-$profile.log"
done

source="$ROOT_DIR/tests/fixtures/stdlib-result-transfer/main.seen"
run_compiler check "$source" > "$TMP_DIR/stdlib-result-transfer-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" stdlib-result-transfer "$source"
    grep -Fxq 'PASS: Result forwarding transfers class String and Data payloads exactly once' \
        "$TMP_DIR/stdlib-result-transfer-$profile.log"
done

source="$ROOT_DIR/tests/fixtures/context-verdict-borrows/main.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/context-verdict-check.log" 2>&1
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" context-verdict "$source"
    grep -Fxq 'PASS: context verdicts borrow inputs and preserve validation mappings' \
        "$TMP_DIR/context-verdict-$profile.log"
done

source="$ROOT_DIR/tests/fixtures/json-tree-owned-copies/main.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/json-tree-copies-check.log" 2>&1
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" json-tree-copies "$source"
    grep -Fxq 'PASS: JSON tree copies preserve scratch and independently own nested payloads' \
        "$TMP_DIR/json-tree-copies-$profile.log"
done
source="$ROOT_DIR/tests/fixtures/json-tree-owned-copies/cycle.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_fixture fast json-tree-cycle "$source"
cycle_status=0
run_fixture fast json-tree-cycle || cycle_status=$?
case "$cycle_status" in
    0) echo 'FAIL: cyclic JSON tree clone succeeded' >&2; exit 1 ;;
    124|125|126|127|137|143) exit "$cycle_status" ;;
esac
grep -Fq 'JsonValue clone: cyclic value' "$TMP_DIR/json-tree-cycle-fast.log"

# Also exercise the actual default closure during the migration transition.
# Keep the strict all-stdlib gate above; this independent control preserves the
# same baseline assertion when production imports still disable generated glue.
unset SEEN_INTERNAL_MIGRATION_CHECK
source="$ROOT_DIR/tests/fixtures/json-tree-owned-copies/default-closure.seen"
run_compiler check "$source" > "$TMP_DIR/json-default-closure-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" json-default-closure "$source"
    grep -Fxq 'PASS: default JSON closure releases explicit nested owners exactly once' \
        "$TMP_DIR/json-default-closure-$profile.log"
done

source="$ROOT_DIR/tests/fixtures/simd-type-text-ownership/main.seen"
for closure in mixed strict; do
    unset SEEN_INTERNAL_MIGRATION_CHECK
    if [ "$closure" = strict ]; then export SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src; fi
    for profile in fast release undefined address; do
        compile_case "$profile" "simd-type-text-$closure" "$source"
        grep -Fxq 'PASS: SIMD type spelling releases intermediate and result String counts' "$TMP_DIR/simd-type-text-$closure-$profile.log"
    done
done
unset SEEN_INTERNAL_MIGRATION_CHECK

source="$ROOT_DIR/tests/fixtures/string-builder-ownership/main.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/string-builder-check.log" 2>&1
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" string-builder "$source"
    grep -Fxq 'PASS: StringBuilder owns buffer storage and releases exactly once' "$TMP_DIR/string-builder-$profile.log"
done
source="$ROOT_DIR/tests/fixtures/string-builder-ownership/invalid/reuse.seen"
if SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/string-builder-reuse.log" 2>&1; then
    echo 'FAIL: StringBuilder reuse after ownership transfer was accepted' >&2
    exit 1
else
    rejection_status=$?
fi
case "$rejection_status" in
    124|125|126|127|137|143) exit "$rejection_status" ;;
esac
rg -q -F E_OWNERSHIP_USE_AFTER_MOVE "$TMP_DIR/string-builder-reuse.log"

source="$ROOT_DIR/tests/fixtures/string-builder-ownership/nominal.seen"
run_compiler check "$source" > "$TMP_DIR/nominal-string-builder-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" nominal-string-builder "$source"
    grep -Fxq 'PASS: nominal StringBuilder preserves source ownership and layout' "$TMP_DIR/nominal-string-builder-$profile.log"
done

# Closure producers and indirect calls must agree on the internal Seen ABI.
source="$ROOT_DIR/tests/fixtures/option-consuming-extraction/typed-closures.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/typed-closures-check.log" 2>&1
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" typed-closures "$source"
    grep -Fxq 'PASS: typed closure signatures and owned String results' "$TMP_DIR/typed-closures-$profile.log"
done

# A bound capturing closure owns its environment: the captured String keeps
# its own count after the local releases its count (FEL-3165).
source="$ROOT_DIR/tests/fixtures/option-consuming-extraction/typed-closure-capture.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/typed-closure-capture-check.log" 2>&1
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" typed-closure-capture "$source"
    grep -Fxq 'PASS: an owned closure keeps its own String count' "$TMP_DIR/typed-closure-capture-$profile.log"
done

# Lexical function signatures retain non-Copy borrowed-result argument roots.
source="$ROOT_DIR/tests/fixtures/option-consuming-extraction/function-borrow-roots.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/function-borrow-roots-check.log" 2>&1
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" function-borrow-roots "$source"
    grep -Fxq 'PASS: lexical function results preserve actual surviving argument roots' "$TMP_DIR/function-borrow-roots-$profile.log"
done
for invalid in live temporary rootless; do
    status=0
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check \
        "$ROOT_DIR/tests/fixtures/option-consuming-extraction/function-borrow-$invalid-invalid.seen" \
        >"$TMP_DIR/function-borrow-$invalid-invalid.log" 2>&1 || status=$?
    case "$status" in
        0) echo "FAIL: unrooted lexical function result accepted: $invalid" >&2; exit 1 ;;
        124|125|126|127|137|143) exit "$status" ;;
    esac
    rg -q 'E_BORROW_CONFLICT|E_BORROW_ESCAPES|E_BORROW_RETURN_ROOT' "$TMP_DIR/function-borrow-$invalid-invalid.log"
done

# Consuming nullable extraction must preserve each payload representation and
# release only the header and optional aggregate box, never moved members.
for case_name in main nominal link queries nullable-signatures structural-payloads; do
    source="$ROOT_DIR/tests/fixtures/option-consuming-extraction/$case_name.seen"
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/option-extraction-$case_name-check.log" 2>&1
    for profile in fast release undefined address; do
        SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" "option-extraction-$case_name" "$source"
    done
done
for case_name in reuse-invalid link-wrapper-reuse-invalid scalar-reuse-invalid parameter-reuse-invalid lookup-invalid lookup-bound-invalid; do
    source="$ROOT_DIR/tests/fixtures/option-consuming-extraction/$case_name.seen"
    rejected_status=0
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/option-extraction-$case_name-check.log" 2>&1 || rejected_status=$?
    case "$rejected_status" in
        0) echo "FAIL: invalid nullable extraction accepted: $case_name" >&2; exit 1 ;;
        124|125|126|127|137|143) exit "$rejected_status" ;;
    esac
    rg -q 'E_OWNERSHIP_USE_AFTER_MOVE|E_BORROW_ESCAPES|E_OWNERSHIP_MOVE_FROM_PLACE' "$TMP_DIR/option-extraction-$case_name-check.log"
    # The rejection must be the fixture's own, never a library module's.
    rg -q -F -- "--> $source:" "$TMP_DIR/option-extraction-$case_name-check.log"
    if rg -q -- '--> .*/seen_std/' "$TMP_DIR/option-extraction-$case_name-check.log"; then
        echo "FAIL: nullable extraction rejection came from the standard library: $case_name" >&2; exit 1
    fi
done
# collections.map and StringHashMap lower to the native map: lookups lend,
# insertion and removeOrDefault move whole owners.
source="$ROOT_DIR/tests/fixtures/option-consuming-extraction/map-lookups.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/map-lookups-check.log" 2>&1
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" map-lookups "$source"
    grep -Fxq 'PASS: Map put, lookups and removals keep one owner per payload' "$TMP_DIR/map-lookups-$profile.log"
done
source="$ROOT_DIR/tests/fixtures/option-consuming-extraction/string-hash-map-lookups.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/string-hash-map-lookups-check.log" 2>&1
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" string-hash-map-lookups "$source"
    grep -Fxq 'PASS: StringHashMap insert, lookups and removals keep one owner per payload' "$TMP_DIR/string-hash-map-lookups-$profile.log"
done
source="$ROOT_DIR/tests/fixtures/option-consuming-extraction/none.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/option-extraction-none-check.log" 2>&1
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_fixture fast option-extraction-none "$source"
none_status=0
run_fixture fast option-extraction-none || none_status=$?
case "$none_status" in
    0) echo 'FAIL: intoSome on None succeeded' >&2; exit 1 ;;
    124|125|126|127|137|143) exit "$none_status" ;;
esac
rg -q 'Option_unwrap: called on (null|None)' "$TMP_DIR/option-extraction-none-fast.log"

# One explicit whole-owner protocol must work before and after stdlib migration.
source="$ROOT_DIR/tests/fixtures/string-builder-ownership/default-closure.seen"
unset SEEN_INTERNAL_MIGRATION_CHECK
for profile in fast release undefined address; do
    compile_case "$profile" explicit-string-builder-mixed "$source"
    grep -Fxq 'PASS: complete StringBuilder teardown works in mixed and strict closures' "$TMP_DIR/explicit-string-builder-mixed-$profile.log"
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" explicit-string-builder-strict "$source"
    grep -Fxq 'PASS: complete StringBuilder teardown works in mixed and strict closures' "$TMP_DIR/explicit-string-builder-strict-$profile.log"
done
source="$ROOT_DIR/tests/fixtures/string-builder-ownership/invalid/native_reuse.seen"
if SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/native-string-builder-reuse.log" 2>&1; then
    echo 'FAIL: StringBuilder reuse after native destruction was accepted' >&2
    exit 1
else
    rejection_status=$?
fi
case "$rejection_status" in
    124|125|126|127|137|143) exit "$rejection_status" ;;
esac
rg -q -F E_OWNERSHIP_USE_AFTER_MOVE "$TMP_DIR/native-string-builder-reuse.log"

# Parser-owned partial arrays must release true owners in both import closures.
source="$ROOT_DIR/tests/fixtures/json-parser-partial-cleanup/main.seen"
unset SEEN_INTERNAL_MIGRATION_CHECK
for profile in fast release undefined address; do
    compile_case "$profile" json-parser-partial-mixed "$source"
    grep -Fxq 'PASS: partial JSON parser cleanup consumes nested owners exactly once' "$TMP_DIR/json-parser-partial-mixed-$profile.log"
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" json-parser-partial-strict "$source"
    grep -Fxq 'PASS: partial JSON parser cleanup consumes nested owners exactly once' "$TMP_DIR/json-parser-partial-strict-$profile.log"
done

# Native owned-handle extraction bridge: preserve borrowed queries and
# prove transferred trees survive their parse result in both import closures.
for closure in mixed strict; do
    unset SEEN_INTERNAL_MIGRATION_CHECK
    if [ "$closure" = strict ]; then export SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src; fi
    for profile in fast release undefined address; do
        source="$ROOT_DIR/tests/fixtures/json-parser-owned-extraction/main.seen"
        compile_case "$profile" "json-parser-transfer-$closure" "$source"
        grep -Fxq 'PASS: parse-result transfers preserve independent tree ownership' "$TMP_DIR/json-parser-transfer-$closure-$profile.log"
        source="$ROOT_DIR/tests/fixtures/json-parser-owned-extraction/populated-false.seen"
        compile_fixture "$profile" "json-parser-populated-false-$closure" "$source"
        cleanup_status=0
        run_fixture "$profile" "json-parser-populated-false-$closure" || cleanup_status=$?
        case "$cleanup_status" in
            0) echo 'FAIL: populated false parser cleanup succeeded' >&2; exit 1 ;;
            124|125|126|127|137|143) exit "$cleanup_status" ;;
        esac
        grep -Fq 'JsonParseResult cleanup requires an empty transferred payload' "$TMP_DIR/json-parser-populated-false-$closure-$profile.log"
    done
done

# Own method generics cannot silently erase hierarchy allocation layout.
source="$ROOT_DIR/tests/fixtures/inherited-owner-drop/generic-method-invalid.seen"
if run_compiler check "$source" > "$TMP_DIR/generic-hierarchy-method.log" 2>&1; then
    echo 'FAIL: unsupported generic hierarchy method was accepted' >&2
    exit 1
else
    rejection_status=$?
fi
case "$rejection_status" in
    124|125|126|127|137|143) exit "$rejection_status" ;;
esac
rg -q -F E_GENERIC_METHOD_SPECIALIZATION "$TMP_DIR/generic-hierarchy-method.log"

source="$ROOT_DIR/tests/fixtures/inherited-owner-drop/generic-method-forward-invalid.seen"
rejection_status=0
compile_fixture fast generic-hierarchy-method-forward "$source" || rejection_status=$?
case "$rejection_status" in
    0) echo 'FAIL: forwarded generic hierarchy method was silently erased' >&2; exit 1 ;;
    124|125|126|127|137|143) exit "$rejection_status" ;;
esac
rg -q -F E_GENERIC_METHOD_SPECIALIZATION "$TMP_DIR/generic-hierarchy-method-forward-fast.compile.log"

# Owning upcasts retain the concrete allocator and destructor, including parent
# user bodies, wide derived fields, heterogeneous chains, regions and Link.
source="$ROOT_DIR/tests/fixtures/inherited-owner-drop/main.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/inherited-owners-check.log" 2>&1
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" inherited-owners "$source"
    grep -Fxq 'PASS: inherited owners preserve concrete cleanup, regions, Link and constant-stack chains' "$TMP_DIR/inherited-owners-$profile.log"
    rg -q -F 'call void @seen_drop_frames_push' "$TMP_DIR/inherited-owners-$profile-ir"/seen_module_*.ll
done
source="$ROOT_DIR/tests/fixtures/inherited-owner-drop/reuse-invalid.seen"
rejection_status=0
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/inherited-owners-reuse.log" 2>&1 || rejection_status=$?
case "$rejection_status" in
    0) echo 'FAIL: owning base upcast was classified Copy' >&2; exit 1 ;;
    124|125|126|127|137|143) exit "$rejection_status" ;;
esac
rg -q -F E_OWNERSHIP_USE_AFTER_MOVE "$TMP_DIR/inherited-owners-reuse.log"
source="$ROOT_DIR/tests/fixtures/inherited-owner-drop/foreign-layout-invalid.seen"
rejection_status=0
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_fixture fast inherited-foreign-layout "$source" || rejection_status=$?
case "$rejection_status" in
    0) echo 'FAIL: inherited descriptor silently changed foreign ABI' >&2; exit 1 ;;
    124|125|126|127|137|143) exit "$rejection_status" ;;
esac
rg -q -F E_CLASS_LAYOUT "$TMP_DIR/inherited-foreign-layout-fast.compile.log"
source="$ROOT_DIR/tests/fixtures/inherited-owner-drop/mixed-storage.seen"
unset SEEN_INTERNAL_MIGRATION_CHECK
for profile in fast release undefined address; do
    compile_case "$profile" inherited-storage-mixed "$source"
    grep -Fxq 'PASS: mixed inherited owners retain concrete storage geometry' "$TMP_DIR/inherited-storage-mixed-$profile.log"
done

source="$ROOT_DIR/tests/fixtures/inherited-owner-drop/scoped.seen"
SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src run_compiler check "$source" > "$TMP_DIR/inherited-scoped-check.log" 2>&1
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" inherited-scoped "$source"
    grep -Fxq 'PASS: inherited scoped schemas preserve partial inline ownership' "$TMP_DIR/inherited-scoped-$profile.log"
done

source="$ROOT_DIR/tests/fixtures/inherited-owner-drop/chain-order.seen"
for profile in fast release undefined address; do
    SEEN_INTERNAL_MIGRATION_CHECK=seen_std.src compile_case "$profile" inherited-chain-order "$source"
    grep -Fxq 'PASS: ordinary and inherited chains preserve body and field order' "$TMP_DIR/inherited-chain-order-$profile.log"
done

source="$ROOT_DIR/tests/fixtures/member-slot-address/main.seen"
run_compiler check "$source" > "$TMP_DIR/member-slot-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" member-slot "$source"
done

source="$ROOT_DIR/tests/fixtures/bound-method-demand/main.seen"
run_compiler check "$source" > "$TMP_DIR/bound-method-check.log" 2>&1
for profile in fast release undefined address; do
    compile_case "$profile" bound-method "$source"
    grep -Fxq 'PASS: bound methods use actual mutable class contracts and exact owning release' "$TMP_DIR/bound-method-$profile.log"
done
for invalid in reuse-invalid consuming-run-invalid consuming-event-invalid; do
for operation in check compile; do
    status=0
    if [ "$operation" = check ]; then
        run_compiler check "$ROOT_DIR/tests/fixtures/bound-method-demand/$invalid.seen" > "$TMP_DIR/bound-method-$invalid-$operation.log" 2>&1 || status=$?
    else
        run_compiler compile "$ROOT_DIR/tests/fixtures/bound-method-demand/$invalid.seen" "$TMP_DIR/bound-method-reuse" --fast ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"} --jobs 1 --opt-jobs 1 > "$TMP_DIR/bound-method-$invalid-$operation.log" 2>&1 || status=$?
    fi
    case "$status" in
        0) echo "FAIL: actual consuming bound method accepted reuse ($operation)" >&2; exit 1 ;;
        124|125|126|127|137|143) exit "$status" ;;
    esac
    grep -Fq 'E_OWNERSHIP_USE_AFTER_MOVE' "$TMP_DIR/bound-method-$invalid-$operation.log"
done
done
status=0
run_compiler check "$ROOT_DIR/tests/fixtures/bound-method-demand/unsafe-bound-invalid.seen" > "$TMP_DIR/bound-method-unsafe.log" 2>&1 || status=$?
case "$status" in
    0) echo 'FAIL: unsafe bound method became a safe generic call' >&2; exit 1 ;;
    124|125|126|127|137|143) exit "$status" ;;
esac
grep -Fq 'E_UNSAFE_REQUIRED' "$TMP_DIR/bound-method-unsafe.log"
