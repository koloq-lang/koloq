#!/usr/bin/env bash
# Temporary (T516), with t516-tty.yml. In the container, at the repository's root.
set -euo pipefail
bash tests/n3_ci.sh deps
git config --global --add safe.directory "*"
bash build/devenv.sh setup --prefix /opt/koloq-devenv --yes
set +u; . /opt/koloq-devenv/koloq.source; set -u
bash build/build.sh all
ok=0
for i in $(seq 1 20); do
    if bash tests/lang/modules/shell/run_tty.sh; then ok=$((ok + 1)); fi
done
echo "branch: $ok of 20 passed"
[ "$ok" = 20 ]
