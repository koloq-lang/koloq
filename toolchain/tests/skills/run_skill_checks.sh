#!/usr/bin/env bash
#########################################################################################
# The examples of the skills the toolchain ships (doc/skills/<name>/SKILL.md) run in koloq-repl, against
# their frozen transcripts.
#
# check_skills.kq gives each skill's ```koloq blocks to one `koloq-repl --json` session and writes
# its transcript (each entry, and what koloq-repl answered); the transcripts must be
# references/<skill>.txt. A reference may hold an entry that fails for a known, open reason
# (a compiler or VM issue, named in doc/skills/README.md): when it is fixed, the transcript
# changes, and the reference is regenerated -- as it is when a skill changes.
#
# Usage: run_skill_checks.sh <lib dir> <bin dir>   (nx_prepare_lib, nx_prepare_tools)
#        UPDATE=1 rewrites references/ (review the diff, say why in the commit)
#        KQ_SKILLS_TIMEOUT=<s> how long one skill's session may take (default 1200: koloq-syntax,
#        compiled entry by entry, takes over 600 s on a slow or loaded machine)
#########################################################################################
set -uo pipefail
LIB="${1:?usage: run_skill_checks.sh <lib dir> <bin dir>}"
BIN="${2:?usage: run_skill_checks.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/skills
SKILLS="$(cd "$HERE/../../../doc/skills" && pwd)"
REFS="$HERE/references"
WINDOWS=0
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) WINDOWS=1 ;;
esac
WORK="$(cd "$(mktemp -d "${TMPDIR:-/tmp}/nxskills.XXXXXX")" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT
export KOLOQ_STD_LIB="$LIB"
TIMEOUT="${KQ_SKILLS_TIMEOUT:-1200}"

if ! kqc "$HERE/check_skills.kq" -s "$WORK/build" -f -d "$WORK" -l "$LIB" --kqx check_skills.kqx --heap-size 256M --quiet >"$WORK/build.log" 2>&1; then
    echo "FAILED to build check_skills.kq"
    cat "$WORK/build.log"
    exit 1
fi
mkdir -p "$WORK/out"
# One session per skill, side by side: koloq-syntax alone takes most of the time.
names=()
for d in "$SKILLS"/*/; do
    n="$(basename "$d")"
    [ -f "$d/SKILL.md" ] || continue
    names+=("$n")
    ( perl -e 'alarm shift; exec @ARGV' "$TIMEOUT" kqvm "$WORK/check_skills.kqx" "$SKILLS" "$BIN/koloq-repl" "$WORK/out" "$n" >"$WORK/$n.log" 2>&1
      # 142: ended by the alarm (SIGALRM), which the report names
      [ $? -eq 142 ] && echo "$TIMEOUT" > "$WORK/$n.timedout" ) &
done
wait

ok=0; ko=0
for n in "${names[@]}"; do
    out="$WORK/out/$n.txt"
    if [ -f "$WORK/$n.timedout" ]; then
        ko=$((ko + 1))
        echo "FAILED $n: not over after $(cat "$WORK/$n.timedout") s (KQ_SKILLS_TIMEOUT)"
        continue
    fi
    if [ ! -f "$out" ]; then
        ko=$((ko + 1))
        echo "FAILED $n: no transcript"
        cat "$WORK/$n.log"
        continue
    fi
    # Under Windows, references/<skill>.windows.txt when the transcript differs there (an
    # example whose answer is the system's: a path's separator, path.Path's `win`); the
    # POSIX one otherwise. UPDATE=1 under Windows writes the Windows one only when it
    # differs from the POSIX one, and removes it when it no longer does.
    ref="$REFS/$n.txt"
    if [ "$WINDOWS" = 1 ] && [ -f "$REFS/$n.windows.txt" ]; then
        ref="$REFS/$n.windows.txt"
    fi
    if [ "${UPDATE:-0}" = 1 ]; then
        if [ "$WINDOWS" = 0 ]; then
            cp "$out" "$REFS/$n.txt"
        elif cmp -s "$out" "$REFS/$n.txt"; then
            rm -f "$REFS/$n.windows.txt"; ref="$REFS/$n.txt"
        else
            cp "$out" "$REFS/$n.windows.txt"; ref="$REFS/$n.windows.txt"
        fi
    fi
    if cmp -s "$out" "$ref"; then
        ok=$((ok + 1))
    else
        ko=$((ko + 1))
        echo "FAILED $n"
        diff "$ref" "$out" | head -30
    fi
done
echo "skills: ok=$ok ko=$ko"
[ "$ko" -eq 0 ]
