#!/usr/bin/env bash
#########################################################################################
# koloq-doc against its frozen references.
#
# The inputs belong to the tests (copies, not the live standard library), so that only
# a change of koloq-doc changes a reference:
#
#   extract   dump_comments, dump_ir and dump_verify (every doc-comment as the parser
#             makes it, the documentation IR, the strict checks' findings) on every file
#             of samples/, sites/ and corpus/ (copies of five modules of the standard
#             library, corpus/README.md) -- references/extract/<file>.{comment,ir,verify}
#   sites     `koloq-doc build`, Markdown and HTML, on the samples and the site samples under
#             the options the parity used, and what it refuses -- references/sites/
#             <job>.txt: its arguments, exit status and output, then the SHA-256 of
#             every file it wrote (the theme's assets are the same in every site; a
#             difference names the file, rebuild at both commits to see it)
#   archive   `koloq-doc markdown` on archive/, the archive read back with compress.ZipReader
#             (dump_zip), and what it refuses -- references/archive/<job>.txt
#   markdown  encoding.markdown on the 652 examples of the CommonMark 0.30
#             specification, against the specification itself (commonmark.kq)
#
# The paths in the dumps and the outputs are relative to the repository's root, so the
# references are the same on every machine.
#
# Usage: run_doc_references.sh <lib dir> <bin dir>   (kq_prepare_lib, kq_prepare_tools)
#        UPDATE=1 rewrites references/ (review the diff, say why in the commit)
#########################################################################################
set -uo pipefail
LIB="${1:?usage: run_doc_references.sh <lib dir> <bin dir>}"
BIN="${2:?usage: run_doc_references.sh <lib dir> <bin dir>}"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"          # toolchain/tests/doc
REPO="$(cd "$HERE/../../.." && pwd)"
REFS="$HERE/references"
# The physical path: koloq-doc prints the directory it wrote to resolved (/private/var under
# macOS), and it is replaced by <OUT> in the records.
WORK="$(cd "$(mktemp -d "${TMPDIR:-/tmp}/nxdocref.XXXXXX")" && pwd -P)"
trap 'rm -rf "$WORK"' EXIT
source "$REPO/toolchain/tests/lib/common.sh"
KQVM="${KOLOQ_C_VM:-$REPO/vm/bin/kqvm}"
DOC="toolchain/tests/doc"

for p in dump_comments dump_ir dump_verify dump_zip commonmark; do
    kqx="$(kq_build_program "$HERE/$p.kq" "$LIB" "$WORK")" || { echo "cannot build $p"; exit 1; }
    printf -v "KQX_$p" '%s' "$kqx"
done

sha256_of() {
    # Without the ` *` of a binary read, sha256sum's default under Windows.
    if command -v sha256sum >/dev/null 2>&1; then sha256sum "$@" | sed 's/ \*/  /'; else shasum -a 256 "$@"; fi
}

cd "$REPO" || exit 1
NOW="$WORK/now"
mkdir -p "$NOW/extract" "$NOW/sites" "$NOW/archive"

# --- extract --------------------------------------------------------------------------
find "$DOC/samples" "$DOC/sites" "$DOC/corpus" -name '*.kq' | LC_ALL=C sort >"$WORK/files"
while IFS= read -r f; do
    out="$NOW/extract/${f#"$DOC"/}"
    mkdir -p "$(dirname "$out")"
    "$KQVM" --heap-size 1G "$KQX_dump_comments" "$f" >"$out.comment" 2>&1
    "$KQVM" --heap-size 1G "$KQX_dump_ir" "$f" >"$out.ir" 2>&1
    "$KQVM" --heap-size 1G "$KQX_dump_verify" "$f" >"$out.verify" 2>&1
done <"$WORK/files"

# --- sites ----------------------------------------------------------------------------
# One job a line: <name> <format> <koloq-doc build arguments...> (no argument holds a space).
geo="$DOC/sites/geo"
none="--doc-dir $DOC/sites/no-such-dir"
cat >"$WORK/jobs" <<EOF
samples md $DOC/samples --format md --private
signatures md $DOC/samples/signatures.kq --format md --name signatures
shapes md $geo/shapes/shapes.kq --format md
geo md $geo --format md --name geo
geo-private md $geo --format md --private --version 2.0
broken md $DOC/sites/broken --format md
samples html $DOC/samples --format html --private $none
signatures html $DOC/samples/signatures.kq --format html --name signatures $none
shapes html $geo/shapes/shapes.kq --format html $none
geo html $geo --format html --name geo $none
geo-private html $geo --format html --private --version 2.0 $none
broken html $DOC/sites/broken --format html $none
geo-full html $geo --format html --name geo --version 1.0 --private --doc-dir $geo/doc --ancestor Root ../index.html --ancestor Parent&<x> ./up.html --link geometry $DOC/sites/linked --link missing /no-such-site --css $DOC/sites/custom.css
geo-no-css html $geo --format html --doc-dir $geo/doc --css $DOC/sites/no-such.css
geo-inline html $geo --format=html --name=geo --doc-dir=$geo/doc --private
geo-begun html $geo --form=html
empty md $DOC/sites/empty --format md
nofiles md $DOC/sites/nofiles --format md
missing md $DOC/sites/no-such-path --format md
bad-format md $geo --format pdf
EOF
while read -r name format args; do
    out="$WORK/out/$format-$name"
    rec="$NOW/sites/$format-$name.txt"
    # shellcheck disable=SC2086
    "$BIN/koloq-doc" build $args -d "$out" >"$WORK/stdout" 2>&1
    status=$?
    {
        echo "koloq-doc build $args"
        echo "status $status"
        # koloq-doc prints the output directory with `\` under Windows.
        sed -e '/^koloq-doc: wrote /s|\\|/|g' "$WORK/stdout" \
            | sed -e "s|$WORK/out/|<OUT>/|g" -e "s|$(kq_native_path "$WORK")/out/|<OUT>/|g"
        echo "-- files"
        if [ -d "$out" ]; then
            (cd "$out" && find . -type f | LC_ALL=C sort | while IFS= read -r g; do sha256_of "$g"; done)
        fi
    } >"$rec"
done <"$WORK/jobs"

# --- archive --------------------------------------------------------------------------
# `koloq-doc markdown` (the toolchain's Markdown archive, read by koloq-mcp): the archive of a small
# repository, archive/ (two parts, a file that is not Markdown, a sub-directory that is not
# packed), read back with compress.ZipReader; and what it refuses.
cat >"$WORK/archive_jobs" <<EOF
ok --repo $DOC/archive
no-root --repo $DOC/no-such-root
no-out --repo $DOC/archive
EOF
while read -r name args; do
    zip="$WORK/archive-$name.zip"
    rm -f "$zip"
    if [ "$name" = no-out ]; then
        # shellcheck disable=SC2086
        "$BIN/koloq-doc" markdown --repo "$DOC/archive" >"$WORK/stdout" 2>&1
    else
        # shellcheck disable=SC2086
        "$BIN/koloq-doc" markdown $args -o "$zip" >"$WORK/stdout" 2>&1
    fi
    status=$?
    {
        echo "koloq-doc markdown $args"
        echo "status $status"
        sed -e '/^koloq-doc: wrote /s|\\|/|g' "$WORK/stdout" \
            | sed -e "s|$WORK/|<OUT>/|g" -e "s|$(kq_native_path "$WORK")/|<OUT>/|g"
        echo "-- entries"
        if [ -f "$zip" ]; then
            "$KQVM" --heap-size 256M "$KQX_dump_zip" "$zip" 2>&1
        fi
    } >"$NOW/archive/$name.txt"
done <"$WORK/archive_jobs"

# --- markdown -------------------------------------------------------------------------
"$KQVM" --heap-size 1G "$KQX_commonmark" "$DOC/markdown/commonmark-spec-0.30.json" >"$WORK/commonmark" 2>&1
markdown_status=$?
cat "$WORK/commonmark"

# --- comparison -----------------------------------------------------------------------
if [ "${UPDATE:-0}" = 1 ]; then
    rm -rf "$REFS"
    cp -R "$NOW" "$REFS"
fi
bad=0
total="$( (cd "$NOW" && find . -type f) | grep -c '')"
while IFS= read -r f; do
    if [ ! -f "$REFS/$f" ]; then
        echo "  new, not frozen yet: references/${f#./}"; bad=$((bad + 1))
    elif ! cmp -s "$NOW/$f" "$REFS/$f"; then
        echo "  DIFFERS: references/${f#./}"; bad=$((bad + 1))
    fi
done < <(cd "$NOW" && find . -type f | LC_ALL=C sort)
while IFS= read -r f; do
    [ -f "$NOW/$f" ] || { echo "  missing: references/${f#./}"; bad=$((bad + 1)); }
done < <(cd "$REFS" 2>/dev/null && find . -type f | LC_ALL=C sort)
echo "== koloq-doc against references/: $((total - bad)) identical of $total, $bad different, new or missing =="
[ "$bad" -eq 0 ] && [ "$markdown_status" -eq 0 ]
