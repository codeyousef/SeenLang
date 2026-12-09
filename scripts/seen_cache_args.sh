#!/usr/bin/env bash
# Object-cache policy for test-harness compiles. Source this file, then pass
#   ${SEEN_CACHE_ARGS[@]+"${SEEN_CACHE_ARGS[@]}"}
# where a compile would otherwise pass --no-cache.
#
# With SEEN_OBJECT_CACHE_DIR set to an absolute directory, the compiler keeps
# its source-object and IR caches there. Entries are verified by content
# identity and written atomically, so concurrent test compiles may share the
# directory, and SEEN_CACHE_ARGS is empty. Without it, SEEN_CACHE_ARGS is
# --no-cache: an uncached test compile must never fall back to the checkout's
# .seen_cache, which compiler bootstraps share.
#
# Compiles whose assertions depend on fresh code generation keep a literal
# --no-cache instead: cache, incremental and reproducibility tests, and
# --emit-module-ir-dir or --emit-llvm output (a cache hit emits no module IR).
#
# run_attested_seen.sh restores --no-cache for a compiler that predates
# SEEN_OBJECT_CACHE_DIR. A script that runs a compiler directly calls
# seen_cache_args_for_compiler with it instead.
seen_cache_args_init() {
    SEEN_CACHE_ARGS=(--no-cache)
    case "${SEEN_OBJECT_CACHE_DIR:-}" in
        '') ;;
        /*) SEEN_CACHE_ARGS=() ;;
        *)
            printf 'ERROR: SEEN_OBJECT_CACHE_DIR must be an absolute path: %s\n' \
                "$SEEN_OBJECT_CACHE_DIR" >&2
            return 2
            ;;
    esac
}

# A compiler without SEEN_OBJECT_CACHE_DIR support would ignore the variable
# and cache in its working directory's .seen_cache, so it keeps --no-cache.
seen_cache_args_for_compiler() {
    seen_cache_args_init || return
    if [ "${#SEEN_CACHE_ARGS[@]}" -eq 0 ] &&
        ! LC_ALL=C grep -aqF SEEN_OBJECT_CACHE_DIR -- "$1" 2>/dev/null; then
        SEEN_CACHE_ARGS=(--no-cache)
    fi
}

seen_cache_args_init || exit 2
