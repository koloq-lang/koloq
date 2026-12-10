#!/usr/bin/env bash
#########################################################################################
# A baseline toolchain for the signing bench's M4 (signature.sh --baseline-root): the
# toolchain of a published build, or of another revision, built into its own environment.
#
#   vm/bench/signature/install_baseline.sh <tag or revision> <prefix>
#   e.g.  install_baseline.sh b31 ~/Dev/devenv/koloq_b31
#
# M4 compiles the Koloq tree (toolchain/kqtc, std/encoding): the baseline must be a revision
# of that tree, one that compiles it with its own standard library.
#
# It checks the revision out in a worktree beside the prefix (<prefix>.src), then builds and
# installs it there with build/devenv.sh setup --build, in a shell where no other
# Koloq environment is active. The prefix is then what --baseline-root takes, and the
# worktree's revision is the work M4 compiles unless --workload-rev names another.
#########################################################################################
set -euo pipefail
TAG="${1:?usage: install_baseline.sh <tag or revision> <prefix>}"
PREFIX="${2:?usage: install_baseline.sh <tag or revision> <prefix>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
SRC="$PREFIX.src"

git -C "$REPO" rev-parse --verify "$TAG^{commit}" >/dev/null || { echo "no tag or revision $TAG" >&2; exit 2; }
git -C "$REPO" cat-file -e "$TAG:toolchain/kqtc" 2>/dev/null ||
    { echo "$TAG is not a revision of the Koloq tree (no toolchain/kqtc): M4 cannot compile it" >&2; exit 2; }
if [ -d "$SRC" ]; then
    echo "using the worktree $SRC (at $(git -C "$SRC" describe --tags --always))"
else
    git -C "$REPO" worktree add --detach "$SRC" "$TAG"
fi
mkdir -p "$PREFIX"
# No other environment: its KOLOQ_* variables would point the build at another toolchain.
env -u KOLOQ_STD_BIN -u KOLOQ_STD_LIB -u KOLOQ_STD_DOC -u KOLOQ_DEVENV -u KOLOQ_REPO \
    bash -c "cd '$SRC' && build/devenv.sh setup --prefix '$PREFIX' --build --yes"
# A revision from before the tools were renamed installs nvm in place of kqvm.
# fallback for revisions before the tool rename; remove after 1.0
if [ -x "$PREFIX/bin/kqvm" ]; then "$PREFIX/bin/kqvm" --version; else "$PREFIX/bin/nvm" --version; fi
echo "baseline ready: --baseline-root $PREFIX"
