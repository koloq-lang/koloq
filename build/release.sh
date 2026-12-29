#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Koloq
# ----------
#
# A build b<N> published from end to end (doc/RELEASING.md):
#
#   build/release.sh [--dry-run] [--seed] <version>
#
# It never waits for a run: each call reads where the release is, does what can be done
# now, and stops. Run it again, with the same arguments, at the end of what it waits for.
#
#   exit 0   the release is finished
#   exit 3   waiting: the message says for what; run it again after
#   exit 1   failed or refused: the message says why and what to do by hand
#   exit 2   usage
#
# --dry-run   the state read and the step it would do; changes nothing
# --seed      once published, build/seed.txt moves to this build
#
# The state is read from facts only -- VERSION, the commits and the tags here and on origin,
# the runs and the release on GitHub -- never from a file of its own. Nothing is forced,
# reset or deleted.
#########################################################################################
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$REPO"

# Every commit and tag made here, by this script or by version.sh.
export GIT_AUTHOR_NAME="Koloq contributors" GIT_AUTHOR_EMAIL="noreply@koloq.org"
export GIT_COMMITTER_NAME="Koloq contributors" GIT_COMMITTER_EMAIL="noreply@koloq.org"

# Seconds between two looks for a run just asked for, six looks at most.
POLL="${KOLOQ_RELEASE_POLL:-10}"

WAITING=0
# Only `wait_for` leaves with 3: any other command that fails is a failure.
on_exit() {
    local code=$?
    case "$code" in
        0|1|2) ;;
        3) [ "$WAITING" = 1 ] || exit 1 ;;
        *) exit 1 ;;
    esac
}
trap on_exit EXIT

say() { echo "release.sh: $*"; }
die() { echo "release.sh: FAILED: $*" >&2; exit 1; }
wait_for() { echo "release.sh: WAITING: $*"; echo "release.sh: run it again after: $AGAIN"; WAITING=1; exit 3; }
usage() { echo "usage: build/release.sh [--dry-run] [--seed] <version>" >&2; exit 2; }
# step <what>: what is done next; a dry run stops there.
step() {
    if [ "$DRY" = 1 ]; then
        say "next step, not done (dry run): $*"
        exit 0
    fi
    say "$*"
}

DRY=0
SEED=0
V=""
for arg in "$@"; do
    case "$arg" in
        --dry-run) DRY=1 ;;
        --seed) SEED=1 ;;
        -*) usage ;;
        *) [ -z "$V" ] || usage; V="$arg" ;;
    esac
done
[ -n "$V" ] || usage
grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$' <<<"$V" || usage
AGAIN="build/release.sh $V"
[ "$SEED" = 0 ] || AGAIN="build/release.sh --seed $V"

# gh follows origin, whatever other remote the clone has.
origin_url="$(git remote get-url origin)"
case "$origin_url" in
    *github.com[:/]*)
        GH_REPO="$(echo "$origin_url" | sed -e 's|.*github\.com[:/]||' -e 's|\.git$||')"
        export GH_REPO ;;
esac

# build.sh all needs the development environment: asked before anything is cut or pushed,
# only said by a dry run.
build_env() {
    [ -z "${KOLOQ_STD_BIN:-}" ] || [ -z "${KOLOQ_STD_LIB:-}" ] || [ -z "${KOLOQ_STD_DOC:-}" ] || return 0
    local msg="build.sh all needs the development environment (KOLOQ_STD_BIN, KOLOQ_STD_LIB, KOLOQ_STD_DOC: build/devenv.sh, doc/BUILDING.md section 2)"
    [ "$DRY" = 1 ] || die "$msg: activate it, then run again"
    say "warning: $msg"
}

# --- the local repository and origin -------------------------------------------------

version_field() { sed -n "s/^$1 = \\(.*\\)$/\\1/p"; }

# The sha origin gives a ref; empty when it has none. A silent origin is not "none".
remote_sha() {
    local out
    out="$(git ls-remote origin "$1")" || die "origin did not answer (git ls-remote origin $1)"
    echo "$out" | awk -v r="$1" '$2 == r { print $1 }'
}

branch="$(git symbolic-ref -q --short HEAD || echo 'a detached HEAD')"
[ "$branch" = main ] || die "a release runs on main, not on $branch"
[ -z "$(git status --porcelain)" ] \
    || die "the tree is not clean (git status): commit or set aside what is there, then run again"

version="$(version_field version <VERSION)"
build="$(version_field build <VERSION)"
status="$(version_field status <VERSION)"
case "$build" in ''|*[!0-9]*) die "VERSION gives no build number" ;; esac
head_sha="$(git rev-parse HEAD)"
main_sha="$(remote_sha refs/heads/main)"
[ -n "$main_sha" ] || die "origin has no branch main"

# level: HEAD against origin's main.
if [ "$head_sha" = "$main_sha" ]; then
    level=level
elif git cat-file -e "$main_sha^{commit}" 2>/dev/null && git merge-base --is-ancestor "$main_sha" HEAD; then
    level=ahead
else
    level=behind
fi

# Which build this call is about.
reopened=0
case "$status" in
    release)
        N="$build"
        [ "$version" = "$V" ] || die "build $N is cut as $version, not $V: run build/release.sh $version" ;;
    dev)
        if grep -qxF "## $V+b$build" CHANGELOG.md; then
            N="$build"
        else
            N=$((build - 1))
            tagged="$(git show "refs/tags/b$N:VERSION" 2>/dev/null | version_field version || true)"
            [ "$tagged" = "$V" ] \
                || die "nothing to release: CHANGELOG.md has no section '## $V+b$build', and b$N is not a build of $V (if it is, git fetch origin tag b$N)"
            reopened=1
        fi ;;
    *) die "VERSION: status is dev or release, not '$status'" ;;
esac
TAG="b$N"
DIR="target/release-$TAG"
NOTES="$DIR/notes.md"
SEED_SUBJECT="build/seed.txt: the seed of build $TAG"

local_tag="$(git rev-parse -q --verify "refs/tags/$TAG" || true)"
remote_tag="$(remote_sha "refs/tags/$TAG")"

has() { if [ -n "$1" ]; then echo yes; else echo no; fi; }
say "state: VERSION $version build $build $status; main $level with origin; $TAG here: $(has "$local_tag"), on origin: $(has "$remote_tag")"

if [ -n "$remote_tag" ] && [ -n "$local_tag" ] && [ "$remote_tag" != "$local_tag" ]; then
    die "the tag $TAG of origin is not the tag $TAG here: compare them by hand (git ls-remote --tags origin $TAG)"
fi
if [ -n "$remote_tag" ] && [ -z "$local_tag" ]; then
    die "origin has the tag $TAG and this clone does not: git fetch origin tag $TAG, then run again"
fi

# ours <subject prefix>...: every commit ahead of origin is one this script makes.
ours() {
    local subject prefix found
    while IFS= read -r subject; do
        found=0
        for prefix in "$@"; do
            case "$subject" in "$prefix"*) found=1 ;; esac
        done
        [ "$found" = 1 ] || return 1
    done < <(git log --format=%s "$main_sha..HEAD")
}

push_main() {
    git push -q origin main || die "git push origin main was refused: see above; bring main up to date by hand, then run again"
    main_sha="$head_sha"
    level=level
}

# --- GitHub --------------------------------------------------------------------------

# runs <workflow> <args of gh run list>...: "<id> <status> <conclusion> <attempt> <sha>" per
# run, newest first.
runs() {
    local workflow="$1"
    shift
    gh run list --workflow "$workflow" "$@" --limit 30 \
        --json databaseId,status,conclusion,attempt,headSha \
        -q '.[] | "\(.databaseId) \(.status) \(if .conclusion == "" or .conclusion == null then "-" else .conclusion end) \(.attempt) \(.headSha)"'
}

# failed_jobs <run>: "<steps run> <name>" for each job that did not pass.
failed_jobs() {
    gh run view "$1" --json jobs \
        -q '.jobs[] | select(.conclusion != "success" and .conclusion != "skipped") | "\(.steps | length) \(.name)"'
}

# release_state: none, draft or published.
release_state() {
    local out
    if out="$(gh release view "$TAG" --json isDraft -q .isDraft 2>&1)"; then
        case "$out" in
            true) echo draft ;;
            false) echo published ;;
            *) die "gh release view $TAG answered: $out" ;;
        esac
    else
        case "$out" in
            *"release not found"*) echo none ;;
            *) die "gh release view $TAG did not answer: $out" ;;
        esac
    fi
}

# The workflow published of this release: returns when it passed.
published_passed() {
    local list id state conclusion
    list="$(runs published.yml --branch "$TAG" --event release)" || die "gh did not list the runs of published"
    [ -n "$list" ] || wait_for "the release $TAG is published, no run of the workflow published shows yet"
    read -r id state conclusion _ <<<"$list"
    [ "$state" = completed ] || wait_for "the workflow published of $TAG runs (run $id)"
    [ "$conclusion" = success ] \
        || die "the workflow published of $TAG ended: $conclusion (run $id). Fix the cause, then: gh run rerun $id --failed, and run this again"
    say "published passed (run $id)"
}

# --- after reopen: only the pushes and the checks are left ----------------------------

if [ "$reopened" = 1 ]; then
    [ -n "$remote_tag" ] || die "build $N is reopened here but origin lacks the tag $TAG: git push origin $TAG by hand if $TAG is right"
    case "$level" in
        behind) die "main is behind origin/main (or diverged): git pull --ff-only origin main (git pull --rebase if a commit here is not pushed), then run again" ;;
        ahead)
            ours "Back to dev after build $TAG:" "$SEED_SUBJECT" \
                || die "main has commits of its own ahead of origin (git log origin/main..main): push or set them aside by hand"
            step "push main (the commits after the release of $TAG)"
            push_main ;;
    esac
    [ "$(release_state)" = published ] || die "main is back to dev after $TAG, but the release $TAG is not published: publish it by hand (doc/RELEASING.md)"
    published_passed
    if [ "$SEED" = 1 ] && ! grep -qx "tag = $TAG" build/seed.txt; then
        die "$TAG is published and main is back to dev, but build/seed.txt does not name $TAG: move the seed by hand (doc/RELEASING.md)"
    fi
    say "DONE: $V, build $N, is published and main is back to dev"
    exit 0
fi

# --- 1. cut and build -----------------------------------------------------------------

cut_now=0
if [ "$status" = dev ]; then
    [ "$level" = level ] || die "main is $level of origin/main: a release starts level with it (git pull --ff-only, or push first)"
    [ -z "$local_tag" ] || die "the tag $TAG exists here while VERSION says build $N is not cut: look at it (git show $TAG); if it is a left-over, delete it by hand"
    build_env
    # gh answers, and no release has this tag: known before the cut, not after.
    before="$(release_state)"
    [ "$before" = none ] || die "GitHub already has a release $TAG ($before): look at it by hand"
    step "1: build/version.sh release $V $NOTES (cut $TAG, build.sh all, the notes)"
    mkdir -p "$DIR"
    "$REPO/build/version.sh" release "$V" "$REPO/$NOTES" \
        || die "build/version.sh release failed (above). If $TAG was cut, fix the build and run again: it builds again before it pushes. To give up the cut instead, by hand, as said above"
    cut_now=1
    status=release
    level=ahead
    head_sha="$(git rev-parse HEAD)"
    local_tag="$(git rev-parse "refs/tags/$TAG")"
fi

# --- 2. push the commit and the tag -----------------------------------------------------

[ -n "$local_tag" ] \
    || die "VERSION says build $N is cut and there is no tag $TAG (an interrupted cut): tag the cut commit by hand (git tag -a $TAG <commit>), then run again"
tag_commit="$(git rev-parse "$TAG^{commit}")"

if [ -z "$remote_tag" ]; then
    [ "$tag_commit" = "$head_sha" ] \
        || die "$TAG is not on origin and main has moved past it (HEAD is not the commit of $TAG): ambiguous, settle it by hand"
    if [ "$level" != level ]; then
        [ "$level" = ahead ] && [ "$(git rev-parse HEAD^)" = "$main_sha" ] \
            || die "$TAG is not on origin, and origin/main is neither the commit of $TAG nor its parent: main moved since the cut. By hand: either push $TAG alone and rebase main, or delete the local tag and commit and cut again"
        if [ "$cut_now" = 0 ]; then
            build_env
            step "2: build/build.sh all again (the cut of an earlier call is not pushed), then push main and $TAG"
            "$REPO/build/build.sh" all || die "build.sh all failed on $TAG: nothing is pushed"
        fi
        step "2: git push origin main"
        push_main
    fi
    step "2: git push origin $TAG"
    git push -q origin "$TAG" || die "git push origin $TAG was refused (above)"
    remote_tag="$local_tag"
else
    git merge-base --is-ancestor "$tag_commit" HEAD || die "the commit of $TAG is not in main here"
    case "$level" in
        behind) die "main is behind origin/main (or diverged): git pull --ff-only origin main (git pull --rebase if a commit here is not pushed), then run again" ;;
        ahead)
            ours "$SEED_SUBJECT" || die "main has commits of its own ahead of origin (git log origin/main..main): push or set them aside by hand"
            step "6: push the seed's commit"
            push_main ;;
    esac
fi

# --- 3, 4, 5. the release run, the notes, the publication ------------------------------

release="$(release_state)"
if [ "$release" != published ]; then
    list="$(runs release.yml --branch "$TAG" --event workflow_dispatch)" || die "gh did not list the runs of release"
    list="$(echo "$list" | awk -v s="$tag_commit" '$5 == s')"
    if [ -z "$list" ]; then
        [ "$release" = none ] || die "a draft $TAG exists and no run of release on $TAG: look at it by hand"
        n3="$(runs n3-musl-arm64.yml --commit "$tag_commit")" || die "gh did not list the runs of n3-musl-arm64"
        if ! echo "$n3" | awk '$3 == "success" { ok = 1 } END { exit !ok }'; then
            [ -n "$n3" ] \
                || wait_for "no n3 of $tag_commit shows yet (if none appears: gh workflow run n3-musl-arm64.yml --ref $TAG)"
            running="$(echo "$n3" | awk '$2 != "completed" { print $1; exit }')"
            [ -z "$running" ] || wait_for "the n3 of $tag_commit runs (run $running)"
            read -r id _ conclusion _ <<<"$n3"
            jobs="$(failed_jobs "$id" | sed 's/^[0-9]* //' | tr '\n' ';')" || jobs="?"
            die "the n3 of $tag_commit ended: $conclusion (run $id; jobs: $jobs). If the failure is not the commit's (or a later push to main cancelled it): gh run rerun $id --failed, then run this again. If it is, $TAG cannot be published as it is"
        fi
        step "3: gh workflow run release --ref $TAG -f targets=all"
        gh workflow run release.yml --ref "$TAG" -f targets=all || die "gh did not start release on $TAG"
        for _ in 1 2 3 4 5 6; do
            sleep "$POLL"
            list="$(runs release.yml --branch "$TAG" --event workflow_dispatch)" || list=""
            [ -z "$list" ] || wait_for "the release run of $TAG has started (run ${list%% *})"
        done
        die "release was asked for on $TAG and no run shows: check gh run list --workflow release.yml BEFORE running this again, which would ask for another"
    fi
    read -r id state conclusion attempt _ <<<"$list"
    [ "$state" = completed ] || wait_for "the release run of $TAG runs (run $id, attempt $attempt)"

    if [ "$conclusion" != success ]; then
        jobs="$(failed_jobs "$id")" || die "gh did not give the jobs of run $id"
        [ -n "$jobs" ] || die "the release run $id ended: $conclusion, without a failed job: look at it (gh run view $id)"
        # macOS had no runner: a macOS job that ran no step. Anything else is a failure.
        other="$(echo "$jobs" | awk '!($1 == 0 && tolower($0) ~ /macos/)' | sed 's/^[0-9]* //' | tr '\n' ';')"
        [ -z "$other" ] || die "the release run $id of $TAG failed: $other see gh run view $id --log-failed"
        [ "$attempt" = 1 ] || die "the release run $id of $TAG: macOS had no runner again (attempt $attempt). Later, by hand: gh run rerun $id --failed"
        step "4: macOS had no runner: gh run rerun $id --failed"
        gh run rerun "$id" --failed || die "gh did not rerun $id"
        for _ in 1 2 3 4 5 6; do
            sleep "$POLL"
            list="$(runs release.yml --branch "$TAG" --event workflow_dispatch)" || continue
            read -r _ state _ attempt _ <<<"$list"
            [ "$state" = completed ] && [ "$attempt" = 1 ] || break
        done
        wait_for "the release run of $TAG runs again (run $id)"
    fi

    [ "$release" = draft ] || die "the release run $id passed and there is no release $TAG: look at its job publish"
    step "5: gh release edit $TAG --notes-file $NOTES, then --draft=false"
    if [ ! -s "$NOTES" ]; then
        mkdir -p "$DIR"
        "$REPO/build/version.sh" notes "$V" "$N" "$REPO/$NOTES" || die "the notes of $TAG could not be written"
    fi
    gh release edit "$TAG" --notes-file "$NOTES" || die "gh did not give $TAG its notes"
    gh release edit "$TAG" --draft=false || die "gh did not publish $TAG"
    wait_for "$TAG is published: the workflow published follows"
fi

published_passed

# --- 6. the seed ------------------------------------------------------------------------

if [ "$SEED" = 1 ] && ! grep -qx "tag = $TAG" build/seed.txt; then
    step "6: build/seed.txt moves to $TAG"
    mkdir -p "$DIR"
    gh release download "$TAG" -p SHA256SUMS -D "$DIR" --clobber || die "gh did not download SHA256SUMS of $TAG"
    cp build/seed.txt "$DIR/seed.txt.before"
    sed "s/^tag = .*/tag = $TAG/" "$DIR/seed.txt.before" >"$DIR/seed.txt"
    for tool in kqc kqa kql; do
        asset="$tool-$V-debug.kqp"
        sum="$(sed 's/ \*/  /' "$DIR/SHA256SUMS" | awk -v f="$asset" '$2 == f { print $1 }')"
        [ -n "$sum" ] || die "SHA256SUMS of $TAG names no $asset: build/seed.txt is unchanged"
        sed -e "s|^asset\.$tool = .*|asset.$tool = $asset|" -e "s|^sha256\.$tool = .*|sha256.$tool = $sum|" \
            "$DIR/seed.txt" >"$DIR/seed.txt.tmp"
        mv "$DIR/seed.txt.tmp" "$DIR/seed.txt"
    done
    cat "$DIR/seed.txt" >build/seed.txt
    # An empty cache: the packages are downloaded again and checked.
    cache="$(mktemp -d "$REPO/$DIR/seed-cache.XXXXXX")"
    if ! KOLOQ_SEED_CACHE="$cache" KOLOQ_SEED_FILE="" "$REPO/build/seed.sh" fetch >/dev/null; then
        cat "$DIR/seed.txt.before" >build/seed.txt
        die "build/seed.sh fetch refused the new seed: build/seed.txt is as it was"
    fi
    rm -rf "${cache:?}"
    git commit -q -m "$SEED_SUBJECT" -- build/seed.txt || die "the commit of build/seed.txt failed"
    head_sha="$(git rev-parse HEAD)"
    step "6: git push origin main"
    push_main
fi

# --- 7. back to dev -----------------------------------------------------------------------

step "7: build/version.sh reopen, then git push origin main"
"$REPO/build/version.sh" reopen || die "build/version.sh reopen failed"
head_sha="$(git rev-parse HEAD)"
push_main
say "DONE: $V, build $N, is published and main is back to dev"
