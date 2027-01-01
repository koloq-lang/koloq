# Sourced by tests/run_checks.sh, tests/run_verification.sh and
# toolchain/tests/run_tests.sh: what changed, for the targeted levels (N1, N2).
#
# The changes are those of the branch not yet pushed, plus the working tree:
# from $KQ_CHANGED_BASE if set, else the merge base with origin/main,
# else the last commit. A level computes them once, before the snapshot (which has
# no .git), and hands them on in the file $KQ_CHANGED_LIST.

# kq_change_base <repo>: the commit the changes are counted from: KQ_CHANGED_BASE when
# set; with KQ_CHANGED_FROM=last-check (N1), the state the last green N1 or N2 checked
# (refs/koloq/last-check, written by run_checks.sh) when it is in this branch's history;
# else what the branch will bring to main: from its merge base with origin/main, or from its
# upstream when there is no origin/main.
kq_change_base() {
    local repo="$1" base last parent
    if [ -n "${KQ_CHANGED_BASE:-}" ]; then
        echo "$KQ_CHANGED_BASE"
        return
    fi
    if [ "${KQ_CHANGED_FROM:-}" = last-check ]; then
        last="$(git -C "$repo" rev-parse -q --verify refs/koloq/last-check 2>/dev/null)"
        if [ -n "$last" ]; then
            # The state checked is a commit of the working tree (git stash create) on
            # top of the HEAD of the time, or that HEAD when the tree was clean.
            parent="$(git -C "$repo" rev-parse -q --verify "$last^1" 2>/dev/null)"
            if git -C "$repo" merge-base --is-ancestor "$last" HEAD 2>/dev/null ||
               { [ -n "$parent" ] && git -C "$repo" merge-base --is-ancestor "$parent" HEAD 2>/dev/null; }; then
                echo "$last"
                return
            fi
        fi
    fi
    # What will enter main: a branch already pushed is counted from main, not from its own
    # upstream (which holds its own commits, and would leave them uncounted).
    base="$(git -C "$repo" merge-base HEAD origin/main 2>/dev/null)"
    if [ -z "$base" ]; then
        base="$(git -C "$repo" merge-base HEAD '@{upstream}' 2>/dev/null)"
    fi
    if [ -n "$base" ] && [ "$base" != "$(git -C "$repo" rev-parse HEAD)" ]; then
        echo "$base"
        return
    fi
    echo HEAD
}

# kq_changed_files <repo>: the changed paths, one per line, relative to the repository
# -- from $KQ_CHANGED_LIST when a level handed them on.
kq_changed_files() {
    local repo="$1"
    if [ -n "${KQ_CHANGED_LIST:-}" ] && [ -f "$KQ_CHANGED_LIST" ]; then
        cat "$KQ_CHANGED_LIST"
        return
    fi
    local base main
    base="$(kq_change_base "$repo")"
    main="$(git -C "$repo" merge-base HEAD origin/main 2>/dev/null)"
    {
        if [ -n "$main" ] && [ "$base" != "$main" ] && [ -z "${KQ_CHANGED_BASE:-}" ] &&
           [ -z "$(git -C "$repo" rev-list --merges "$base..HEAD" ^origin/main 2>/dev/null | head -1)" ]; then
            # Counted from the last check: what main brought since by a fast-forward was
            # checked before it entered main, and is not counted again -- the files changed
            # both since the last check and since main. A merge commit of this branch since
            # the last check is a new combination of both sides: everything it brought is
            # counted. Sorted and compared byte by byte: under a locale's collation, sort and
            # comm disagree and files are lost.
            LC_ALL=C comm -12 <(git -C "$repo" diff --name-only "$base" 2>/dev/null | LC_ALL=C sort -u) \
                              <(git -C "$repo" diff --name-only "$main" 2>/dev/null | LC_ALL=C sort -u)
        else
            git -C "$repo" diff --name-only "$base" 2>/dev/null
        fi
        git -C "$repo" ls-files --others --exclude-standard 2>/dev/null
    } | sort -u
}

# kq_change_areas: the areas of the paths read on stdin, one per line:
#   c          the C VM (vm)
#   compiler   the native compiler (kqtc but its language server, package manager and
#              doc, tools/kqc): what the sweeps' programs are compiled with
#   sweep      the sweeps' programs and cases, and their engine
#   dap        the DAP sessions (kqvm-dbg)
#   leaks      the leaks step's scripts and its list of accepted leaks (tests/vm/cases/leaks)
#   wasm       the WebAssembly VM's step and its programs (tests/wasm): N2 and N3
#   playground the playground's page, its site and its browser check (playground/): N2 and N3
#   tsan       the tsan step's scripts and its skip list (tests/vm/tsan): run at N3 only
#   modules    the step that builds the VM with each module off (tests/vm/modules): N3 only
#   stdcore    root / stdext: every module depends on them
#   std:<m>    one standard-library module (its sources or its suite)
#   native     the native toolchain (toolchain): the native suite's own business
#   none       documentation
#   all        a path the mapping does not know: everything runs
kq_change_areas() {
    local f m
    while IFS= read -r f; do
        [ -n "$f" ] || continue
        case "$f" in
            # The leaks step (run_verification.sh, N2 and N3), its list of accepted leaks first:
            # a .txt below would read as documentation.
            tests/vm/cases/leaks/*) echo leaks ;;
            # The tsan step (run_verification.sh, N3 only): no N1 or N2 step concerns it.
            tests/vm/tsan/*) echo tsan ;;
            # The modules step (run_verification.sh, N3 only): the same.
            tests/vm/modules/*) echo modules ;;
            # The toolchain's cost in instructions (run_verification.sh, step 3d, N2 and N3): its
            # reference.txt would read as documentation.
            tests/perf/*) echo perf ;;
            # The WebAssembly VM's step (run_verification.sh, step 5b, N2 and N3).
            tests/wasm/*) echo wasm ;;
            # The playground's page and its check (run_verification.sh, step 5c, N2 and N3); its
            # libraries.txt would read as documentation.
            playground/*) echo playground ;;
            doc/*|*.md|*.txt|LICENSE*|.gitignore) echo none ;;
            # The skills, the workflows, the version and the
            # seed: run_checks.sh runs build/version.sh check at every level.
            .claude/*|.github/*|install/*|build/sbom.sh|VERSION|build/version.sh|build/seed.sh|build/seed.txt|*.kqa) echo none ;;
            # the fuzzing campaigns: run by hand, no check level runs them
            tests/fuzz/*) echo none ;;
            # the services of kqapp, registered with the system's service manager: run by
            # hand and by the workflow kqapp-service.yml, no check level runs them
            tests/kqapp/*) echo none ;;
            # The development environment's script and its check: run_checks.sh runs
            # tests/devenv/check_devenv.sh at every level, and nothing else runs devenv.sh.
            build/devenv.sh|tests/devenv/*) echo none ;;
            # The release script and its check: run_checks.sh runs
            # tests/release/check_release.sh with the checks of form.
            build/release.sh|tests/release/*) echo none ;;
            # How the gate reads a sweep's output, its check: run with the checks of form.
            tests/gate/*) echo none ;;
            # The order of the standard library's modules, its check: run with the checks of form.
            tests/build/*) echo none ;;
            # The licensing files and their check: tests/license at every level.
            tests/license/*|REUSE.toml|LICENSE-MIT|LICENSE-APACHE|AUTHORS|THIRD_PARTY_LICENSES) echo none ;;
            # The check of the marks of history: tests/marks at every level.
            tests/marks/*) echo none ;;
            # The references a 1.x keeps: the gate's frozen-references step.
            tests/frozen/*) echo frozen ;;
            # The base configuration schema against the VM's readers: the gate's step 3c, which
            # also runs when a reader or the schema changes (below).
            tests/runtime_schema/*) echo runtimeschema ;;
            build/*) echo native ;;
            # A case added or renamed: the sweeps compare with them; the VM did not change.
            vm/bench/sweep_baseline*) echo sweep ;;
            # The performance benches: measured by hand, not run by the gate.
            vm/bench/*.py|vm/bench/programs/compare/*|vm/proto/*|toolchain/tests/pkg/bench_pkg.sh) echo none ;;
            # The language models' evaluation bench (AI-native): run by hand, never by the gate.
            toolchain/bench/ai/*) echo none ;;
            # The profiler's VM side: the native suite's koloq-prof stage runs the tool on it.
            vm/src/core/profile.c|vm/include/kqvm/profile.h) echo c native ;;
            vm/src/actor/actor_config.c) echo c runtimeschema ;;
            vm/*) echo c ;;
            # The programs the sweeps run (koloq-sweep), and their cases: the sweeps, and tests/vm.
            tests/vm/lang/programs/*|tests/vm/lang/references/*) echo sweep ;;
            # The C VM's cases: the sweeps, and the leaks step that runs them under leaks.
            tests/vm/cases/*) echo sweep leaks ;;
            # The language's regression cases (H7): the sweeps only.
            tests/lang/regression/*) echo sweep ;;
            # The .kqa corpora, the frozen disassemblies, tests/pkg: the native suite's.
            tests/vm/*|tests/pkg/*|tests/lang/code/*|tests/lang/core/*|tests/lang/compiled/*) echo native ;;
            toolchain/kqtc/pkg/extschema/*|toolchain/kqtc/pkg/build/resources.kq) echo native runtimeschema ;;
            toolchain/kqtc/pkg/*|toolchain/tools/koloq/*|toolchain/tools/kqapp/*|toolchain/kqtc/sizes/*|toolchain/tests/pkg/*) echo native ;;
            toolchain/kqtc/lsp/*|toolchain/tools/kqlsp/*|toolchain/kqtc/doc/*|toolchain/tools/kqdoc/*) echo native ;;
            toolchain/tools/kqrepl/*|toolchain/tests/repl/*) echo native ;;
            # The test engine and koloq-sweep (C2 harness port, H1): the sweeps run on them.
            toolchain/kqtc/check/*|toolchain/tools/kqsweep/*) echo sweep native ;;
            # The assembler: kqa and kql's inputs, which the native suite's stage kqa runs; kqc
            # does not go through it, so the sweeps' programs do not change.
            toolchain/kqtc/asm/*|toolchain/tests/asm/*) echo native ;;
            # The compiler the sweeps' programs are built with (since C2.2 the only one).
            toolchain/kqtc/*|toolchain/tools/kqc/*) echo compiler native ;;
            # The DAP sessions' runner (H4) is the gate's DAP step's, not the native suite's.
            tests/dap/*|toolchain/tests/dap/*) echo dap ;;
            std/root/*|std/stdext/*) echo stdcore ;;
            std/policy/*) echo std:policy runtimeschema ;;
            std/runtime/*) echo std:runtime runtimeschema ;;
            std/*)
                # std/encoding/toml/toml.kq -> encoding.toml; std/encoding/encoding.kq ->
                # encoding (every encoding.* suite).
                m="${f#std/}"
                case "$m" in
                    */*/*) m="${m%%/*}.$(echo "$m" | cut -d/ -f2)" ;;
                    *) m="${m%%/*}" ;;
                esac
                echo "std:$m" ;;
            tests/lang/modules/*)
                m="${f#tests/lang/modules/}"; m="${m%%/*}"
                case "$m" in README.md) echo none ;; *) echo "std:$m" ;; esac ;;
            tests/lang/*) echo sweep native ;;
            toolchain/*) echo native ;;
            tests/run_checks.sh|tests/run_verification.sh|tests/lib/*) echo all ;;
            *) echo all ;;
        esac
    done | sort -u
}
