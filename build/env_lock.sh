#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Who uses the installed toolchain: one build at a time, one check at a time per
# checkout, and no build while a check runs
# --------------------------------------------------------------------------------
#
# Sessions share one development environment (KOLOQ_STD_BIN, KOLOQ_STD_LIB,
# KOLOQ_STD_DOC) and may share one checkout. `build/build.sh` rewrites the
# environment; `tests/run_checks.sh` runs on ONE copy of the checkout per repository
# (tests/lib/snapshot.sh), which a second check would resynchronise under the first,
# and its gate runs `koloq-check` from KOLOQ_STD_BIN.
#
# The marks live in `<KOLOQ_STD_BIN>/../.lock/`: `build/` for the build, `check-<pid>/`
# for each check, each holding its pid, its start and its checkout. A mark is a
# directory made by `mkdir` (atomic, on Linux and macOS alike); it is removed when its
# script ends, fails or is interrupted. A mark whose process is gone (a session killed,
# a machine restarted) is removed when it is next seen, with a note.
#
# Each script announces itself first, then looks for the others and withdraws if one is
# there: two that start together cannot both go on.
#########################################################################################

nx_lock_root() {
    echo "$(dirname "${KOLOQ_STD_BIN:?the Koloq environment is not sourced}")/.lock"
}

# "pid N, since T, <checkout>" of the mark <dir>.
_nx_lock_describe() {
    echo "pid $(cat "$1/pid" 2>/dev/null), since $(cat "$1/since" 2>/dev/null), $(cat "$1/repo" 2>/dev/null)"
}

# Whether the mark <dir> is alive; a dead one is removed.
_nx_lock_alive() {
    local pid
    pid="$(cat "$1/pid" 2>/dev/null || true)"
    if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
        return 0
    fi
    # A mark being made has no pid yet: read it again a second later.
    if [ -z "$pid" ]; then
        sleep 1
        pid="$(cat "$1/pid" 2>/dev/null || true)"
        if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
            return 0
        fi
    fi
    echo "note: removing a stale mark of a process that is gone: $1 ($(_nx_lock_describe "$1"))" >&2
    rm -rf "$1"
    return 1
}

_nx_lock_write() {
    echo "$$" >"$1/pid"
    date '+%Y-%m-%d %H:%M:%S' >"$1/since"
    echo "${2:-$(pwd -P)}" >"$1/repo"
}

# nx_build_lock: takes the build's mark, or exits 1 when a build or a check runs.
# A build.sh that a build runs (KOLOQ_ENV_LOCK=build) goes on under its mark.
nx_build_lock() {
    [ "${KOLOQ_ENV_LOCK:-}" = build ] && return 0
    local root mark c
    root="$(nx_lock_root)"
    mkdir -p "$root"
    mark="$root/build"
    if ! mkdir "$mark" 2>/dev/null; then
        if _nx_lock_alive "$mark" || ! mkdir "$mark" 2>/dev/null; then
            echo "error: a build is already running ($(_nx_lock_describe "$mark")): build when it ends" >&2
            exit 1
        fi
    fi
    _nx_lock_write "$mark"
    for c in "$root"/check-*; do
        [ -d "$c" ] || continue
        if _nx_lock_alive "$c"; then
            rm -rf "$mark"
            echo "error: a check is running ($(_nx_lock_describe "$c")): build when it ends" >&2
            exit 1
        fi
    done
    export KOLOQ_ENV_LOCK=build
    trap 'rm -rf "'"$mark"'"' EXIT
    trap 'exit 130' INT
    trap 'exit 143' TERM
}

# nx_check_lock <checkout>: takes this check's mark (KQ_CHECK_MARK, exported: the check
# goes on in its copy of the tree under the same process, `exec`, which removes it), or
# exits 1 when a build runs or another check of the same checkout does.
nx_check_lock() {
    local repo="$1" root mark c
    root="$(nx_lock_root)"
    mkdir -p "$root"
    mark="$root/check-$$"
    rm -rf "$mark"
    mkdir "$mark"
    _nx_lock_write "$mark" "$repo"
    if [ -d "$root/build" ] && _nx_lock_alive "$root/build"; then
        rm -rf "$mark"
        echo "error: a build is running ($(_nx_lock_describe "$root/build")): check when it ends" >&2
        exit 1
    fi
    for c in "$root"/check-*; do
        [ -d "$c" ] && [ "$c" != "$mark" ] || continue
        if [ "$(cat "$c/repo" 2>/dev/null)" = "$repo" ] && _nx_lock_alive "$c"; then
            rm -rf "$mark"
            echo "error: a check of this checkout is running ($(_nx_lock_describe "$c")): its copy of the tree is shared, check when it ends" >&2
            exit 1
        fi
    done
    export KQ_CHECK_MARK="$mark"
}
