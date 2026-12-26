#!/usr/bin/env bash
#########################################################################################
# Native toolchain (kqtc.*) test runner.
#
# Builds kqtc.kqs, then compiles and runs every `*_test.kq` program under
# toolchain/tests/ (each uses the `test` module and exits non-zero on failure, via
# `runner.run_and_report()`), then the checks of each part of the toolchain against its
# frozen references and its own tests. The exit code is the aggregate. The
# native tools and the unit tests run on the C VM of this tree.
#
# The stages do not depend on one another: they run in lanes side by side, each lane
# its stages in turn, and their output is printed afterwards in the order below.
# KOLOQ_TEST_LANES=1 runs them one after the other, printing as they go; a machine of 8
# processors or fewer folds the six lanes into four or three (fold_lanes).
#
# Usage: run_tests.sh [--changed] [--list] [<stage>...]
#   (no stage)   every stage but selfhost, run only when named, with KQ_SELFHOST=1, or
#                (--changed) when koloq or the build changed
#   <stage>...   only these stages, by their key (--list prints the keys)
#   --changed    only the stages the files changed since the last commit can affect
#                (the quick mode: a change to the frontend runs the frontend's stages,
#                not the linker's); a change the mapping does not know runs them all.
#                At N2 (KQ_LEVEL=n2) with KQ_N2_FULL_LIST (the changes not pushed yet):
#                N1's stages for the changes since the last green check
#                (KQ_CHANGED_LIST), and N2's own (selfhost, skills, pkgcli's other mode)
#                for the rest.
#   KQ_DONE_LIST (no stage, no --changed): N3 after a green N2 on the same tree -- every
#                stage but those that N2 ran for these changes (the guide always).
#
# Requires KOLOQ_STD_LIB (a built standard library) and KOLOQ_STD_BIN.
#########################################################################################

set -uo pipefail

TESTS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"     # toolchain/tests/
KOLOQ_TOOLCHAIN_DIR="$(cd "$TESTS_DIR/.." && pwd)"                  # toolchain
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

if [ -z "${KOLOQ_STD_LIB:-}" ]; then
    echo "Error: KOLOQ_STD_LIB is not set (activate the development environment first: build/devenv.sh, doc/BUILDING.md section 2)" >&2
    exit 1
fi

# The standard library and kqtc.kqs in one directory (tests/lib/common.sh: built
# once per state of the sources, then shared by every script below).
source "$TESTS_DIR/lib/common.sh"
REPO_ROOT="$KQ_REPO_ROOT"
# What changed (tests/lib/changes.sh): the branch not yet pushed and the working tree,
# or the list a level of tests/run_checks.sh handed on.
source "$REPO_ROOT/tests/lib/changes.sh"
source "$REPO_ROOT/tests/lib/machine.sh"

# stage <lane> <key> <name> <command...>: one stage of the suite, in the lane given.
STAGE_KEYS=()
STAGE_NAMES=()
STAGE_LANES=()
STAGE_COMMANDS=()
stage() {
    STAGE_LANES+=("$1")
    STAGE_KEYS+=("$2")
    STAGE_NAMES+=("$3")
    shift 3
    STAGE_COMMANDS+=("$*")
}

# tests/pkg on the native koloq, in both compile modes side by side:
# the native compiler inside koloq, and the kqc on PATH as a process. The tests are the
# Koloq programs of tests/pkg/programs, run by kqsweep.
pkg_cli() {
    local mode status=0 modes="$PKGCLI_MODES"
    for mode in $modes; do
        KOLOQ_COMPILE_MODE="$mode" bash "$TESTS_DIR/pkg/run_native_cli.sh" >"$WORK/pkgcli-$mode.out" 2>&1 &
    done
    wait
    for mode in $modes; do
        # A failed case: koloq-sweep's FAILED line and the detail that follows it (the
        # case's exit code and the tails of its stderr and stdout), with the programmed
        # test's own [FAIL] lines. -a: a test may print a byte that makes grep take the
        # whole output for binary.
        awk '/^koloq-sweep: +FAILED /{shown=1} /^koloq-sweep: FAILED$/{shown=0}
             shown || /^koloq-sweep: .*\[(FAIL|ERROR)\]/' "$WORK/pkgcli-$mode.out" | head -200 | sed "s/^/  $mode: /"
        echo "$mode: $(tail -1 "$WORK/pkgcli-$mode.out")"
        grep -q " passed" <(tail -1 "$WORK/pkgcli-$mode.out") || status=1
    done
    echo "   (expected: koloq-sweep: 73 passed (tests/pkg/programs) in each mode run: $modes)"
    return $status
}

# The demonstrators of doc/lang/demo, built from a copy with the installed koloq, their lock
# as committed (--locked): what a change of the library or of a demonstrator can break, in a
# fraction of pkgcli, which runs them too (tests/pkg/programs/demos.kq).
demo_checks() {
    local work
    work="$(mktemp -d "${TMPDIR:-/tmp}/nxdemos.XXXXXX")" || return 1
    cp -R "$REPO_ROOT/doc/lang/demo" "$work/demo" || { rm -rf "$work"; return 1; }
    rm -rf "$work/demo/target"
    if (cd "$work/demo" && koloq build --locked >"$work/build.log" 2>&1); then
        echo "demos: $(ls "$work/demo/target/debug" | grep -c '\.kqx$') executables built, the lock as committed"
        rm -rf "$work"
        return 0
    fi
    grep -E "error|refused|lock" "$work/build.log" | head -20
    echo "demos: FAILED"
    rm -rf "$work"
    return 1
}

# tests/lang/code on the native kqc and kqdis against its frozen references.
code_references() {
    bash "$TESTS_DIR/code/run_code_references.sh" "$WORK/bin"
}

# The native lexer's tokens on the test programs against their frozen hashes.
token_references() {
    bash "$TESTS_DIR/frontend/lexer/run_token_references.sh" "$WORK/lib"
}

# koloq-doc against its frozen references, and encoding.markdown on the CommonMark
# specification.
doc_references() {
    bash "$TESTS_DIR/doc/run_doc_references.sh" "$WORK/lib" "$WORK/bin"
}

mcp_checks() {
    bash "$TESTS_DIR/mcp/run_mcp_checks.sh" "$WORK/lib" "$WORK/bin"
}

kqprof_checks() {
    bash "$TESTS_DIR/prof/run_kqprof_checks.sh" "$WORK/lib" "$WORK/bin"
}

repl_checks() {
    bash "$TESTS_DIR/repl/run_repl_checks.sh" "$WORK/lib" "$WORK/bin"
}

skill_checks() {
    bash "$TESTS_DIR/skills/run_skill_checks.sh" "$WORK/lib" "$WORK/bin"
}

guide_checks() {
    # Every chapter at N3 (no --changed). At N1 and N2 (--changed): the chapters that changed,
    # and the chapter of each standard-library module that changed (std/net/
    # http/... is the chapter *-net.http.md, else *-net.md); a change of the checker or of this
    # stage replays three chapters to check the stage itself. Every chapter is long on a slow
    # machine: user decision, 2026-11-13.
    if [ "${KQ_GUIDE_CHANGED:-0}" != 1 ]; then
        bash "$TESTS_DIR/guide/run_guide_checks.sh" "$WORK/lib" "$WORK/bin"
        return
    fi
    local guide="$REPO_ROOT/doc/lang/guide" f m c chapters=""
    while IFS= read -r f; do
        case "$f" in
            doc/lang/guide/*.md)
                [ -f "$REPO_ROOT/$f" ] && chapters="$chapters $(basename "$f" .md)" ;;
            std/*/*)
                m="${f#std/}"; m="${m%/*}"
                while [ -n "$m" ]; do
                    c="$(ls "$guide"/*-"$(echo "$m" | tr / .)".md 2>/dev/null | head -1)"
                    if [ -n "$c" ]; then chapters="$chapters $(basename "$c" .md)"; break; fi
                    case "$m" in */*) m="${m%/*}" ;; *) m="" ;; esac
                done ;;
            toolchain/tests/guide/*|toolchain/tests/skills/check_skills.kq)
                chapters="$chapters 01-introduction 22-formatted-strings 99-unicode" ;;
        esac
    done < <(kq_changed_files "$REPO_ROOT")
    chapters="$(echo $chapters | tr ' ' '\n' | sort -u | tr '\n' ' ')"
    if [ -z "${chapters// /}" ]; then
        echo "guide: no chapter or module of the guide changed"
        return 0
    fi
    echo "guide: the chapters of what changed: $chapters"
    bash "$TESTS_DIR/guide/run_guide_checks.sh" "$WORK/lib" "$WORK/bin" $chapters
}

tutorial_checks() {
    # The whole tutorial at every level: its fifteen states build in seconds each.
    bash "$TESTS_DIR/tutorial/run_tutorial_checks.sh" "$WORK/lib" "$WORK/bin"
}

api_checks() {
    bash "$TESTS_DIR/linker/run_api_checks.sh" "$WORK/lib" "$WORK/bin"
}

# The test programs are built, then run on the C VM (with a 2 GB heap, room for the
# ones that compile packages), four at a time; their output is printed
# in order.
unit_tests() {
    local status=0 src name i=0 k
    mkdir -p "$WORK/unit"
    : >"$WORK/unit/list"
    while IFS= read -r src; do
        i=$((i + 1))
        printf '%03d %s\n' "$i" "$src" >>"$WORK/unit/list"
    done < <(find "$TESTS_DIR" -name '*_test.kq' | sort)
    for k in 0 1 2 3; do
        (
            awk -v k="$k" '(NR - 1) % 4 == k' "$WORK/unit/list" | while read -r i src; do
                name="$(basename "${src%.kq}")"
                {
                    echo "== $name =="
                    if kqx="$(kq_build_program "$src" "$WORK/lib" "$WORK")"; then
                        "${KOLOQ_C_VM:-$REPO_ROOT/vm/bin/kqvm}" --heap-size 2G "$kqx" </dev/null || echo "$name" >>"$WORK/unit/failed"
                    else
                        echo "  COMPILE FAILED"
                        echo "$name (compile)" >>"$WORK/unit/failed"
                    fi
                } >"$WORK/unit/$i.log" 2>&1
            done
        ) &
    done
    wait
    cat "$WORK"/unit/*.log
    [ ! -f "$WORK/unit/failed" ]
}

# Six lanes, balanced on the durations of a whole N3 (macOS, Ubuntu, Windows): selfhost alone;
# the stages that run koloq-repl apart from one another (the guide alone, the REPL's sessions
# alone, the skills with the short stages), since koloq-repl compiles and loads a .kqd for each
# entry and was the longest lane; the frontend's own jobs side by side in a third; koloq in a
# fourth. A smaller machine folds them (fold_lanes, below).
stage 3 unit "unit tests" unit_tests
# The toolchain end to end (kqa, kql, kqvm) on tests/vm/kqa.
stage 3 kqa "tests/vm/kqa assembled by kqa, linked by kql, run on kqvm" "$TESTS_DIR/asm/run_kqa_checks.sh"
# The programs of tests/lang/compiled compiled by kqc (kqtc.codegen), run on kqvm.
stage 3 compiled "tests/lang/compiled compiled by kqc, run on kqvm" "$TESTS_DIR/compiled/run_compiled_checks.sh"
# The diagnostics of tests/lang/core, frozen on the native frontend.
stage 3 corediag "tests/lang/core diagnostics, frozen on the native frontend" "$TESTS_DIR/frontend/check/run_corediag.sh"
stage 4 pkgcli "native koloq (tools/koloq) on tests/pkg, in process and as a process" pkg_cli
stage 4 demos "the demonstrators of doc/lang/demo, built, their lock as committed" demo_checks
stage 2 coderef "tests/lang/code: the native kqc and kqdis vs the frozen references" code_references
stage 2 tokref "the native lexer's tokens on the test programs vs their frozen hashes" token_references
# koloq spec 9.9: a library compiled against another API of its dependency is refused.
stage 2 apis "API fingerprints: a library linked with another API of its dependency" api_checks
stage 2 docref "koloq-doc: extraction, checks and sites vs the frozen references; CommonMark" doc_references
# Self-hosting: the native koloq builds kqtc and the tools as the build scripts do.
stage 1 selfhost "self-hosting: koloq build of toolchain vs build_kqtc.sh + build_tools.sh" "$TESTS_DIR/parity/run_parity_selfhost.sh"
# Relocation: one project built from two prefixes gives the same bytes.
stage 2 reloc "relocation: a project built from two prefixes, the same bytes" "$TESTS_DIR/reloc/run_reloc_checks.sh"

stage 2 kit "installed toolchain: copied anywhere, it runs with no KOLOQ_* variable" "$TESTS_DIR/kit/run_kit_checks.sh"
# The language server against its sessions.
stage 3 lsp "language server (kqtc.lsp, tools/kqlsp): LSP sessions" "$TESTS_DIR/lsp/run_lsp_checks.sh"
# The MCP server for assistants against its sessions.
stage 2 mcp "MCP server (tools/kqmcp): sessions and command line" mcp_checks
# The profiler (doc/tools/spec/koloq-prof/): koloq-prof run, report, export, diff on a program of known shape.
stage 2 koloq-prof "profiler (tools/kqprof, kqvm-prof): counts, callers, stacks, the file" kqprof_checks
# The REPL against its sessions.
stage 6 repl "REPL (tools/kqrepl): sessions and command line" repl_checks
# The examples of the skills the toolchain ships, run in koloq-repl, vs their transcripts.
stage 2 skills "skills (doc/skills): their examples run in koloq-repl" skill_checks
# Every example of the language guide runs as written (or is fenced no-check).
stage 5 guide "guide (doc/lang/guide): its examples run in koloq-repl" guide_checks
# The tutorial: its states of the shop build, pass their tests and print what it shows, its
# blocks quote them, its other examples run in kqrepl.
stage 2 tutorial "tutorial (doc/lang/tutorial): its states, its quotes, its examples" tutorial_checks

# changed_stages: the keys of the stages the changed files (kq_changed_files: the
# branch not yet pushed and the working tree) can affect -- `all` for a file the
# mapping does not know.
changed_stages() {
    local f
    kq_changed_files "$REPO_ROOT" | while IFS= read -r f; do
        case "$f" in
            # The skills' examples run in koloq-repl (stage skills).
            doc/skills/*) echo skills ;;
            # The language guide's examples run in koloq-repl (stage guide).
            doc/lang/guide/*) echo guide ;;
            # The tutorial (stage tutorial).
            doc/lang/tutorial/*) echo tutorial ;;
            # The demonstrators: built, their lock checked (stage demos); pkgcli runs them
            # (demos.kq) when koloq changes, and at N3.
            doc/lang/demo/*) echo demos ;;
            doc/*|*.md) ;;
            # What no stage of this suite builds or runs: the skills, the CI workflows, the
            # installers but install.sh (the release workflow runs them on each target's archives), the
            # SBOM's writer (the release workflow's, from the vcpkg ports), the
            # version and the seed (the gate's
            # build/version.sh check; build/seed.sh is the bootstrap's), and a
            # disassembly left in the tree (*.kqa: kqdis's output, untracked files count).
            install/install.sh) echo kit ;;
            .claude/*|.github/*|install/*|build/sbom.sh|VERSION|build/version.sh|build/seed.sh|build/seed.txt|*.kqa) ;;
            tests/kqapp/*) ;;
            # the fuzzing campaigns: run by hand
            tests/fuzz/*) ;;
            # The benches: measurement scripts and the twins
            # of the compare programs, run by nobody but their author.
            vm/bench/*.py|vm/bench/programs/compare/*|vm/proto/*|toolchain/tests/pkg/bench_pkg.sh) ;;
            # The language models' evaluation bench: run by hand, never here.
            toolchain/bench/ai/*) ;;
            # The build scripts: selfhost compares them with koloq; lsp picks its kqc with
            # kqc_choice.sh; reloc rebuilds the standard library with build_stdlib.sh.
            # The development environment's script: its check (tests/devenv) is run_checks.sh's,
            # at every level; no stage of this suite runs it.
            build/devenv.sh) ;;
            # The licensing files and their check: run_checks.sh runs tests/license at every
            # level, no stage of this suite reads them.
            tests/license/*|REUSE.toml|LICENSE-MIT|LICENSE-APACHE|AUTHORS|THIRD_PARTY_LICENSES) ;;
            # The check of the marks of history: run_checks.sh runs tests/marks at every level.
            tests/marks/*) ;;
            # The references a 1.x keeps: the gate runs them, no stage of this suite.
            tests/frozen/*) ;;
            # The base configuration schema against the VM: the gate's step, no stage of this suite.
            tests/runtime_schema/*) ;;
            # The WebAssembly VM's programs and runner: the gate's step, no stage of this suite.
            tests/wasm/*) ;;
            # The playground (a page, its site and its check): the gate's step, no stage of this suite.
            playground/*) ;;
            build/*) echo selfhost lsp kit reloc ;;
            # The VM finds its toolchain (main.c, kit.c, the PAL) and the natives read its data files.
            vm/src/main.c|vm/src/core/kit.c|vm/include/kqvm/kit.h|vm/src/pal/*|vm/include/kqvm/pal.h|vm/src/native/unicode_names.c|vm/src/native/tz_natives.c|vm/build/build.sh|toolchain/tests/kit/*) echo kit ;;
            # The sessions of the language server and of koloq-mcp cite the diagnostics' positions.
            toolchain/kqtc/frontend/sema/*|toolchain/tests/frontend/typing/*)
                echo unit corediag coderef lsp mcp ;;
            toolchain/kqtc/frontend/*|toolchain/tests/frontend/*)
                echo unit lsp mcp corediag coderef tokref apis ;;
            toolchain/kqtc/format/metadata/*) echo unit coderef apis reloc ;;
            # The assembler (kqa, kql's inputs); koloq-doc's highlighting reads its tokens. kqc does
            # not go through it.
            toolchain/kqtc/asm/*|toolchain/tests/asm/*) echo kqa unit docref reloc ;;
            toolchain/kqtc/codegen/*|toolchain/tests/codegen/*) echo kqa compiled unit pkgcli coderef reloc ;;
            # The natives' catalog names numbers: what reads or writes a native call.
            toolchain/kqtc/format/natives/*) echo unit coderef ;;
            # The binary formats: what writes and reads them -- the assembler, the linker, kqc's
            # output, the API index, relocation. The tools that only run programs (the REPL, the
            # language server, koloq-doc, the skills, the guide) are covered by the gate's sweeps,
            # which every format change runs, and by N3.
            toolchain/kqtc/format/*|toolchain/tests/format/*) echo unit kqa compiled coderef apis reloc ;;
            toolchain/kqtc/linker/*|toolchain/tests/linker/*) echo unit kqa compiled pkgcli coderef apis reloc ;;
            toolchain/kqtc/doc/*|toolchain/tests/doc/*) echo unit docref mcp ;;
            toolchain/tools/kqdis/*|toolchain/tests/kqdis/*) echo coderef kqa ;;
            tests/vm/kqa/programs/*|vm/src/core/cpu.c|vm/src/core/actor_glue.c) echo kqa compiled ;;
            # The loaders and the load-time verifier: every module any stage loads goes through them.
            vm/src/core/program.c|vm/src/core/verify.c|vm/include/kqvm/verify.h|vm/src/core/dynlib_load.c) echo all ;;
            toolchain/tests/compiled/*|tests/lang/compiled/*) echo compiled unit coderef ;;
            toolchain/tools/kqa/*) echo kqa ;;
            toolchain/tools/kql/*) echo kqa ;;
            toolchain/tools/kqdoc/*) echo unit docref mcp ;;
            std/encoding/markdown/*) echo unit coderef docref guide ;;
            std/semver/*|std/encoding/toml/*|std/runtime/*|toolchain/tests/pkg/*) echo unit pkgcli guide ;;
            # The DAP sessions' runner (H4): the gate's DAP step runs it.
            toolchain/tools/kqdbg/*|toolchain/tests/dap/*) ;;
            # kqapp's launchers: the `kit` stage runs the commands it installs.
            toolchain/kqtc/pkg/install/*) echo unit pkgcli selfhost reloc kit ;;
            toolchain/kqtc/pkg/*|toolchain/tools/koloq/*|toolchain/tools/kqapp/*|toolchain/kqtc/argparse/*) echo unit pkgcli selfhost reloc tutorial ;;
            # Memory sizes, read by the linker, kqc and koloq's manifest.
            toolchain/kqtc/sizes/*) echo unit kqa pkgcli selfhost reloc ;;
            toolchain/tests/reloc/*) echo reloc ;;
            toolchain/koloq.toml|toolchain/*/koloq.toml|toolchain/*/*/koloq.toml|toolchain/tests/parity/run_parity_selfhost.sh) echo selfhost ;;
            toolchain/tools/kqc/*|toolchain/kqtc/driver/*) echo unit lsp mcp coderef apis reloc compiled repl skills ;;
            toolchain/tests/code/*|tests/lang/code/*) echo coderef tokref ;;
            tests/vm/lang/programs/*) echo tokref ;;
            toolchain/kqtc/lsp/*|toolchain/tools/kqlsp/*|toolchain/tests/lsp/*) echo lsp mcp ;;
            toolchain/tools/kqmcp/*|toolchain/tests/mcp/*) echo mcp ;;
            toolchain/tools/kqrepl/*|toolchain/tests/repl/*) echo repl mcp skills tutorial ;;
            toolchain/tests/skills/*) echo skills guide tutorial ;;
            toolchain/tests/guide/*) echo guide ;;
            toolchain/tests/tutorial/*) echo tutorial ;;
            toolchain/tools/kqprof/*|toolchain/tests/prof/*|vm/src/core/profile.c|vm/include/kqvm/profile.h) echo koloq-prof ;;
            # The test engine and koloq-sweep: the gate's sweeps run on them; selfhost builds kqsweep.
            toolchain/kqtc/check/*|toolchain/tests/check/*) echo unit selfhost ;;
            toolchain/tools/kqsweep/*) echo selfhost ;;
            tests/pkg/*) echo pkgcli ;;
            tests/lang/core/*) echo corediag coderef tokref ;;
            # The VMs and the gate's own tests: the gate's (run_verification.sh).
            vm/*|tests/*) ;;
            # A standard-library module: its suite and the sweeps are the gate's; here the
            # unit tests and the bytecode references of the tools built on it (N2: more).
            # The demonstrators use the modules: a module change that refuses one of them
            # shows in the stage demos.
            # the language server's and koloq-mcp's frozen sessions read these modules' documentation
            # (completion, hover, koloq_doc): a function added to `io` changes their answers
            std/io/*|std/encoding/json/*|std/tui/*) echo unit coderef lsp mcp guide demos tutorial ;;
            std/*) echo unit coderef guide demos tutorial ;;
            *) echo all ;;
        esac
    done | tr ' ' '\n' | sort -u | tr '\n' ' '
}

# changed_stages_all: the changes need every stage (a file the mapping does not know).
changed_stages_all() {
    case " $(changed_stages) " in *" all "*) return 0 ;; esac
    return 1
}

# stages_for <level>: the stages the changes (kq_changed_files) select at a level, `all` for
# every stage but selfhost.
#   selfhost (koloq building the toolchain as the build scripts do: both build it whole, the
#   longest stage) only when koloq or the build changed -- the mapping names it then --, not
#   for every change the mapping does not know; never at N0 and N1: N2 runs it before a push.
#   N1: the skills' examples (koloq-repl, about 90 s) when the skills changed; a change of kqc or
#   koloq-repl reaches them at N2. N0 (the compiler's quick check): the compiler's own stages
#   alone, and the REPL sessions when the linker, the driver or koloq-repl changed -- the rest at
#   N1 and N2, by the session that integrates.
stages_for() {
    local level="$1" sel quick="" s
    sel=" $(changed_stages) "
    case "$level" in
        n0)
            case "$sel" in *" all "*) sel=" unit kqa compiled corediag coderef tokref apis " ;; esac
            for s in $sel; do
                case " unit kqa compiled corediag coderef tokref apis " in *" $s "*) quick="$quick $s" ;; esac
            done
            # The list is read whole before grep: `| grep -q` under pipefail fails when grep
            # leaves before the list is written (SIGPIPE).
            if grep -q -E '^toolchain/(kqtc/(linker|driver)/|tools/(kqc|koloq-repl)/)' <<<"$(kq_changed_files "$REPO_ROOT")"; then
                quick="$quick repl"
            fi
            sel=" $quick " ;;
        n1)
            if ! grep -q -E '^(doc/skills/|toolchain/tests/skills/)' <<<"$(kq_changed_files "$REPO_ROOT")"; then
                sel="${sel/ skills / }"
            fi
            sel="${sel/ selfhost / }" ;;
    esac
    echo $sel
}

# expand_stages <stages>: the stage keys, one line, `all` replaced by every stage but selfhost.
expand_stages() {
    local k out=""
    case " $1 " in
        *" all "*)
            for k in "${STAGE_KEYS[@]}"; do
                case "$k" in selfhost) case " $1 " in *" selfhost "*) out="$out $k" ;; esac ;; *) out="$out $k" ;; esac
            done ;;
        *) for k in "${STAGE_KEYS[@]}"; do case " $1 " in *" $k "*) out="$out $k" ;; esac; done ;;
    esac
    echo $out
}

# has <stages> <key>: the key is one of the stages.
has() { case " $1 " in *" $2 "*) return 0 ;; esac; return 1; }

# What to run: every stage, the stages named, or (--changed) those a change can affect.
SELECTED=""
CHANGED=0
for arg in "$@"; do
    case "$arg" in
        --list)
            for i in "${!STAGE_KEYS[@]}"; do printf '%-9s %s\n' "${STAGE_KEYS[$i]}" "${STAGE_NAMES[$i]}"; done
            exit 0 ;;
        --changed) CHANGED=1 ;;
        *)
            case " ${STAGE_KEYS[*]} " in
                *" $arg "*) SELECTED="$SELECTED $arg" ;;
                *) echo "unknown stage: $arg (run_tests.sh --list)" >&2; exit 2 ;;
            esac ;;
    esac
done
# pkgcli's compile modes: both, but in-process alone at N0 and N1 (the same tests through
# kqc as a process are N2's), or what the level below decides.
PKGCLI_MODES="in-process subprocess"
case "${KQ_LEVEL:-}" in n0|n1) PKGCLI_MODES="in-process" ;; esac
if [ "$CHANGED" = 1 ]; then
    KQ_GUIDE_CHANGED=1
    if [ "${KQ_LEVEL:-}" = n2 ] && [ -n "${KQ_N2_FULL_LIST:-}" ]; then
        # N2 after a green check: what N1 selects in the changes since that check (the earlier
        # ones were checked green), and what N2 adds over the changes not pushed yet --
        # selfhost, the skills, and pkgcli's other mode.
        delta="$(expand_stages "$(stages_for n1)")"
        full="$(expand_stages "$(KQ_CHANGED_LIST="$KQ_N2_FULL_LIST" stages_for n2)")"
        own=""
        for k in selfhost skills; do
            has "$full" "$k" && ! has "$delta" "$k" && own="$own $k"
        done
        if has "$full" pkgcli && ! has "$delta" pkgcli; then
            own="$own pkgcli"
            PKGCLI_MODES="subprocess"
        fi
        SELECTED="$(expand_stages "$delta $own")"
        echo "== N2 after the last green check -- since it: ${delta:-nothing}; N2's own:${own:- nothing} =="
    else
        SELECTED="$(expand_stages "$(stages_for "${KQ_LEVEL:-n2}")")"
        echo "== changed: ${SELECTED:-nothing} =="
    fi
    if [ -z "$SELECTED" ]; then
        echo "== nothing the native suite tests has changed: no stage to run =="
        exit 0
    fi
elif [ -z "$SELECTED" ] && [ -n "${KQ_DONE_LIST:-}" ]; then
    # N3 after a green N2 on the same tree: every stage that N2 did not run. The guide stays:
    # N2 replays only the chapters that changed.
    done_stages="$(expand_stages "$(KQ_CHANGED_LIST="$KQ_DONE_LIST" stages_for n2)")"
    for k in "${STAGE_KEYS[@]}"; do
        if [ "$k" = guide ] || ! has "$done_stages" "$k"; then SELECTED="$SELECTED $k"; fi
    done
    SELECTED="$(echo $SELECTED)"
    echo "== N3 after a green N2 on this tree -- N2 ran: ${done_stages:-nothing}; the rest: $SELECTED =="
fi
selected() {
    # Every stage (N3: with KQ_SELFHOST=1) but selfhost: it compares koloq's build of the
    # toolchain with the build scripts', which only koloq or the build can make differ
    # (user decision, 2026-10-27) -- N1/N2 run it when they change, `run_tests.sh selfhost`
    # or KQ_SELFHOST=1 otherwise.
    if [ -z "$SELECTED" ]; then
        [ "$1" = selfhost ] && [ "${KQ_SELFHOST:-0}" != 1 ] && return 1
        return 0
    fi
    case " $SELECTED " in *" $1 "*) return 0 ;; esac
    return 1
}

START_SECONDS=$SECONDS
echo "== building kqtc.kqs and the native tools =="
kq_prepare_lib "$WORK/lib" || exit 1
# The native tools too, before two lanes ask for them at once -- when a stage to run uses them.
if selected coderef || selected apis || selected unit || selected pkgcli || selected selfhost || selected docref || selected mcp || selected repl || selected skills || selected guide || selected tutorial; then
    kq_prepare_tools "$WORK/lib" "$WORK/bin" >"$WORK/tools.log" 2>&1 || { cat "$WORK/tools.log"; exit 1; }
    # The tree's native tools first on PATH: a stage that runs `kqc`, `kqa`, `kql` or
    # `kqdis` by name (koloq's own tests, selfhost, the object corpus) takes these.
    PATH="$WORK/bin:$PATH"
    KQ_SUITE_BIN="$WORK/bin"
    export PATH KQ_SUITE_BIN
fi

# run_stage <index>: the stage's output, status and duration, in $WORK/stages.
run_stage() {
    local i="$1" start=$SECONDS status=0
    ${STAGE_COMMANDS[$i]} >"$WORK/stages/$i.log" 2>&1 || status=1
    echo "$status $((SECONDS - start))" >"$WORK/stages/$i.result"
}

# report_stage <index>: print what run_stage kept, and count a failure.
report_stage() {
    local i="$1" status seconds
    read -r status seconds <"$WORK/stages/$i.result"
    echo "== ${STAGE_NAMES[$i]} =="
    cat "$WORK/stages/$i.log"
    echo "   [time] ${STAGE_NAMES[$i]}: $seconds s"
    if [ "$status" != 0 ]; then
        rc=1
        failed+=("${STAGE_NAMES[$i]}")
    fi
}

# fold_lanes <count>: the six lanes into that many. Four (a machine of 5 to 8 processors):
# selfhost alone, the frontend, koloq then the REPL's sessions, the short stages then the guide
# -- two stages that drive koloq-repl at a time, not three. Three (4 processors or fewer): selfhost
# alone, the frontend with koloq, every stage that drives koloq-repl (skills, guide, REPL) one after
# another with the short stages -- side by side, they missed their time limits there.
fold_lanes() {
    local i to
    for i in "${!STAGE_LANES[@]}"; do
        to="${STAGE_LANES[$i]}"
        case "$1:$to" in
            4:5) to=2 ;;
            4:6) to=4 ;;
            3:4) to=3 ;;
            3:5|3:6) to=2 ;;
        esac
        STAGE_LANES[$i]="$to"
    done
}
# KOLOQ_TEST_LANES: 1 runs the stages one after the other, printing as they go; 3 or 4 folds the
# lanes; 6 (or more) keeps them. By default, from the machine's processors (tests/lib/machine.sh).
LANES="${KOLOQ_TEST_LANES:-}"
if [ -z "$LANES" ]; then
    cores="$(kq_cores)"
    if [ "$cores" -gt "$KQ_SMALL_MACHINE_CORES" ]; then
        LANES=6
    elif [ "$cores" -gt 4 ]; then
        LANES=4
    else
        LANES=3
    fi
fi
case "$LANES" in
    1|6) ;;
    2|3) LANES=3; fold_lanes 3 ;;
    4|5) LANES=4; fold_lanes 4 ;;
    *) LANES=6 ;;
esac
[ "$LANES" = 6 ] || echo "   ($LANES lanes: $(kq_cores) processors${KOLOQ_TEST_LANES:+, KOLOQ_TEST_LANES=$KOLOQ_TEST_LANES})"

rc=0
failed=()
mkdir -p "$WORK/stages"
echo "   [time] build kqtc.kqs and the native tools: $((SECONDS - START_SECONDS)) s"
if [ "$LANES" = 1 ]; then
    for i in "${!STAGE_NAMES[@]}"; do
        selected "${STAGE_KEYS[$i]}" || continue
        run_stage "$i"
        report_stage "$i"
    done
else
    for lane in $(printf '%s\n' "${STAGE_LANES[@]}" | sort -u); do
        (
            for i in "${!STAGE_NAMES[@]}"; do
                [ "${STAGE_LANES[$i]}" = "$lane" ] && selected "${STAGE_KEYS[$i]}" && run_stage "$i"
            done
        ) &
    done
    wait
    for i in "${!STAGE_NAMES[@]}"; do
        selected "${STAGE_KEYS[$i]}" && report_stage "$i"
    done
fi

echo "   [time] total: $((SECONDS - START_SECONDS)) s"
echo
if [ $rc -eq 0 ]; then
    if [ -n "$SELECTED" ]; then
        echo "== PASSED:$SELECTED (not the whole suite) =="
    else
        echo "== ALL PASSED =="
    fi
else
    echo "== FAILED: ${failed[*]} =="
fi
exit $rc
