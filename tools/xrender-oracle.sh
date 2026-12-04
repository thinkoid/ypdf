#!/bin/sh

# Layer 5 visual oracle: render page 1 of each corpus PDF with both pdftoppm
# (xpdf reference, or system pdftoppm fallback) and ypdf-render, then score
# pixel similarity with ypdf-imgcmp (8x8-block luminance SSIM + RGB MAE).
#
#   tools/xrender-oracle.sh [corpus-dir-or-file ...]
#
# Env overrides: PDFTOPPM, YPDFRENDER, YPDFIMGCMP, DPI (default 72).

ypdf_root=$(cd "$(dirname "$0")/.." && pwd)
xpdf_root=$(cd "$ypdf_root/../xpdf" 2>/dev/null && pwd || true)

if [ -n "$PDFTOPPM" ]; then
    pdftoppm_bin=$PDFTOPPM
elif [ -n "$xpdf_root" ] && [ -x "$xpdf_root/build/xpdf/pdftoppm" ]; then
    pdftoppm_bin=$xpdf_root/build/xpdf/pdftoppm
else
    pdftoppm_bin=$(command -v pdftoppm 2>/dev/null || true)
fi

yrender=${YPDFRENDER:-$ypdf_root/build/render/ypdf-render}
yimgcmp=${YPDFIMGCMP:-$ypdf_root/build/render/ypdf-imgcmp}
dpi=${DPI:-72}

[ -x "$pdftoppm_bin" ] || { echo "missing/not-executable pdftoppm: $pdftoppm_bin" >&2; exit 1; }
[ -x "$yrender" ]      || { echo "missing/not-executable: $yrender" >&2; exit 1; }
[ -x "$yimgcmp" ]      || { echo "missing/not-executable: $yimgcmp" >&2; exit 1; }

###### Collect target PDFs

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

files="$work/files.txt"
scores="$work/scores.txt"
: > "$files"
: > "$scores"

if [ $# -gt 0 ]; then
    for arg in "$@"; do
        if [ -f "$arg" ]; then
            printf '%s\n' "$arg" >> "$files"
        elif [ -d "$arg" ]; then
            for f in "$arg"/*.pdf; do
                [ -e "$f" ] && printf '%s\n' "$f" >> "$files"
            done
        fi
    done
else
    c="$xpdf_root/tests/corpus"
    for d in "$c/xpdf-corpus/solid"; do
        [ -d "$d" ] || continue
        for f in "$d"/*.pdf; do
            [ -e "$f" ] && printf '%s\n' "$f" >> "$files"
        done
    done
fi

###### Render and compare page 1

n=0
fail=0

while IFS= read -r f; do
    rm -f "$work"/ref-*.png "$work/cand.png"

    timeout 30 "$pdftoppm_bin" -png -cropbox -r "$dpi" -f 1 -l 1 "$f" "$work/ref" 2>/dev/null
    ref_png=""
    for p in "$work"/ref-*.png; do
        [ -e "$p" ] && { ref_png=$p; break; }
    done
    [ -n "$ref_png" ] || continue

    n=$((n + 1))

    if ! timeout 30 "$yrender" --dpi "$dpi" --page 1 "$f" "$work/cand.png" 2>/dev/null || [ ! -s "$work/cand.png" ]; then
        fail=$((fail + 1))
        printf '0.0000 1.0000 render-fail %s\n' "$(basename "$f")" >> "$scores"
        continue
    fi

    res=$("$yimgcmp" "$ref_png" "$work/cand.png" 2>/dev/null)
    ssim=$(printf '%s\n' "$res" | awk '{ for (i=1;i<=NF;++i) if ($i ~ /^ssim=/) { sub(/^ssim=/,"",$i); print $i } }')
    mae=$(printf '%s\n' "$res"  | awk '{ for (i=1;i<=NF;++i) if ($i ~ /^mae=/)  { sub(/^mae=/,"",$i);  print $i } }')
    dims=$(printf '%s\n' "$res" | awk '{ for (i=1;i<=NF;++i) if ($i ~ /^dims=/) { sub(/^dims=/,"",$i); print $i } }')

    printf '%s %s %s %s\n' "$ssim" "$mae" "$dims" "$(basename "$f")" >> "$scores"
done < "$files"

###### Summarize

echo
echo "reference: $pdftoppm_bin (dpi=$dpi, page 1) -- checked $n PDF(s)"
awk -v fail="$fail" '
    {
        s = $1 + 0
        m = $2 + 0
        if ($3 == "render-fail") next
        ok++
        sum_s += s
        sum_m += m
        if (s >= 0.99) hi++
        else if (s >= 0.95) mid++
        else lo++
    }
    END {
        mean_s = ok ? sum_s / ok : 0
        mean_m = ok ? sum_m / ok : 0
        printf "  ypdf-render: ok=%d fail=%d  mean-ssim=%.4f mean-mae=%.4f\n", ok, fail, mean_s, mean_m
        printf "  buckets:     >=0.99:%d  0.95..0.99:%d  <0.95:%d\n", hi+0, mid+0, lo+0
    }
' "$scores"

if [ -s "$scores" ]; then
    echo "lowest SSIM (up to 20):"
    sort -n "$scores" | head -n 20 | awk '{ printf "    ssim=%-6s mae=%-6s %-18s %s\n", $1, $2, $3, $4 }'
fi
