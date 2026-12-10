#!/bin/bash
# A solver for run_ai_bench: the prompt on stdin, the model's answer on stdout, through
# Claude Code in headless mode (`claude -p`), isolated from everything that could teach it
# Koloq besides the prompt:
#   - an empty temporary working directory: no CLAUDE.md, no project memory, no files;
#   - --disable-slash-commands: no skills; --tools "": it can read, run or compile nothing;
#   - a neutral --system-prompt, and --no-session-persistence.
# The model is KQ_BENCH_MODEL (default claude-opus-5-5); the binary is CLAUDE_BIN, else
# `claude` on PATH, else the one bundled with the VS Code extension.
set -u
MODEL=${KQ_BENCH_MODEL:-claude-opus-5-5}
BIN=${CLAUDE_BIN:-$(command -v claude || ls -d "$HOME"/.vscode/extensions/anthropic.claude-code-*/resources/native-binary/claude 2>/dev/null | tail -1)}
if [ -z "$BIN" ] || [ ! -x "$BIN" ]; then
    echo "claude.sh: no claude binary (set CLAUDE_BIN)" >&2
    exit 3
fi
WORK=$(mktemp -d "${TMPDIR:-/tmp}/kq-bench-solver.XXXXXX") || exit 3
trap 'rm -rf -- "$WORK"' EXIT
cd "$WORK" || exit 3
exec "$BIN" -p --model "$MODEL" --output-format text --tools "" --disable-slash-commands \
    --no-session-persistence --system-prompt "You are an expert programmer. Answer the user's request directly."
