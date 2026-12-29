#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# build/release.sh, from the cut to the reopened main, without the network
# -------------------------------------------------------------------------
#
#   tests/release/check_release.sh
#
# A copy of the files the release touches, in a repository of its own whose origin is a
# bare one beside it; build.sh is a stand-in and gh a fake that keeps the runs and the
# release in files. The script is stopped and run again at each state, as a maintainer
# does: what it does, what it refuses, what it leaves alone. Status 1 at the first case
# that differs.
#########################################################################################
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/kqrelease.XXXXXX")"
trap 'rm -rf "${WORK:?}"' EXIT

export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_SYSTEM=/dev/null
export KOLOQ_RELEASE_POLL=0 FAKE="$WORK/fake"
export PATH="$WORK/bin:$PATH"
unset GH_REPO KOLOQ_SEED_FILE

# build.sh is a stand-in: the development environment only has to be named.
export KOLOQ_STD_BIN="$WORK/std" KOLOQ_STD_LIB="$WORK/std" KOLOQ_STD_DOC="$WORK/std"

V=9.0.0-rc.1
C="$WORK/clone"

mkdir -p "$WORK/bin" "$FAKE/assets" "$C/build" "$C/vm/include/kqvm"

# --- the fake gh -------------------------------------------------------------------------
cat >"$WORK/bin/gh" <<'GH'
#!/usr/bin/env bash
set -eu
tag_sha() { git rev-parse "$1^{commit}"; }
case "$1 $2" in
    "run list")
        case "$4" in
            release.yml) cat "$FAKE/release_runs" 2>/dev/null || true ;;
            n3-musl-arm64.yml) cat "$FAKE/n3_runs" 2>/dev/null || true ;;
            published.yml) cat "$FAKE/published_runs" 2>/dev/null || true ;;
        esac ;;
    "run view") cat "$FAKE/jobs" ;;
    "run rerun")
        echo "rerun $3" >>"$FAKE/log"
        echo "$3 in_progress - 2 $(cut -d' ' -f5 "$FAKE/release_runs")" >"$FAKE/release_runs" ;;
    "workflow run")
        echo "dispatch $5" >>"$FAKE/log"
        echo "200 queued - 1 $(tag_sha "$5")" >"$FAKE/release_runs" ;;
    "release view")
        [ ! -f "$FAKE/api_down" ] || { echo "HTTP 502: Bad Gateway" >&2; exit 1; }
        case "$(cat "$FAKE/release" 2>/dev/null)" in
            draft) echo true ;;
            published) echo false ;;
            *) echo "release not found" >&2; exit 1 ;;
        esac ;;
    "release edit")
        case "$4" in
            --notes-file) echo "notes" >>"$FAKE/log"; cp "$5" "$FAKE/notes" ;;
            --draft=false) echo "publish" >>"$FAKE/log"; echo published >"$FAKE/release" ;;
        esac ;;
    "release download")
        pattern="" dir="" out=""
        shift 3
        while [ $# -gt 0 ]; do
            case "$1" in
                -p) pattern="$2"; shift 2 ;;
                -D) dir="$2"; shift 2 ;;
                -O) out="$2"; shift 2 ;;
                -R) shift 2 ;;
                *) shift ;;
            esac
        done
        cp "$FAKE/assets/$pattern" "${out:-$dir/$pattern}" ;;
    *) echo "fake gh: unknown: $*" >&2; exit 9 ;;
esac
GH
chmod +x "$WORK/bin/gh"

# --- the repository ------------------------------------------------------------------------
cp "$REPO/build/release.sh" "$REPO/build/version.sh" "$REPO/build/seed.sh" "$C/build/"
cp "$REPO/vm/include/kqvm/version.h" "$C/vm/include/kqvm/"
(cd "$REPO" && find toolchain/kqtc/koloq.toml toolchain/kqtc/driver/command.kq toolchain/tools \
    \( -name koloq.toml -o -name args.kq -o -name main.kq -o -name command.kq \) -not -path '*/target/*') |
    while IFS= read -r f; do
        mkdir -p "$C/$(dirname "$f")"
        cp "$REPO/$f" "$C/$f"
    done
printf 'version = 9.0.0-alpha.1\nbuild = 5\nstatus = dev\nformat = 1\n' >"$C/VERSION"
printf '# Changelog\n\n## %s+b5\n\nWhat build 5 brings.\n\n## older\n\nOld.\n' "$V" >"$C/CHANGELOG.md"
printf 'repo = x/y\ntag = b4\nformat = kqp\n' >"$C/build/seed.txt"
for tool in kqc kqa kql; do
    printf 'asset.%s = old\nsha256.%s = 0\n' "$tool" "$tool" >>"$C/build/seed.txt"
    mkdir -p "$WORK/pack/bin"
    echo "$tool" >"$WORK/pack/bin/$tool.kqx"
    tar -C "$WORK/pack" -czf "$FAKE/assets/$tool-$V-debug.kqp" "bin/$tool.kqx"
done
(cd "$FAKE/assets" && for f in *.kqp; do
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$f"; else shasum -a 256 "$f"; fi
done >SHA256SUMS)
# build.sh stands in: it fails while $FAKE/build_fails is there.
# shellcheck disable=SC2016
printf '#!/usr/bin/env bash\necho build >>"$FAKE/log"\n[ ! -f "$FAKE/build_fails" ]\n' >"$C/build/build.sh"
chmod +x "$C"/build/*.sh
echo 'target/' >"$C/.gitignore"
(
    cd "$C"
    bash build/version.sh sync
    git init -q .
    git symbolic-ref HEAD refs/heads/main
    git config user.name "Koloq contributors"
    git config user.email noreply@koloq.org
    git add -A
    git commit -q -m start
    git init -q --bare "$WORK/origin.git"
    git remote add origin "$WORK/origin.git"
    git push -q origin main
) >"$WORK/setup.log" 2>&1 || { cat "$WORK/setup.log"; echo "release: FAILED: the test repository"; exit 1; }
cd "$C" || exit 1

# --- the cases ---------------------------------------------------------------------------
CASES=0
fail() {
    echo "release: FAILED: $1"
    sed "s/^/    /" "$WORK/out"
    exit 1
}
# run <what> <exit status> <text in the output> <args of release.sh>...
run() {
    local what="$1" want="$2" text="$3" got=0
    shift 3
    bash build/release.sh "$@" >"$WORK/out" 2>&1 || got=$?
    [ "$got" = "$want" ] || fail "$what: exit $got, not $want"
    grep -qF -- "$text" "$WORK/out" || fail "$what: the output lacks: $text"
    CASES=$((CASES + 1))
}
check() {
    local what="$1"
    shift
    "$@" >/dev/null 2>&1 || fail "$what"
}
times() { [ "$(grep -c "^$1" "$FAKE/log" 2>/dev/null)" = "$2" ]; }
remote() { git ls-remote "$WORK/origin.git" "$1" | cut -f1; }
# refuse <ref pattern>: origin refuses the pushes of these refs, until `accept`.
refuse() {
    # shellcheck disable=SC2016
    printf '#!/bin/sh\ncase "$1" in %s) exit 1 ;; esac\n' "$1" >"$WORK/origin.git/hooks/update"
    chmod +x "$WORK/origin.git/hooks/update"
}
accept() { rm -f "$WORK/origin.git/hooks/update"; }

start="$(git rev-parse HEAD)"

run "no version" 2 "usage:"
run "dry run at the start" 0 "next step, not done (dry run): 1: build/version.sh release $V" --dry-run "$V"
check "a dry run changed something" test "$(git rev-parse HEAD)$(git tag)$(git status --porcelain)" = "$start"
check "a dry run built" test ! -e "$FAKE/log"

echo stray >stray
run "a tree not clean" 1 "not clean" "$V"
rm stray
git checkout -q -b other
run "another branch" 1 "runs on main" "$V"
git checkout -q main
git branch -q -D other
run "a version without a section" 1 "nothing to release" 9.0.0

KOLOQ_STD_LIB="" run "no development environment" 1 "needs the development environment" "$V"
touch "$FAKE/api_down"
run "gh does not answer before the cut" 1 "did not answer" "$V"
rm "$FAKE/api_down"
check "a cut without them" test "$(git rev-parse HEAD)$(git tag)" = "$start"

# 1, 2: a build that fails after the cut pushes nothing; the next call builds again.
touch "$FAKE/build_fails"
run "a failed build" 1 "version.sh release failed" "$V"
check "a failed build was pushed" test "$(remote refs/heads/main)$(remote refs/tags/b5)" = "$start"
run "a build that fails again" 1 "nothing is pushed" "$V"
check "a failed build was pushed" test "$(remote refs/heads/main)$(remote refs/tags/b5)" = "$start"
rm "$FAKE/build_fails"
refuse 'refs/tags/*'
run "the tag refused" 1 "git push origin b5 was refused" "$V"
check "main not pushed" test "$(remote refs/heads/main)" = "$(git rev-parse HEAD)"
accept
run "the tag pushed, no n3 yet" 3 "no n3 of" "$V"
check "the tag not pushed" test -n "$(remote refs/tags/b5)"
check "three builds, one per call before the push" times build 3
check "the author of the cut" test "$(git log -1 --format='%an <%ae> %cn <%ce>')" = "Koloq contributors <noreply@koloq.org> Koloq contributors <noreply@koloq.org>"
cut_sha="$(git rev-parse HEAD)"

# 3: the release run waits for a green n3, and is asked for once.
echo "100 in_progress - 1 $cut_sha" >"$FAKE/n3_runs"
run "the n3 runs" 3 "the n3 of $cut_sha runs" "$V"
echo "100 completed failure 1 $cut_sha" >"$FAKE/n3_runs"
echo "3 n3 / b" >"$FAKE/jobs"
run "a red n3" 1 "n3 / b" "$V"
check "a release run on a red n3" times dispatch 0
echo "100 completed success 1 $cut_sha" >"$FAKE/n3_runs"
run "a dry run before the release run" 0 "3: gh workflow run release --ref b5" --dry-run "$V"
check "a dry run asked for a run" times dispatch 0
run "the release run asked for" 3 "has started" "$V"
run "the release run runs" 3 "release run of b5 runs" "$V"
check "one dispatch" times dispatch 1

# 4: rerun only for macOS without a runner, once.
echo "200 completed failure 1 $cut_sha" >"$FAKE/release_runs"
printf '9 linux (ubuntu-24.04)\n0 macos\n' >"$FAKE/jobs"
run "another job failed" 1 "linux (ubuntu-24.04)" "$V"
echo "5 macos" >"$FAKE/jobs"
run "macOS failed after it ran" 1 "failed: macos" "$V"
check "a rerun of a real failure" times rerun 0
printf '0 macos\n0 kqvm / build (macos-latest, clang)\n' >"$FAKE/jobs"
run "macOS had no runner" 3 "runs again" "$V"
echo "200 completed failure 2 $cut_sha" >"$FAKE/release_runs"
run "no runner twice" 1 "no runner again" "$V"
check "one rerun" times rerun 1

# 5: the notes, the publication, the workflow published.
echo "200 completed success 2 $cut_sha" >"$FAKE/release_runs"
echo draft >"$FAKE/release"
touch "$FAKE/api_down"
run "gh does not answer" 1 "did not answer" "$V"
rm "$FAKE/api_down"
run "published" 3 "b5 is published" "$V"
check "the notes" grep -qF "**$V, build 5.** What build 5 brings." "$FAKE/notes"
check "published once" times publish 1
run "published has no run yet" 3 "no run of the workflow published" "$V"
echo "300 completed failure 1 $cut_sha" >"$FAKE/published_runs"
run "published failed" 1 "gh run rerun 300 --failed" "$V"
echo "300 completed success 1 $cut_sha" >"$FAKE/published_runs"

# 6, 7: a seed that does not check is put back; the pushes left over are made again.
cp "$FAKE/assets/SHA256SUMS" "$WORK/sums"
sed 's/^[0-9a-f]*/0000/' "$WORK/sums" >"$FAKE/assets/SHA256SUMS"
run "a seed that does not check" 1 "is as it was" --seed "$V"
check "the seed not put back" test -z "$(git status --porcelain)"
cp "$WORK/sums" "$FAKE/assets/SHA256SUMS"
refuse 'refs/heads/main'
run "the seed's push refused" 1 "was refused" --seed "$V"
accept
refuse 'refs/heads/main'
run "the seed's push refused again" 1 "was refused" --seed "$V"
accept
run "done" 0 "DONE: $V, build 5" --seed "$V"
check "the seed" grep -qx "tag = b5" build/seed.txt
check "the seed's asset" grep -qx "asset.kqc = kqc-$V-debug.kqp" build/seed.txt
check "main reopened" grep -qx "build = 6" VERSION
check "main not pushed" test "$(remote refs/heads/main)" = "$(git rev-parse HEAD)"
end="$(git rev-parse HEAD)"
run "run again once done" 0 "DONE" --seed "$V"
check "a second run committed" test "$(git rev-parse HEAD)" = "$end"
check "no co-author" test -z "$(git log --format=%B | grep -i co-authored)"

# The reopen's commit left unpushed.
git reset -q --hard HEAD^
git push -q -f origin main
refuse 'refs/heads/main'
run "the reopen's push refused" 1 "was refused" "$V"
accept
run "the reopen pushed by the next call" 0 "DONE" "$V"
check "main not pushed" test "$(remote refs/heads/main)" = "$(git rev-parse HEAD)"

# A tag not on origin while main moved: ambiguous.
git reset -q --hard "$cut_sha"
git push -q -f origin main
git push -q origin :refs/tags/b5
git commit -q --allow-empty -m "someone else's"
git push -q origin main
run "a tag not pushed and main moved" 1 "ambiguous" "$V"
git reset -q --hard HEAD^
run "main moved since the cut" 1 "neither the commit of b5 nor its parent" "$V"

echo "release: PASSED ($CASES calls of build/release.sh)"
