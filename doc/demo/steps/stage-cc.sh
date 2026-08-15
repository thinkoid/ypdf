#!/bin/sh
#
# Compile one stage for the animation, against an installed ypdf through
# pkg-config, exactly as the session claims on screen.
#
#     doc/demo/steps/stage-cc.sh 03-enumerate.cc
#
# The staged install is cached under build/, because generating the animation
# compiles every stage and a fresh install each time would dominate the run.
# check.sh is the one that insists on a pristine install; this is its fast,
# repeatable cousin.
#

set -e

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)

destdir=$root/build/demo-prefix
prefix=$destdir/usr/local

if [ ! -f "$prefix/lib/pkgconfig/ypdf.pc" ]; then
    meson install -C "$root/build" --destdir "$destdir" >/dev/null
    sed -i "s|^prefix=.*|prefix=$prefix|" \
        "$prefix/lib/pkgconfig/ypdf.pc" "$prefix/lib/pkgconfig/ccittfax.pc"
fi

PKG_CONFIG_PATH=$prefix/lib/pkgconfig
export PKG_CONFIG_PATH

exec c++ -std=c++20 "$here/$1" $(pkg-config --cflags --libs ypdf) \
     -o "$root/build/demo-objects"
