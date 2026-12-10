#!/bin/bash
# Builds the context of the condition `skills`: the skills koloq-syntax, koloq-pitfalls and
# koloq-actors of a Koloq developer (doc/skills/ of this repository, the ones the toolchain ships and
# `koloq skills` installs), without their YAML header, one after the other. The skills of
# building, testing and debugging are left out: they do not help a model that has no tools.
#     contexts/make_skills.sh > work/skills.md
# The commit they were taken from goes in the first line, so that a measure says which
# skills it measured.
set -eu
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"            # toolchain/bench/ai/contexts
REPO="$(cd "$HERE/../../../.." && pwd)"
echo "<!-- skills of Koloq $(git -C "$REPO" rev-parse --short HEAD) -->"
for s in koloq-syntax koloq-pitfalls koloq-actors; do
    awk 'NR == 1 && $0 == "---" { skip = 1; next } skip && $0 == "---" { skip = 0; next } !skip' "$REPO/doc/skills/$s/SKILL.md"
    echo
done
