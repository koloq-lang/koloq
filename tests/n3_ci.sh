#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# One part of the N3 on a fresh CI machine (.github/workflows/n3.yml)
# --------------------------------------------------------------------
#
# The machine has nothing of Koloq: the toolchain is built from the published seed into a
# development environment, then the part runs.
#
#   tests/n3_ci.sh deps             the system's packages: apk (Alpine) or apt-get (Debian,
#                                   Ubuntu), as root in a container; brew under macOS;
#                                   nothing under Windows (the workflow installs vcpkg's)
#   tests/n3_ci.sh part <part> <devenv>
#                                   the environment at <devenv>, build/build.sh all, then the
#                                   part: a b c d under Linux and macOS (tests/n3_parts.sh),
#                                   a b g under Windows (a and b the native suite's stages as
#                                   on POSIX, g the whole Windows gate, which is not split)
#
# Under Windows it runs from Git Bash, with KOLOQ_VCPKG_ROOT naming a vcpkg whose libraries
# are installed (doc/BUILDING.md, section 1).
#########################################################################################

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
cd "$REPO"

is_windows() {
    case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) return 0 ;; *) return 1 ;; esac
}

deps() {
    if command -v apk >/dev/null 2>&1; then
        apk add --no-cache build-base linux-headers bash git github-cli curl tar xz perl perl-utils \
            pkgconf coreutils findutils grep sed gawk diffutils file binutils rsync python3 \
            pcre2-dev openssl-dev libffi-dev zlib-dev expect
    elif command -v apt-get >/dev/null 2>&1; then
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -q
        apt-get install -y -q --no-install-recommends build-essential ca-certificates git gh curl \
            tar xz-utils perl pkg-config file binutils rsync python3 procps \
            libpcre2-dev libssl-dev libffi-dev zlib1g-dev expect
    elif [ "$(uname -s)" = Darwin ]; then
        # bash 4 or later for the scripts; OpenSSL 3, the series the CI builds with.
        brew install pcre2 openssl@3 libffi pkg-config bash expect
    elif is_windows; then
        :
    else
        echo "n3_ci.sh: no package manager known here" >&2
        exit 1
    fi
}

# The command of a part, for eval.
part_command() {
    local part="$1"
    if is_windows; then
        case "$part" in
            a|b)
                eval "$(bash tests/n3_parts.sh "$part")"
                # shellcheck disable=SC2154
                echo "KQ_GATE_STEPS=none bash tests/run_checks_windows.sh $suite"
                ;;
            g) echo "bash tests/run_checks_windows.sh --gate-only" ;;
            *) echo "n3_ci.sh: no Windows part '$part' (a, b or g)" >&2; return 2 ;;
        esac
    else
        bash tests/n3_parts.sh --command "$part"
    fi
}

part() {
    local part="$1" devenv="$2"
    if [ "$(uname -s)" = Darwin ]; then
        PKG_CONFIG_PATH="$(brew --prefix openssl@3)/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
        export PKG_CONFIG_PATH
    fi
    # The container runs as root on a workspace owned by the runner's user, and the checks
    # copy the tree with its owner and make git repositories in the copies: git refuses a
    # repository whose owner is not the user running it.
    git config --global --add safe.directory "*"
    # The runner's Git for Windows has no shasum, which the tests use (the default SHA-1, and
    # -a 256): one over sha1sum and sha256sum, beside the environment.
    if is_windows && ! command -v shasum >/dev/null 2>&1; then
        local shim
        shim="$(dirname "$devenv")/shim"
        mkdir -p "$shim"
        cat > "$shim/shasum" <<'SH'
#!/usr/bin/env bash
a=1
args=()
while [ $# -gt 0 ]; do
    case "$1" in
        -a) a="$2"; shift 2 ;;
        -a*) a="${1#-a}"; shift ;;
        *) args+=("$1"); shift ;;
    esac
done
exec "sha${a}sum" "${args[@]}"
SH
        chmod +x "$shim/shasum"
        PATH="$PATH:$(cygpath -u "$shim")"
        export PATH
    fi
    bash build/devenv.sh setup --prefix "$devenv" --yes
    # shellcheck disable=SC1091
    set +u; . "$devenv/koloq.source"; set -u
    bash build/build.sh all
    bash tests/n3_parts.sh --check
    local cmd
    cmd="$(part_command "$part")"
    echo "== part $part: $cmd"
    local start=$SECONDS rc=0
    eval "$cmd" || rc=$?
    echo "== part $part: $((SECONDS - start)) s, status $rc"
    return "$rc"
}

case "${1:-}" in
    deps) deps ;;
    part) [ $# -eq 3 ] || { echo "usage: tests/n3_ci.sh part <part> <devenv>" >&2; exit 2; }
          part "$2" "$3" ;;
    *) echo "usage: tests/n3_ci.sh deps | part <part> <devenv>" >&2; exit 2 ;;
esac
