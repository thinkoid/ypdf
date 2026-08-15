#!/bin/sh
#
# Compile every demo stage the way a stranger would -- against an installed
# ypdf, through pkg-config, outside the build tree -- run each one, and check
# that the last stage is the shipped example byte for byte.
#
#     doc/demo/steps/check.sh [build-dir]
#
# The install is staged in a temporary directory, so this needs no root and
# touches nothing outside it.
#

set -e

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
build=${1:-$root/build}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

meson install -C "$build" --destdir "$work/prefix" >/dev/null

prefix=$work/prefix/usr/local

# The staged .pc files still say /usr/local.  Rewrite ypdf's own -- and only
# ypdf's -- so the system packages it Requires keep resolving to the system.
sed -i "s|^prefix=.*|prefix=$prefix|" \
    "$prefix/lib/pkgconfig/ypdf.pc" "$prefix/lib/pkgconfig/ccittfax.pc"

PKG_CONFIG_PATH=$prefix/lib/pkgconfig
export PKG_CONFIG_PATH

for src in "$here"/[0-9]*.cc; do
    stage=$(basename "$src" .cc)

    echo "=== $stage"

    c++ -std=c++20 "$src" $(pkg-config --cflags --libs ypdf) -o "$work/$stage"
    "$work/$stage" "$here/../sample.pdf"
done

echo "=== the last stage is the example"
cmp "$here/05-objects.cc" "$root/examples/objects.cc"
