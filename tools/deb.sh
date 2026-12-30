#!/bin/bash
# Packs the program built in ${BUILD:-build} as dist/lindirstat_VERSION_amd64.deb. It uses the system's Qt.
set -euo pipefail
umask 022
cd "$(dirname "$0")/.."
B=${BUILD:-build}
version=$(sed -n 's/^project(lindirstat VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
root=$PWD/$B/deb
rm -rf "$root" && mkdir -p "$root/DEBIAN" dist
DESTDIR=$root cmake --install "$B" --prefix /usr --strip >/dev/null
install -Dm644 LICENSE "$root/usr/share/doc/lindirstat/copyright"
install -Dm644 README.md "$root/usr/share/doc/lindirstat/README.md"
# dpkg-shlibdeps wants a source package around it; an empty one will do.
work=$(mktemp -d); trap 'rm -r "$work"' EXIT
mkdir "$work/debian" && printf 'Source: lindirstat\n\nPackage: lindirstat\nArchitecture: any\n' >"$work/debian/control"
needs=$(cd "$work" && dpkg-shlibdeps -O "$root/usr/bin/lindirstat" 2>/dev/null | sed -n 's/^shlibs:Depends=//p')
[ -n "$needs" ] || { echo "no dependencies found" >&2; exit 1; }
# Qt's packages carry "t64" in some releases and not in others.
needs=$(sed -E 's/(libqt6[a-z]+6)t64( \([^)]*\))?/\1t64\2 | \1\2/g' <<<"$needs")
cat >"$root/DEBIAN/control" <<C
Package: lindirstat
Version: $version
Section: utils
Priority: optional
Architecture: amd64
Depends: $needs, libqt6svg6, qt6-svg-plugins | libqt6svg6 (<< 6.6)
Recommends: qt6-wayland, pkexec | policykit-1
Suggests: btrfs-progs
Maintainer: ssjrocks <70337439+ssjrocks@users.noreply.github.com>
Homepage: https://github.com/ssjrocks/lindirstat
Installed-Size: $(du -sk "$root/usr" | cut -f1)
Description: disk usage viewer with treemap and clean-up tools
 Shows which folders and files take the room on a disk: as a sorted tree, a
 list of file types and a treemap, all linked with each other. Finds
 duplicates and large files, and helps to clear them. Also works from the
 command line.
C
fakeroot dpkg-deb --build -Zxz "$root" "dist/lindirstat_${version}_amd64.deb"
