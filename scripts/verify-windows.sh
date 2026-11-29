#!/bin/sh
# Runs the full `check` target on the Windows box against the commit checked out
# HERE (HEAD), without touching any branch there. The box's own checkout of
# rustcore is never a push target (git refuses it), so the commit travels to a
# throwaway ref named after its hash -- no force needed, nothing to clean up on
# a second run -- and the box checks it out detached, which is HEAD pointing at
# a commit instead of a branch.
#
# The box sleeps (S3) after 15 minutes idle and ssh input does not count as
# activity, so a build that outlives that gets cut off. ~/bin/keep-awake.ps1 on
# the box holds it awake for exactly the run; the request dies with its process,
# and its own ceiling covers a dropped ssh session. That script knows nothing
# about this project, so it lives on the box and not in this repo.
#
# The evidence comes home. The full check log used to stay in one remote file
# that the next run overwrote, and only a grep summary and three lines of tail
# reached this side: the rename regression's first record was "Other error."
# and nothing else, and reading one failing test's output took another ssh
# round trip, racing the next run. Now every run keeps
#   .git/verify-windows/<sha>-<stamp>/check.log      the whole build + ctest
#   .git/verify-windows/<sha>-<stamp>/LastTest.log   every test's full output
#   .git/verify-windows/<sha>-<stamp>/failed/*.log   one file per test that did
#                                                    not pass (ctest_failures.py)
# and appends one line to .git/verify-windows/runs.tsv (stamp, sha, exit,
# summary), so "which commit did Windows last check, and how did it go" is a
# lookup, not a memory. Under the git dir because it is per clone, untracked,
# and survives a wiped build tree. The remote copy sits in a directory of its
# own per run and is removed once it is home. LastTest.log is taken only when
# this run's ctest wrote it: a build that fails before ctest leaves the
# previous run's log in place, and that one is not this commit's evidence.
#
# usage: scripts/verify-windows.sh [remote] [repo dir on the remote]
#   defaults: win  dev/impulse
set -u
cd "$(dirname "$0")/.." || exit 2

remote=${1:-win}
repo=${2:-dev/impulse}
sha=$(git rev-parse --short=12 HEAD) || exit 2
ref=refs/verify/$sha
stamp=$(date +%Y%m%d-%H%M%S)
ledger_dir=$(git rev-parse --git-common-dir)/verify-windows
evidence=$ledger_dir/$sha-$stamp
remote_dir=/tmp/verify-$sha-$stamp

if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "verify-windows: tracked changes are not committed -- only HEAD ($sha) travels" >&2
fi

ssh_opts="-o BatchMode=yes -o ConnectTimeout=15"

# The check runs at the lowest priority, as the pre-commit hook does here:
# msys2's nice maps onto Windows priority classes (0 Normal, 5-10 BelowNormal,
# 15-19 Idle, measured on the box) and the class is inherited through bash,
# cmd /C, ninja and ctest. An idle box still gives the run every core; a box
# someone is using keeps its desktop. Priority covers CPU only -- memory and
# I/O stay with LINT_JOBS. QIMGV_HOOK_NICE=0 opts out, the hook's own switch,
# for a run that must not yield (timing-sensitive tests under foreground load).
if [ "${QIMGV_HOOK_NICE:-1}" = 0 ]; then
    run_nice=''
else
    run_nice='nice -n 19'
fi

# one ledger line per run, early exits included: an unreachable box is a fact
# about the run too
record() {
    mkdir -p "$ledger_dir" || return
    printf '%s\t%s\t%s\t%s\n' "$stamp" "$sha" "$1" "$2" >> "$ledger_dir/runs.tsv"
}

# The build's fan-out on the box. Priority yields CPU, but memory and I/O stay
# with the job count: ninja's default is every core, and a box with other work
# can cap it here (QIMGV_VERIFY_BUILD_JOBS=6). The knob travels to the remote
# shell with the build command; empty means the box's default, as before.
build_jobs=${QIMGV_VERIFY_BUILD_JOBS:-}
if [ -n "$build_jobs" ]; then
    echo "verify-windows: build fan-out capped at $build_jobs"
fi

# shellcheck disable=SC2086
ssh $ssh_opts "$remote" 'test -f ~/bin/keep-awake.ps1'
probe=$?
if [ "$probe" -eq 255 ]; then
    echo "verify-windows: $remote is not reachable (asleep? wake it and rerun)" >&2
    record 3 "not reachable"
    exit 3
elif [ "$probe" -ne 0 ]; then
    echo "verify-windows: ~/bin/keep-awake.ps1 is missing on $remote; it only needs to exist there, it blocks sleep via SetThreadExecutionState for -Seconds" >&2
    record 3 "keep-awake.ps1 missing"
    exit 3
fi
if ! git push -q "$remote" "HEAD:$ref"; then
    record 4 "push failed"
    exit 4
fi

# The remote half. Unquoted heredoc: \$ is for the remote shell, the rest is ours.
# SC2087 is the point: $repo, $ref and $remote_dir expand here, \$-escaped names
# on the box.
# shellcheck disable=SC2086,SC2087
ssh $ssh_opts "$remote" bash -s <<EOF
export MSYS2_ARG_CONV_EXCL='*'
cd $repo || exit 5
if [ -n "\$(git status --porcelain)" ]; then
    echo 'verify-windows: the box has uncommitted changes in $repo; not touching them' >&2
    exit 6
fi
mkdir -p $remote_dir || exit 5
orig=\$(git branch --show-current)
awake=''
cleanup() {
    [ -n "\$awake" ] && kill "\$awake" 2>/dev/null
    if [ -n "\$orig" ]; then git checkout -q "\$orig"; else git checkout -q --detach; fi
    git update-ref -d $ref
}
trap cleanup EXIT
git checkout -q --detach $ref || exit 7
powershell -NoProfile -ExecutionPolicy Bypass -File "\$(cygpath -w ~/bin/keep-awake.ps1)" -Seconds 2700 >/dev/null 2>&1 &
awake=\$!
echo "verify-windows: \$(git log --oneline -1) (was on \${orig:-detached HEAD})"
touch $remote_dir/started
echo "verify-windows: priority ${run_nice:-normal (QIMGV_HOOK_NICE=0)}"
# shellcheck disable=SC2086
$run_nice env ${build_jobs:+CMAKE_BUILD_PARALLEL_LEVEL=$build_jobs} cmake --build build --target check > $remote_dir/check.log 2>&1
rc=\$?
if [ build/Testing/Temporary/LastTest.log -nt $remote_dir/started ]; then
    cp build/Testing/Temporary/LastTest.log $remote_dir/LastTest.log
fi
grep -a -E 'tests passed|tests failed|\*\*\*Failed|\*\*\*Skipped|error:|FAILED:' $remote_dir/check.log | sort | uniq -c | head -30
tail -3 $remote_dir/check.log
echo "verify-windows: check exit \$rc"
exit \$rc
EOF
rc=$?

# Bring the evidence home whatever the exit: a red run is the one it is for.
mkdir -p "$evidence" || exit 2
fetch() {
    # SC2029 is the point: the path is ours, expanded here
    # shellcheck disable=SC2086,SC2029
    ssh $ssh_opts "$remote" "cat $remote_dir/$1" > "$evidence/$1" 2>/dev/null || rm -f "$evidence/$1"
}
fetch check.log
fetch LastTest.log
if [ -s "$evidence/check.log" ]; then
    # shellcheck disable=SC2086,SC2029
    ssh $ssh_opts "$remote" "rm -rf $remote_dir" 2>/dev/null
else
    echo "verify-windows: the check log did not come home; it is still in $remote:$remote_dir" >&2
fi

# ctest drops the failed count when there is none: "100% tests passed out of
# 467", not "..., 0 tests failed out of 467". The green run's ledger line read
# "no ctest summary" until the count became optional.
summary=$(grep -a -h -o -E '[0-9]+% tests passed(, [0-9]+ tests? failed)? out of [0-9]+' "$evidence/check.log" 2>/dev/null | tail -1)
[ -n "$summary" ] || summary="no ctest summary"
if [ -f "$evidence/LastTest.log" ]; then
    if command -v python3 > /dev/null 2>&1; then
        python3 -I scripts/ctest_failures.py "$evidence/LastTest.log" "$evidence/failed" > "$evidence/failed.txt"
        if [ -s "$evidence/failed.txt" ]; then
            echo "verify-windows: tests that did not pass, one file each:"
            sed 's/^/    /' "$evidence/failed.txt"
        fi
    else
        echo "verify-windows: python3 not found -- LastTest.log kept whole, not split" >&2
    fi
else
    echo "verify-windows: no LastTest.log from this run (did ctest start?)" >&2
fi
record "$rc" "$summary"
echo "verify-windows: evidence in $evidence"
echo "verify-windows: exit $rc"
exit $rc
