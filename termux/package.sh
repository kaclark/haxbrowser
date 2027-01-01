# SPDX-License-Identifier: GPL-3.0-or-later
set -eu
cd "$(dirname "$0")/.."
: "${PREFIX:?Run this script in Termux}"
case "$PREFIX" in
    /*) ;;
    *) echo "Expected an absolute Termux PREFIX" >&2; exit 1 ;;
esac

mkdir -p build
stage=$(mktemp -d "$PWD/build/termux.XXXXXXXX")
trap 'rm -rf "$stage"' EXIT
make -j"${JOBS:-2}" BACKEND=gtk PREFIX="$PREFIX" DESTDIR="$stage" install
version=$("$stage$PREFIX/bin/haxbrowser" --version)
version=${version#Haxbrowser }
arch=$(dpkg --print-architecture)
install -Dm644 LICENSE "$stage$PREFIX/share/doc/haxbrowser/copyright"
mkdir -m755 "$stage/DEBIAN"
cat > "$stage/DEBIAN/control" <<CONTROL
Package: haxbrowser
Version: $version
Architecture: $arch
Maintainer: Haxbrowser contributors
Depends: glib, gtk3, json-glib, libsecret, libsqlite, libsoup3, webkit2gtk-4.1
Suggests: gnome-keyring
Description: Keyboard-driven WebKitGTK browser with CLI and MCP clients
CONTROL
dpkg-deb --root-owner-group --build "$stage" "build/haxbrowser_${version}_${arch}.deb"
