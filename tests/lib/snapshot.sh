#!/usr/bin/env bash
#########################################################################################
# Run a check on a COPY of the tree
# ---------------------------------
#
# A check reads the working tree for as long as it runs -- sources, test
# scripts, the binaries `make` rebuilds. Editing any of it under a running
# check grades a mix of two states, so the tree used to stay untouched until
# the check ended. `kq_snapshot_exec` takes the copy the check runs on
# instead: the tree is free to change while it runs.
#
# The copy lives in ONE directory, reused from one run to the next: rsync
# sends the differences and `make` rebuilds what changed. It holds the tree
# (without `.git`) and its own copy of the standard library, and the command
# runs there against the copy's own compiler, tools and VMs -- the
# environment the development environment sets (KOLOQ_STD_*) is redirected, nothing
# else.
#
# One check at a time per copy: a second one would resynchronise the tree
# under the first. KOLOQ_GATE_SNAPSHOT names another directory.
#########################################################################################

# kq_snapshot_exec <repo> <script relative to the repo> [arguments...]
kq_snapshot_exec() {
    local repo="$1" script="$2"
    shift 2
    # One copy PER REPOSITORY: two checkouts of the same user (Dev, CoDev) share
    # $TMPDIR, and two gates running at once on one copy resynchronised the tree
    # under each other -- a gate graded the other checkout's tree (2026-11-02).
    local tag
    tag="$(printf '%s' "$repo" | shasum | cut -c1-10)"
    local snap="${KOLOQ_GATE_SNAPSHOT:-${TMPDIR:-/tmp}/koloq-gate-snapshot-$tag}"
    if [ -z "${KOLOQ_STD_LIB:-}" ]; then
        echo "Error: the Koloq environment is not sourced." >&2
        exit 1
    fi
    mkdir -p "$snap/tree" "$snap/env"
    # A copy that lives inside the tree (TMPDIR=<tree>/.tmp, a TeamHub bot's) must not be
    # copied into itself: rsync failed with "send_files failed". `.tmp` is never part of the
    # tree checked, and neither is the directory that receives the copy.
    local snap_abs repo_abs inside=()
    snap_abs="$(cd "$snap" && pwd -P)"
    repo_abs="$(cd "$repo" && pwd -P)"
    case "$snap_abs/" in
        "$repo_abs"/*) inside=(--exclude "/${snap_abs#"$repo_abs"/}") ;;
    esac
    # --checksum: a file replaced by one of the same size and date (a `git mv` keeps the date)
    # was skipped, and the gate compared with the replaced one (the sweep baseline)
    rsync -a --checksum --delete --exclude .git --exclude .koloq-cache --exclude __pycache__ \
        --exclude /.tmp ${inside[@]+"${inside[@]}"} "$repo/" "$snap/tree/" || { echo "Error: the snapshot could not be taken." >&2; exit 1; }
    rsync -a --delete "$KOLOQ_STD_LIB/" "$snap/env/lib/" || exit 1
    echo "=== snapshot: $snap/tree ($(cd "$repo" && git rev-parse --short HEAD 2>/dev/null), $(cd "$repo" && git status --short 2>/dev/null | wc -l | tr -d ' ') file(s) changed) ==="
    exec env KOLOQ_STD_LIB="$snap/env/lib" bash "$snap/tree/$script" "$@"
}
