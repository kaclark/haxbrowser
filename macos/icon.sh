#!/bin/sh
set -eu
dir=build/Haxbrowser.iconset
mkdir -p "$dir"
for n in 16 32 128 256 512; do
    rsvg-convert -w "$n" -o "$dir/icon_${n}x$n.png" assets/haxbrowser.svg
    rsvg-convert -w "$((2*n))" -o "$dir/icon_${n}x$n@2x.png" assets/haxbrowser.svg
done
iconutil -c icns "$dir" -o "$1"
