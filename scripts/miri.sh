#!/bin/sh
# Check the pure Rust semantics under Miri, then verify the race instrument
# still reports its deliberately armed data race.
# The explicit selection below excludes engine_tests and watcher_live_tests,
# which exercise OS file watching and synchronization outside Miri's scope.
# Requires: rustup toolchain nightly with the miri component.
set -u
cd "$(dirname "$0")/../engine/qimgv-engine" || exit 2

if ! cargo +nightly miri --version >/dev/null 2>&1; then
    echo "MIRI: cargo +nightly miri not available — rustup component add miri --toolchain nightly"
    exit 2
fi

echo "== pure layer =="
PROPTEST_CASES=8 MIRIFLAGS="-Zmiri-disable-isolation" RUSTUP_TOOLCHAIN=nightly \
    cargo +nightly miri test --lib --test watcher_tests --test watcher_apply_tests \
        --test model_tests --test property_tests --test meta_tests || {
    echo "MIRI: pure layer failed"
    exit 1
}

echo "== armed race test =="
out=$(MIRIFLAGS="-Zmiri-disable-isolation" RUSTUP_TOOLCHAIN=nightly \
    cargo +nightly miri test --test race_arm -- --ignored 2>&1) || true
printf '%s\n' "$out" | grep -E "Data race detected|test result" | tail -4
case "$out" in
    *"Data race detected"*)
        echo "MIRI: armed and reporting — pass"
        exit 0
        ;;
    *"test result: ok"*)
        echo "MIRI: armed test PASSED — the instrument is dead"
        exit 1
        ;;
    *)
        echo "MIRI: armed run failed without a race report"
        exit 1
        ;;
esac
