#!/usr/bin/env bash
# Copyright (c) 2026 Koloq contributors
# SPDX-License-Identifier: MIT OR Apache-2.0
#
# run_and_wait.sh <owner/repo> <workflow file> [-f key=value]...
#
# Starts the workflow on the repository's default branch with the inputs given, finds the
# run it made, waits for its end and prints its id on the last line; non-zero when the run
# did not pass. GH_TOKEN needs Actions read and write on that repository.
#
# A dispatch gives no run id back: the run is the newest workflow_dispatch run of the
# workflow made after the dispatch, which a concurrent dispatch of the same workflow could
# take. The workflows started here are started by no one else at that moment.
set -euo pipefail

repo="$1"
workflow="$2"
shift 2

# A minute of margin for the clocks of the runner and of GitHub.
since="$(date -u -d '-60 seconds' +%Y-%m-%dT%H:%M:%SZ)"
gh workflow run "$workflow" -R "$repo" "$@"

run=""
for _ in $(seq 1 30); do
    sleep 10
    run="$(gh run list -R "$repo" --workflow "$workflow" --event workflow_dispatch --limit 5 \
        --json databaseId,createdAt \
        -q "[.[] | select(.createdAt >= \"$since\")] | sort_by(.createdAt) | last | .databaseId // empty")"
    [ -n "$run" ] && break
done
[ -n "$run" ] || { echo "::error::$repo: no run of $workflow appeared within 5 minutes of its dispatch"; exit 1; }

echo "$repo: $workflow, run https://github.com/$repo/actions/runs/$run"
status=0
gh run watch "$run" -R "$repo" --interval 30 --exit-status >/dev/null || status=$?
conclusion="$(gh run view "$run" -R "$repo" --json conclusion -q .conclusion)"
echo "$repo: $workflow ended: $conclusion"
echo "$run"
exit "$status"
