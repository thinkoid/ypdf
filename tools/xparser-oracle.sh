#!/usr/bin/env bash

# Cross-parser oracle for ypdf: diff ypdf-dump's canonical object dump against
# xpdf's pdfobjdump over a shared corpus.  Streams are compared dict-only -- the
# linear sweep can't honour an indirect /Length, so the "stream N fnv1a:.." line
# is masked on both sides.
#
# References xpdf's checkout (the corpus is pinned there -- single source,
# nothing duplicated into ypdf).  Self-locating: assumes xpdf is a sibling of
# the ypdf repo.
#
#   tools/xparser-oracle.sh [corpus-dir ...]
#
# Env overrides: PDFOBJDUMP, YPDFDUMP (paths to the two tools).

ypdf_root=$(cd "$(dirname "$0")/.." && pwd)
xpdf_root=$(cd "$ypdf_root/../xpdf" 2>/dev/null && pwd || true)

pdfobjdump=${PDFOBJDUMP:-$xpdf_root/build/tools/pdfobjdump}
ypdfdump=${YPDFDUMP:-$ypdf_root/builddir/tools/ypdf-dump}

if [ $# -gt 0 ]; then
    dirs=("$@")
else
    c=$xpdf_root/tests/corpus
    dirs=("$c/mupdf-tests/pdf" "$c/xpdf-corpus/solid" "$c/xpdf-corpus/malformed")
fi

for t in "$pdfobjdump" "$ypdfdump"; do
    [ -x "$t" ] || { echo "missing/not-executable: $t" >&2; exit 1; }
done

mask='s/stream [0-9]+ fnv1a:[0-9a-f]+/stream/'
same=0; diff=0; yfail=0; n=0
difflist=$(mktemp); trap 'rm -f "$difflist"' EXIT

for d in "${dirs[@]}"; do
    [ -d "$d" ] || continue
    for f in "$d"/*.pdf; do
        [ -e "$f" ] || continue
        n=$((n + 1))
        yo=$(timeout 30 "$ypdfdump" "$f" 2>/dev/null | sed -E "$mask")
        [ -z "$yo" ] && { yfail=$((yfail + 1)); continue; } # ypdf didn't parse
        xo=$(timeout 30 "$pdfobjdump" "$f" 2>/dev/null | sed -E "$mask")
        [ -z "$xo" ] && continue                            # xpdf didn't parse
        if [ "$xo" = "$yo" ]; then
            same=$((same + 1))
        else
            diff=$((diff + 1)); basename "$f" >> "$difflist"
        fi
    done
done

echo
echo "checked $n PDF(s): identical=$same differ=$diff ypdf-no-parse=$yfail"
both=$((same + diff))
[ "$both" -gt 0 ] && echo "structural agreement: $((same * 100 / both))% of $both both-parsed"
if [ "$diff" -gt 0 ]; then
    echo "differing (expected non-bugs: object streams / incremental updates / null-drop):"
    sed 's/^/  /' "$difflist"
fi
