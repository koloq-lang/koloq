# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# Koloq Lang
# ----------
#
# Build the standard libraries of Koloq Lang.
#
# Requires:
# - KOLOQ_SRC_DIR should refer to the source directories of the standard libraries
# - KOLOQ_STD_LIB should refer to the directory where standard libraries are stored
#
# The modules are not listed: every directory of KOLOQ_SRC_DIR holding .kq files is
# one, built after the modules it imports or requires (build/stdlib_modules.sh
# gives the order). What is not a plain `kqc <module>` has its own place:
#   - base and actorlib, assembled from .kqa files, first: every module needs them;
#   - IMPLICIT_LIBS, the modules compiled with the implicit libraries (below);
#   - the modules' resources, copied at the end (resources/<module>/: tzdata.dat, cldr.ncdat).
#
# Every library built here carries the package identity of the standard library: the
# name `std` and the toolchain's version without its build metadata (1.0.0-alpha.1).
# It is what tells a standard library from one put in KOLOQ_STD_LIB by hand, a global
# library for koloq (doc/tools/spec/koloq/02-manifest.md 2.8).
#
# The documentation (API reference with the native koloq-doc, guides and portals) is
# built by build/build_doc.sh, after the tools, for the same modules.
#
# Built with the native kqc by default, the published seed's with KOLOQ_NXC=seed
# (build/kqc_choice.sh).
#########################################################################################

# ---------------------------------------------------------------------------------------
# Validate environment
# ---------------------------------------------------------------------------------------

# This script's directory, absolute: the script changes directory before it runs
# stdlib_modules.sh beside it.
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# Check if KOLOQ_SRC_DIR is set
if [ -z "$KOLOQ_SRC_DIR" ]; then
    # Define the env variable by setting it relative to directory where this file is
    # this_file/../std (build -> the repository -> std)
    KOLOQ_SRC_DIR="$HERE/../std"
    export KOLOQ_SRC_DIR
    echo "KOLOQ_SRC_DIR is set to $KOLOQ_SRC_DIR"
fi

# Check if KOLOQ_SRC_DIR exists
if [ ! -d "$KOLOQ_SRC_DIR" ]; then
    echo "Error: KOLOQ_SRC_DIR does not exist"
    exit 1
fi

# Check if KOLOQ_STD_LIB is set
if [ -z "$KOLOQ_STD_LIB" ]; then
    echo "Error: KOLOQ_STD_LIB is not set"
    exit 1
fi

# Check if KOLOQ_STD_LIB exists
if [ ! -d "$KOLOQ_STD_LIB" ]; then
    echo "Error: KOLOQ_STD_LIB does not exist"
    exit 1
fi

# ---------------------------------------------------------------------------------------
# Build the standard libraries
# ---------------------------------------------------------------------------------------

KQC_FLAGS="--no_implicit_libs --clean-objects --silent"
KQC_FLAGS_WITH_LIBS="--clean-objects --silent"
#KQC_FLAGS="--no_implicit_libs --clean-objects"
#KQC_FLAGS="--no_implicit_libs"
KQA_FLAGS="--silent"
#KQA_FLAGS=""

# The standard library's identity (2.8 rule 2): `version.sh semver` without its +build.
if ! STD_VERSION="$("$HERE/version.sh" semver)"; then
    echo "Error: version.sh semver failed"
    exit 1
fi
STD_VERSION="${STD_VERSION%%+*}"
STD_IDENTITY="--package-name std --package-version $STD_VERSION"

# The compiler, and the assembler and linker of base and actor that go with it.
# shellcheck source=kqc_choice.sh
source "$HERE/kqc_choice.sh"
nxc_choose || exit 1

echo "Building standard libraries..."

# A library left by an older build (a stale base.kqs or actor.kqs, a module since
# removed) would be found by the driver before the right one, or stubbed in silence.
rm -f "$KOLOQ_STD_LIB"/*.kqs

# base.kqs and actor.kqs (std/base, std/actorlib): the runtime's assembly, the
# libraries every program links (`#require(library="base.kqs")` names them too).
for pair in base:base actorlib:actor; do
    src="${pair%%:*}"
    lib="${pair##*:}"
    echo "-> $lib library"
    rm -rf "$KOLOQ_STD_LIB/$src"
    mkdir -p "$KOLOQ_STD_LIB/$src"
    srcdir="$KOLOQ_SRC_DIR/$src"
    if ! "${KQA_CMD[@]}" "$srcdir"/*.kqa -d "$KOLOQ_STD_LIB/$src" $KQA_FLAGS; then
        "${KQA_CMD[@]}" "$srcdir"/*.kqa -d "$KOLOQ_STD_LIB/$src" >&2 || true   # --silent hides the errors
        echo "Error: Failed to build $lib library"
        exit 1
    fi
    # shellcheck disable=SC2086
    if ! "${KQL_CMD[@]}" "$KOLOQ_STD_LIB/$src"/*.kqo --library -o "$KOLOQ_STD_LIB/$lib.kqs" $KQA_FLAGS $STD_IDENTITY; then
        echo "Error: Failed to link $lib library"
        exit 1
    fi
    rm -rf "$KOLOQ_STD_LIB/$src"
done

# The modules that use root/stdext without importing them (`.len()`, `.lower()`,
# exceptions of root), compiled with the implicit libraries: without them they do
# not compile (checked 2026-10-15). Every other module imports what it uses.
IMPLICIT_LIBS="os convert cli path fs"

# The list is checked before the loop: a failure inside $(...) would leave it empty,
# and the build would end with no module built and no error.

if ! MODULES="$("$HERE/stdlib_modules.sh" "$KOLOQ_SRC_DIR")" || [ -z "$MODULES" ]; then
    echo "Error: stdlib_modules.sh found no module in $KOLOQ_SRC_DIR"
    exit 1
fi
cd "$KOLOQ_SRC_DIR"

# Side by side: each module as soon as the modules it needs are built, KOLOQ_STDLIB_JOBS at a time
# (the processors by default; 1 builds them one after the other, in the order above). Each
# kqc is a process of its own that reads the built .kqs and writes its own (its objects in
# .koloq-cache/native/<module>): the libraries are the same bytes in any order. A module's
# output is printed when it ends.
if ! EDGES="$("$HERE/stdlib_modules.sh" --edges "$KOLOQ_SRC_DIR")"; then
    echo "Error: stdlib_modules.sh --edges failed"
    exit 1
fi
JOBS="${KOLOQ_STDLIB_JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}"
LOGS="$(mktemp -d "${TMPDIR:-/tmp}/nxstdlib.XXXXXX")"
trap 'rm -rf "$LOGS"' EXIT

# The audit "without authority": a library one of whose modules a policy of the library
# permits (effect "allow") keeps no module `var`, in any of its modules -- the rule
# `module-var` of a policy that holds only it, checked as the library is built. A policy
# changes no binary: the library is the same bytes. The seed's kqc, older than policies,
# builds the library without them: the build with the new kqc checks it.
POLICIES=0
# Not when only the modules a seed needs are built (KOLOQ_STDLIB_FOR): a policy names the
# others too, and they are checked by the whole build that follows.
if [ -z "${KOLOQ_STDLIB_FOR:-}" ] && "${KQC_CMD[@]}" --help 2>/dev/null | grep -q -- '--check-policy'; then
    POLICIES=1
fi
# The libraries are shipped: their generics go without their comments, as a release build's,
# their debug information kept. A seed's kqc older than the option strips them always.
if "${KQC_CMD[@]}" --help 2>/dev/null | grep -q -- '--strip-generic-comments'; then
    KQC_FLAGS="$KQC_FLAGS --strip-generic-comments"
    KQC_FLAGS_WITH_LIBS="$KQC_FLAGS_WITH_LIBS --strip-generic-comments"
fi
AUDIT_POLICY="$LOGS/audit.policy.toml"
printf 'format = 1\nname = "audit"\n\n[[code.construction]]\nname = "module-var"\nmessage = "a library a policy permits keeps no state between two calls"\n' >"$AUDIT_POLICY"
AUDITED=" "
[ "$POLICIES" = 1 ] && AUDITED=" $(cat "$KOLOQ_SRC_DIR"/policy/*.policy.toml 2>/dev/null \
    | awk '/^target/ { t = $3 } /^effect/ && $3 == "\"allow\"" { gsub(/"/, "", t); split(t, a, "."); print a[1] }' | sort -u | tr '\n' ' ')"

build_module() {  # <module>: its library, its output in $LOGS/<module>.log, its status in .status
    local module="$1" flags="$KQC_FLAGS" status=0
    case " $IMPLICIT_LIBS " in
        *" $module "*) flags="$KQC_FLAGS_WITH_LIBS" ;;
    esac
    case "$AUDITED" in
        *" $module "*) flags="$flags --policy $AUDIT_POLICY" ;;
    esac
    # shellcheck disable=SC2086
    "${KQC_CMD[@]}" "$module" -f -d "$KOLOQ_STD_LIB" -l "$KOLOQ_STD_LIB/" -kqs "$module.kqs" --embed-docs \
        --doc-package "$module" --doc-version 1.0 $STD_IDENTITY $flags >"$LOGS/$module.log" 2>&1 || status=$?
    if [ "$status" != 0 ]; then
        # --silent hides the errors: the same build again shows them.
        # shellcheck disable=SC2086
        "${KQC_CMD[@]}" "$module" -f -d "$KOLOQ_STD_LIB" -l "$KOLOQ_STD_LIB/" -kqs "$module.kqs" --embed-docs \
            --doc-package "$module" --doc-version 1.0 $STD_IDENTITY ${flags/--silent/} >>"$LOGS/$module.log" 2>&1 || true
    fi
    echo "$status" >"$LOGS/$module.status"
}

# Whether every module `module` needs is built.
ready() {
    local dep
    for dep in $(echo "$EDGES" | awk -v m="$1" '$2 == m && $1 != m { print $1 }'); do
        case "$built" in *" $dep "*) ;; *) return 1 ;; esac
    done
    return 0
}

pending="$MODULES"
running=""
built=" "
failed=""
while [ -n "$pending$running" ]; do
    still=""
    for module in $running; do
        if [ -f "$LOGS/$module.status" ]; then
            cat "$LOGS/$module.log"
            if [ "$(cat "$LOGS/$module.status")" = 0 ]; then
                built="$built$module "
            else
                failed="$failed $module"
            fi
        else
            still="$still $module"
        fi
    done
    running="$still"
    if [ -n "$failed" ]; then
        pending=""                         # no new module; the running ones end
    fi
    count=$(echo $running | wc -w)
    waiting=""
    for module in $pending; do
        if [ "$count" -lt "$JOBS" ] && ready "$module"; then
            echo "-> $module library"
            build_module "$module" &
            running="$running $module"
            count=$((count + 1))
        else
            waiting="$waiting $module"
        fi
    done
    pending="$waiting"
    if [ -n "$pending" ] && [ -z "$running" ]; then
        echo "Error: no module of$pending can be built: what they need is not built"
        exit 1
    fi
    [ -n "$pending$running" ] && sleep 0.05
done
if [ -n "$failed" ]; then
    for module in $failed; do
        echo "Error: Failed to build $module library"
    done
    exit 1
fi

# ---------------------------------------------------------------------------------------
# Resources
# ---------------------------------------------------------------------------------------

# Each module's resources/ directory -- its non-code files, as a package's resources
# (doc/tools/spec/koloq, 2.10) -- installed in KOLOQ_STD_LIB/resources/<module>/,
# where the `resources` module finds them ($KOLOQ_STD_LIB/resources, its last root):
# datetime's tzdata.dat, the IANA time zones both VMs read where the system has none
# (Windows; see vm/tools/gen_tzdata.py), and locale's cldr.ncdat, which
# build/build_tools.sh then recompiles from locale/cldr/*.json with the
# koloq-cldr it builds. The directory is rebuilt: a resource removed from the sources
# leaves the installation too.
echo "-> resources"
rm -rf "$KOLOQ_STD_LIB/resources"
for dir in "$KOLOQ_SRC_DIR"/*/resources; do
    [ -d "$dir" ] || continue
    module="$(basename "$(dirname "$dir")")"
    mkdir -p "$KOLOQ_STD_LIB/resources/$module"
    cp -R "$dir"/. "$KOLOQ_STD_LIB/resources/$module/"
    echo "    -> $module: $(find "$dir" -type f ! -name '.*' | wc -l | tr -d ' ') file(s) in $KOLOQ_STD_LIB/resources/$module"
done

echo ""
# ---------------------------------------------------------------------------------------
# Policies
# ---------------------------------------------------------------------------------------
# The compilation policies of the library (policy/<name>.policy.toml: `kqc --policy-profile
# <name>`), installed in KOLOQ_STD_LIB/policy/. Each target of each must name a module or a
# declaration of the libraries just built: a misspelt one would refuse nothing.
echo "-> policies"
rm -rf "$KOLOQ_STD_LIB/policy"
mkdir -p "$KOLOQ_STD_LIB/policy"
for policy in "$KOLOQ_SRC_DIR"/policy/*.policy.toml; do
    [ -f "$policy" ] || continue
    if [ "$POLICIES" = 1 ] && ! "${KQC_CMD[@]}" --check-policy --policy "$policy" -std "$KOLOQ_STD_LIB" -l "$KOLOQ_STD_LIB/"; then
        echo "Error: the policy $policy names what the library does not offer"
        exit 1
    fi
    cp "$policy" "$KOLOQ_STD_LIB/policy/"
    echo "    -> $(basename "$policy")"
done
# The configuration schemas beside them (policy/<name>.schema.toml, koloq spec 2.19): koloq
# reads them at each build; the unit test extschema_test reads each one shipped.
for schema in "$KOLOQ_SRC_DIR"/policy/*.schema.toml; do
    [ -f "$schema" ] || continue
    cp "$schema" "$KOLOQ_STD_LIB/policy/"
    echo "    -> $(basename "$schema")"
done

echo "Standard libraries built in $KOLOQ_STD_LIB (documentation: build/build_doc.sh)"
