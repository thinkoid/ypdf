#!/usr/bin/env bash

# Cross-parser oracle: diff the canonical object dumps of the family's linear
# parsers -- ypdf (recursive descent) and pdfalo (Bison LALR) -- against xpdf's
# pdfobjdump over a shared corpus.  xpdf is the reference; each parser is scored
# by how often its dump matches.  Streams are compared dict-only -- a linear
# parser can't honour an indirect /Length, so the "stream N fnv1a:.." line is
# masked on every side.
#
# References xpdf's checkout (the corpus is pinned there -- single source,
# nothing duplicated into ypdf).  Self-locating: assumes xpdf and pdfalo are
# siblings of the ypdf repo.  pdfalo is optional: if its dumper isn't built the
# oracle runs ypdf-vs-xpdf as before.
#
#   tools/xparser-oracle.sh [corpus-dir ...]
#
# Env overrides: PDFOBJDUMP, YPDFDUMP, PDFALODUMP (paths to the three tools).

ypdf_root=$(cd "$(dirname "$0")/.." && pwd)
xpdf_root=$(cd "$ypdf_root/../xpdf" 2>/dev/null && pwd || true)
pdfalo_root=$(cd "$ypdf_root/../pdfalo" 2>/dev/null && pwd || true)

pdfobjdump=${PDFOBJDUMP:-$xpdf_root/build/tools/pdfobjdump}
ypdfdump=${YPDFDUMP:-$ypdf_root/builddir/tools/ypdf-dump}
pdfalodump=${PDFALODUMP:-$pdfalo_root/build/tools/pdfalo-dump}

if [ $# -gt 0 ]; then
    dirs=("$@")
else
    c=$xpdf_root/tests/corpus
    dirs=("$c/mupdf-tests/pdf" "$c/xpdf-corpus/solid" "$c/xpdf-corpus/malformed")
fi

for t in "$pdfobjdump" "$ypdfdump"; do
    [ -x "$t" ] || { echo "missing/not-executable: $t" >&2; exit 1; }
done

have_pdfalo=0
[ -x "$pdfalodump" ] && have_pdfalo=1

mask='s/stream [0-9]+ fnv1a:[0-9a-f]+/stream/'
n=0
y_same=0; y_diff=0; y_fail=0
p_same=0; p_diff=0; p_fail=0
yp_same=0; yp_diff=0   # agreement between the two linear parsers
ydifflist=$(mktemp); pdifflist=$(mktemp)
trap 'rm -f "$ydifflist" "$pdifflist"' EXIT

for d in "${dirs[@]}"; do
    [ -d "$d" ] || continue
    for f in "$d"/*.pdf; do
        [ -e "$f" ] || continue

        xo=$(timeout 30 "$pdfobjdump" "$f" 2>/dev/null | sed -E "$mask")
        [ -z "$xo" ] && continue          # xpdf is the reference; skip what it can't parse
        n=$((n + 1))

        yo=$(timeout 30 "$ypdfdump" "$f" 2>/dev/null | sed -E "$mask")
        if [ -z "$yo" ]; then
            y_fail=$((y_fail + 1))
        elif [ "$yo" = "$xo" ]; then
            y_same=$((y_same + 1))
        else
            y_diff=$((y_diff + 1)); basename "$f" >> "$ydifflist"
        fi

        if [ "$have_pdfalo" -eq 1 ]; then
            po=$(timeout 30 "$pdfalodump" "$f" 2>/dev/null | sed -E "$mask")
            if [ -z "$po" ]; then
                p_fail=$((p_fail + 1))
            elif [ "$po" = "$xo" ]; then
                p_same=$((p_same + 1))
            else
                p_diff=$((p_diff + 1)); basename "$f" >> "$pdifflist"
            fi

            if [ -n "$yo" ] && [ -n "$po" ]; then
                if [ "$yo" = "$po" ]; then yp_same=$((yp_same + 1)); else yp_diff=$((yp_diff + 1)); fi
            fi
        fi
    done
done

agree() { [ "$2" -gt 0 ] && printf ' (%d%% of %d both-parsed)' "$(( $1 * 100 / $2 ))" "$2"; }

echo
echo "reference: xpdf pdfobjdump -- checked $n PDF(s) it parses"
echo "  ypdf  : identical=$y_same differ=$y_diff no-parse=$y_fail$(agree "$y_same" "$((y_same + y_diff))")"
if [ "$have_pdfalo" -eq 1 ]; then
    echo "  pdfalo: identical=$p_same differ=$p_diff no-parse=$p_fail$(agree "$p_same" "$((p_same + p_diff))")"
    echo "  ypdf vs pdfalo: identical=$yp_same differ=$yp_diff$(agree "$yp_same" "$((yp_same + yp_diff))")"
else
    echo "  pdfalo: not built (set PDFALODUMP or build ../pdfalo) -- skipped"
fi

echo "differing (expected non-bugs: object streams / incremental updates / null-drop):"
if [ -s "$ydifflist" ]; then
    echo "  ypdf:";   sort -u "$ydifflist" | sed 's/^/    /'
fi
if [ "$have_pdfalo" -eq 1 ] && [ -s "$pdifflist" ]; then
    echo "  pdfalo:"; sort -u "$pdifflist" | sed 's/^/    /'
fi
