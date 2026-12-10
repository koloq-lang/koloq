#!/bin/bash
# A solver for run_ai_bench: the prompt on stdin, the model's answer on stdout, through
# Antigravity in print mode (`agy --print`), isolated from everything that could teach it
# Koloq besides the prompt, as solvers/claude.sh is:
#   - an empty temporary working directory: no rules, no files;
#   - --disable-slash-commands: no skills;
#   - a PreToolUse hook of that directory (.agents/hooks.json) that denies every tool:
#     agy has no option for "no tools", and its permission rules do not stop search_web.
# Each tool the model still tried is reported on stderr (`agy.sh: tool denied: <name>`).
# An exhausted quota (RESOURCE_EXHAUSTED) ends with status 75: the run is stopped.
# An answer takes at most KQ_BENCH_AGY_TIMEOUT seconds (default 540, below the bench's own
# 600): agy then ends, killed with what it started, and the answer is empty.
# The model is KQ_BENCH_MODEL (default gemini-4-argon-medium; `agy models` lists them);
# the binary is AGY_BIN, else `agy` on PATH, else ~/.local/bin/agy.
set -u
LIMIT=${KQ_BENCH_AGY_TIMEOUT:-540}
MODEL=${KQ_BENCH_MODEL:-gemini-4-argon-medium}
BIN=${AGY_BIN:-$(command -v agy || echo "$HOME/.local/bin/agy")}
if [ ! -x "$BIN" ]; then
    echo "agy.sh: no agy binary (set AGY_BIN)" >&2
    exit 3
fi
WORK=$(mktemp -d "${TMPDIR:-/tmp}/kq-bench-solver.XXXXXX") || exit 3
trap 'rm -rf -- "$WORK"' EXIT
mkdir -p "$WORK/.agents" || exit 3
cat > "$WORK/.agents/deny.sh" <<EOF
#!/bin/sh
grep -o '"name": *"[a-z_]*"' | head -1 | sed 's/.*"\([a-z_]*\)"$/\1/' >> "$WORK/.agents/denied"
echo '{"decision":"deny","reason":"No tools are available: answer from your own knowledge."}'
EOF
chmod +x "$WORK/.agents/deny.sh"
cat > "$WORK/.agents/hooks.json" <<EOF
{ "no-tools": { "PreToolUse": [ { "matcher": "*", "hooks": [ { "type": "command", "command": "$WORK/.agents/deny.sh" } ] } ] } }
EOF
cd "$WORK" || exit 3
PROMPT=$(cat)
timeout --kill-after=10 "$LIMIT" "$BIN" --print="You are an expert programmer. Answer the user's request directly.

$PROMPT" --model "$MODEL" --print-timeout "$((LIMIT - 20))s" \
    --output-format text --disable-slash-commands < /dev/null 2> "$WORK/.agents/stderr"
status=$?
cat "$WORK/.agents/stderr" >&2
if [ -s "$WORK/.agents/denied" ]; then
    sort -u "$WORK/.agents/denied" | sed 's/^/agy.sh: tool denied: /' >&2
fi
# A quota or rate limit is no answer from the model: status 75 tells run_ai_bench to stop
# the run rather than count the attempt as failed.
if grep -q 'RESOURCE_EXHAUSTED' "$WORK/.agents/stderr"; then
    echo "agy.sh: the model's quota is exhausted" >&2
    exit 75
fi
exit $status
