#!/usr/bin/env bash
# Compile and run the idiomatic Kotlin versions of the safety corpus safe/
# programs and compare their output with safe/<name>/expected.txt.
#
# Usage: run_kotlin.sh <kotlin-lib-dir> <corpus-dir> <out-dir>
#   kotlin-lib-dir  directory holding kotlin-compiler-embeddable-*.jar,
#                   kotlin-stdlib-*.jar and their dependencies (for example
#                   the lib/ directory of a Gradle distribution)
#   corpus-dir      directory holding safe/<name>/expected.txt
#   out-dir         scratch directory for class files
set -euo pipefail

if [ "$#" -ne 3 ]; then
    echo "usage: $0 <kotlin-lib-dir> <corpus-dir> <out-dir>" >&2
    exit 2
fi
lib="$1"
corpus="$2"
out="$3"
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
stdlib="$(ls "$lib"/kotlin-stdlib-[0-9]*.jar | head -n 1)"
failures=0
for dir in "$here"/*/; do
    name="$(basename "$dir")"
    expected="$corpus/safe/$name/expected.txt"
    [ -f "$dir/Main.kt" ] || continue
    rm -rf "${out:?}/$name"
    java -cp "$lib/*" org.jetbrains.kotlin.cli.jvm.K2JVMCompiler \
        "$dir/Main.kt" -d "$out/$name" -no-reflect -no-stdlib -cp "$stdlib" \
        >/dev/null
    got="$(java -cp "$out/$name:$stdlib" MainKt)"
    if [ "$got" = "$(cat "$expected")" ]; then
        echo "passed  $name  $got"
    else
        echo "FAILED  $name  got '$got' expected '$(cat "$expected")'"
        failures=$((failures + 1))
    fi
done
exit "$failures"
