#!/bin/sh

# Page-tree oracle: compare ypdf-page-dump's per-page geometry (page count,
# MediaBox, CropBox, Rotate) against pdfinfo -box across a corpus, and report
# any /Contents decode failures.
#
# Self-locating: prefers ../xpdf/build/xpdf/pdfinfo, falling back to pdfinfo on
# PATH.  Matches xparser-oracle.sh and xstream-oracle.sh conventions.
#
#   tools/xpage-oracle.sh [corpus-dir-or-file ...]
#
# Env overrides: PDFINFO, YPDFPAGEDUMP.

ypdf_root=$(cd "$(dirname "$0")/.." && pwd)
xpdf_root=$(cd "$ypdf_root/../xpdf" 2>/dev/null && pwd || true)

if [ -n "$PDFINFO" ]; then
    pdfinfo_bin=$PDFINFO
elif [ -n "$xpdf_root" ] && [ -x "$xpdf_root/build/xpdf/pdfinfo" ]; then
    pdfinfo_bin=$xpdf_root/build/xpdf/pdfinfo
else
    pdfinfo_bin=$(command -v pdfinfo 2>/dev/null || true)
fi

ydump=${YPDFPAGEDUMP:-$ypdf_root/build/tools/ypdf-page-dump}

[ -x "$pdfinfo_bin" ] || { echo "missing/not-executable pdfinfo: $pdfinfo_bin" >&2; exit 1; }
[ -x "$ydump" ]       || { echo "missing/not-executable: $ydump" >&2; exit 1; }

###### Normalize pdfinfo -box output to "<page> media:... crop:... rot:..."

norm_pdfinfo() {
    timeout 30 "$pdfinfo_bin" -f 1 -l 99999 -box "$1" 2>/dev/null | awk '
        /^Pages:/ { pages = $2 + 0 }
        /^Page[[:space:]]+[0-9]+[[:space:]]+rot:/ {
            rot[$2 + 0] = $4 + 0
        }
        /^Page[[:space:]]+[0-9]+[[:space:]]+MediaBox:/ {
            p = $2 + 0
            media[p] = sprintf("%.2f,%.2f,%.2f,%.2f", $4+0, $5+0, $6+0, $7+0)
        }
        /^Page[[:space:]]+[0-9]+[[:space:]]+CropBox:/ {
            p = $2 + 0
            crop[p] = sprintf("%.2f,%.2f,%.2f,%.2f", $4+0, $5+0, $6+0, $7+0)
        }
        END {
            for (i = 1; i <= pages; ++i) {
                m = (i in media) ? media[i] : "-"
                c = (i in crop)  ? crop[i]  : m
                r = (i in rot)   ? rot[i]   : 0
                printf "%d media:%s crop:%s rot:%d\n", i, m, c, r
            }
        }
    '
}

norm_ypdf() {
    awk '{ printf "%s %s %s %s\n", $1, $4, $5, $6 }'
}

###### Collect target PDFs

tmp_files=$(mktemp)
tmp_diffs=$(mktemp)
trap 'rm -f "$tmp_files" "$tmp_diffs"' EXIT

if [ $# -gt 0 ]; then
    for arg in "$@"; do
        if [ -f "$arg" ]; then
            printf '%s\n' "$arg" >> "$tmp_files"
        elif [ -d "$arg" ]; then
            for f in "$arg"/*.pdf; do
                [ -e "$f" ] && printf '%s\n' "$f" >> "$tmp_files"
            done
        fi
    done
else
    c="$xpdf_root/tests/corpus"
    for d in "$c/mupdf-tests/pdf" "$c/xpdf-corpus/solid" "$c/xpdf-corpus/malformed"; do
        [ -d "$d" ] || continue
        for f in "$d"/*.pdf; do
            [ -e "$f" ] && printf '%s\n' "$f" >> "$tmp_files"
        done
    done
fi

###### Run comparison

n=0
same=0
diff=0
fail=0
cerr=0

while IFS= read -r f; do
    xo=$(norm_pdfinfo "$f")
    [ -z "$xo" ] && continue
    n=$((n + 1))

    yraw=$(timeout 30 "$ydump" "$f" 2>/dev/null)
    if [ -z "$yraw" ]; then
        fail=$((fail + 1))
        printf '    %-50s ypdf:no-pages\n' "$(basename "$f")" >> "$tmp_diffs"
        continue
    fi

    case "$yraw" in
        *contents:err*)
            cerr=$((cerr + 1))
            ;;
    esac

    yo=$(printf '%s\n' "$yraw" | norm_ypdf)
    if [ "$yo" = "$xo" ]; then
        same=$((same + 1))
    else
        diff=$((diff + 1))
        printf '    %-50s differ\n' "$(basename "$f")" >> "$tmp_diffs"
    fi
done < "$tmp_files"

pct=""
if [ "$((same + diff))" -gt 0 ]; then
    pct=$(printf ' (%d%% of %d both-walked)' "$((same * 100 / (same + diff)))" "$((same + diff))")
fi

echo
echo "reference: $pdfinfo_bin -- checked $n PDF(s) with pages"
echo "  ypdf: identical=$same differ=$diff no-pages=$fail contents-err=$cerr$pct"
if [ -s "$tmp_diffs" ]; then
    echo "files with disagreements:"
    sort -u "$tmp_diffs"
fi
