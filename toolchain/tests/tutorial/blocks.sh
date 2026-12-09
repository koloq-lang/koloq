#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#########################################################################################
# The code blocks of the tutorial's pages that quote a file of the shop's states.
#
# A block whose fence says `from=<path>` or `from=<path>#<region>` (```koloq from=shop/04/src/main.kq#till)
# shows that file, or that region of it, as it is: the path is relative to doc/lang/tutorial.
# A region is the lines between `//[ <name>` and the `//]` that closes it (`#[ <name>` and
# `#]` in a file whose comments start with `#`, as TOML's do); regions nest,
# and every marker line is left out of what a block shows. The region's common indentation
# is removed.
#
# Usage: blocks.sh <tutorial dir> <page.md>...
#        each block compared with what it quotes; the differences are printed, the status
#        is 1 when one differs.
#        UPDATE=1 blocks.sh ...: each block rewritten from what it quotes.
#########################################################################################
set -uo pipefail
DIR="${1:?usage: blocks.sh <tutorial dir> <page.md>...}"
shift

# region <file> <name>: the region's lines, markers left out and dedented; the whole file
# when the name is empty. Status 1 when the region is not in the file.
region() {
    awk -v want="$2" '
        /^[ \t]*(\/\/|#)\[ / {
            n = $0; sub(/^[ \t]*(\/\/|#)\[ /, "", n); sub(/[ \t]+$/, "", n)
            stack[++d] = n
            if (n == want) { on = 1; found = 1 }
            next
        }
        /^[ \t]*(\/\/|#)\][ \t]*$/ {
            if (d > 0 && stack[d] == want) on = 0
            d--
            next
        }
        want == "" || on { line[++c] = $0 }
        END {
            if (want != "" && !found) exit 1
            min = -1
            for (i = 1; i <= c; i++) {
                if (line[i] ~ /^[ \t]*$/) continue
                match(line[i], /^[ ]*/)
                if (min < 0 || RLENGTH < min) min = RLENGTH
            }
            if (min < 0) min = 0
            # no blank line at either end
            first = 1; while (first <= c && line[first] ~ /^[ \t]*$/) first++
            last = c; while (last >= first && line[last] ~ /^[ \t]*$/) last--
            for (i = first; i <= last; i++) {
                s = line[i]
                if (s ~ /^[ \t]*$/) print ""; else print substr(s, min + 1)
            }
        }' "$1"
}

status=0
for page in "$@"; do
    out="$(mktemp)"
    in_block=0; spec=""; body=""
    lineno=0
    while IFS= read -r line || [ -n "$line" ]; do
        lineno=$((lineno + 1))
        if [ $in_block = 0 ]; then
            printf '%s\n' "$line" >>"$out"
            if [[ "$line" =~ ^\`\`\`[a-z]+[[:space:]].*from=([^[:space:]]+) ]]; then
                spec="${BASH_REMATCH[1]}"; in_block=1; body=""; start=$lineno
            fi
            continue
        fi
        if [[ "$line" == '```' ]]; then
            path="${spec%%#*}"; name=""
            [[ "$spec" == *"#"* ]] && name="${spec#*#}"
            if [ ! -f "$DIR/$path" ]; then
                echo "FAILED $(basename "$page"):$start: no file $path"; status=1
                want="$body"
            elif ! want="$(region "$DIR/$path" "$name")"; then
                echo "FAILED $(basename "$page"):$start: no region '$name' in $path"; status=1
                want="$body"
            fi
            if [ "${UPDATE:-0}" = 1 ]; then
                [ -n "$want" ] && printf '%s\n' "$want" >>"$out"
            else
                [ -n "$body" ] && printf '%s\n' "$body" >>"$out"
                if [ "$body" != "$want" ]; then
                    echo "FAILED $(basename "$page"):$start: the block differs from $spec"
                    diff <(printf '%s\n' "$want") <(printf '%s\n' "$body") | head -20 | sed 's/^/    /'
                    status=1
                fi
            fi
            printf '%s\n' "$line" >>"$out"
            in_block=0
            continue
        fi
        if [ -z "$body" ]; then body="$line"; else body="$body"$'\n'"$line"; fi
    done <"$page"
    if [ "${UPDATE:-0}" = 1 ] && ! cmp -s "$out" "$page"; then
        cp "$out" "$page"; echo "updated $(basename "$page")"
    fi
    rm -f "$out"
done
exit $status
