#!/usr/bin/env bash

# Decode oracle: diff the DECODED-stream digests of ypdf against xpdf's
# pdfstreamdump over a shared corpus.  Each tool walks the xref and, for every
# in-use stream with a fully lossless filter chain, emits
#
#   <num> <gen> <decoded-len> fnv1a:<hash>
#
# xpdf is the reference; ypdf is scored by how often its decoded digest is
# byte-identical.  Lossy image codecs (DCTDecode/JPXDecode) are skipped by both
# sides (not bit-identical across decoders -- those belong to an SSIM oracle).
#
# This is the filter-level counterpart to xparser-oracle.sh, which compares the
# parsed object structure with stream bytes masked.  References xpdf's checkout
# (the corpus is pinned there); self-locating, assumes xpdf is a sibling of ypdf.
#
#   tools/xstream-oracle.sh [corpus-dir ...]
#
# Env overrides: PDFSTREAMDUMP, YPDFSTREAMDUMP (paths to the two tools).

ypdf_root=$(cd "$(dirname "$0")/.." && pwd)
xpdf_root=$(cd "$ypdf_root/../xpdf" 2>/dev/null && pwd || true)

xdump=${PDFSTREAMDUMP:-$xpdf_root/build/tools/pdfstreamdump}
ydump=${YPDFSTREAMDUMP:-$ypdf_root/builddir/tools/ypdf-stream-dump}

if [ $# -gt 0 ]; then
    dirs=("$@")
else
    c=$xpdf_root/tests/corpus
    dirs=("$c/mupdf-tests/pdf" "$c/xpdf-corpus/solid" "$c/xpdf-corpus/malformed")
fi

for t in "$xdump" "$ydump"; do
    [ -x "$t" ] || { echo "missing/not-executable: $t" >&2; exit 1; }
done

files=0           # files xpdf decoded at least one stream from
n=0               # reference streams (xpdf-emitted)
ident=0           # identical digests
diff=0            # same key, different digest (filter disagreement)
miss=0            # key xpdf has but ypdf does not (ypdf couldn't decode)
difflist=$(mktemp)
trap 'rm -f "$difflist" "$xo" "$yo"' EXIT
xo=$(mktemp); yo=$(mktemp)

for d in "${dirs[@]}"; do
    [ -d "$d" ] || continue
    for f in "$d"/*.pdf; do
        [ -e "$f" ] || continue

        timeout 60 "$xdump" "$f" 2>/dev/null | sort > "$xo"
        [ -s "$xo" ] || continue     # xpdf is the reference; skip what it yields nothing for
        timeout 60 "$ydump" "$f" 2>/dev/null | sort > "$yo"

        files=$((files + 1))
        nx=$(wc -l < "$xo"); n=$((n + nx))

        fi=$(comm -12 "$xo" "$yo" | wc -l)   # identical full lines
        ident=$((ident + fi))

        # Classify each xpdf line missing an identical ypdf line: same key
        # (num gen) present -> digest disagreement, else ypdf-missing.
        fdiff=0; fmiss=0
        while read -r num gen rest; do
            grep -q "^$num $gen " "$yo" && fdiff=$((fdiff + 1)) || fmiss=$((fmiss + 1))
        done < <(comm -23 "$xo" "$yo")
        diff=$((diff + fdiff)); miss=$((miss + fmiss))

        [ $((fdiff + fmiss)) -gt 0 ] &&
            printf '    %-50s ident=%d diff=%d miss=%d\n' \
                   "$(basename "$f")" "$fi" "$fdiff" "$fmiss" >> "$difflist"
    done
done

pct() { [ "$2" -gt 0 ] && printf ' (%d%%)' "$(( $1 * 100 / $2 ))"; }

echo
echo "reference: xpdf pdfstreamdump -- $n decoded stream(s) across $files file(s)"
echo "  ypdf: identical=$ident$(pct "$ident" "$n") digest-diff=$diff missing=$miss"
if [ -s "$difflist" ]; then
    echo "files with disagreements (diff = filter bug; miss = ypdf couldn't decode):"
    sort "$difflist"
fi
