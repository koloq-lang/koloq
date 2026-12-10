#!/bin/bash
# A solver for run_ai_bench: Claude Code in headless mode, isolated as solvers/claude.sh is
# (an empty temporary directory, no skills, no built-in tool, a neutral system prompt), but
# with the tools of koloq-mcp, the toolchain's MCP server (doc/tools/spec/koloq-mcp/): the model
# may check, run and look up Koloq before it answers (condition `skills_mcp` of measure.sh,
# AI-native E2). Only koloq-mcp's tools are allowed (--strict-mcp-config, --allowedTools);
# koloq-mcp starts without a project (--no-project).
# koloq-mcp's log (one line per call: `<tool> <ms> ms ok|error`) is printed on stderr at the
# end, which run_ai_bench keeps in solver.err: the calls each answer made.
# The model is KQ_BENCH_MODEL (default claude-opus-5-5); the binary is CLAUDE_BIN, else
# `claude` on PATH, else the one bundled with the VS Code extension; koloq-mcp is KOLOQ_MCP_BIN,
# else $KOLOQ_STD_BIN/koloq-mcp. KQ_BENCH_MAX_TURNS bounds the turns of one answer (default 40).
set -u
MODEL=${KQ_BENCH_MODEL:-claude-opus-5-5}
BIN=${CLAUDE_BIN:-$(command -v claude || ls -d "$HOME"/.vscode/extensions/anthropic.claude-code-*/resources/native-binary/claude 2>/dev/null | tail -1)}
if [ -z "$BIN" ] || [ ! -x "$BIN" ]; then
    echo "claude_mcp.sh: no claude binary (set CLAUDE_BIN)" >&2
    exit 3
fi
KQMCP=${KOLOQ_MCP_BIN:-${KOLOQ_STD_BIN:-}/koloq-mcp}
if [ ! -x "$KQMCP" ]; then
    echo "claude_mcp.sh: no koloq-mcp (set KOLOQ_MCP_BIN, or activate the development environment)" >&2
    exit 3
fi
WORK=$(mktemp -d "${TMPDIR:-/tmp}/kq-bench-solver.XXXXXX") || exit 3
trap 'rm -rf -- "$WORK"' EXIT
mkdir -p "$WORK/run" || exit 3
cat > "$WORK/mcp.json" <<EOF
{ "mcpServers": { "koloq-mcp": {
    "command": "$KQMCP",
    "args": ["--no-project", "--log", "$WORK/koloq-mcp.log"],
    "env": { "KOLOQ_STD_LIB": "${KOLOQ_STD_LIB:-}", "KOLOQ_STD_BIN": "${KOLOQ_STD_BIN:-}",
             "KOLOQ_STD_DOC": "${KOLOQ_STD_DOC:-}", "PATH": "$PATH" } } } }
EOF
cd "$WORK/run" || exit 3
"$BIN" -p --model "$MODEL" --output-format text --tools "" --disable-slash-commands \
    --no-session-persistence --mcp-config "$WORK/mcp.json" --strict-mcp-config \
    --allowedTools "mcp__koloq-mcp__koloq_check_snippet,mcp__koloq-mcp__koloq_run_snippet,mcp__koloq-mcp__koloq_repl,mcp__koloq-mcp__koloq_doc,mcp__koloq-mcp__koloq_search_stdlib,mcp__koloq-mcp__koloq_search_guide" \
    --max-turns "${KQ_BENCH_MAX_TURNS:-40}" \
    --system-prompt "You are an expert programmer. Answer the user's request directly. You have tools to check, run and look up Koloq code: use them before you answer."
status=$?
if [ -f "$WORK/koloq-mcp.log" ]; then
    grep -v '^koloq-mcp ' "$WORK/koloq-mcp.log" | sed 's/^/claude_mcp.sh: /' >&2
fi
exit $status
