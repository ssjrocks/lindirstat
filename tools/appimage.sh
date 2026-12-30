#!/bin/bash
# Packs the program built in ${BUILD:-build}, with its Qt, as dist/LinDirStat-VERSION-x86_64.AppImage.
# Needs linuxdeploy and its Qt plugin in $LINUXDEPLOY (a folder); GitHub's build fetches them.
set -euo pipefail
umask 022
cd "$(dirname "$0")/.."
B=${BUILD:-build}
: "${LINUXDEPLOY:?folder with linuxdeploy-x86_64.AppImage and linuxdeploy-plugin-qt-x86_64.AppImage}"
version=$(sed -n 's/^project(lindirstat VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
app=$PWD/$B/AppDir
rm -rf "$app" && mkdir -p dist
DESTDIR=$app cmake --install "$B" --prefix /usr --strip >/dev/null
install -Dm644 LICENSE "$app/usr/share/doc/lindirstat/copyright"
export PATH=$LINUXDEPLOY:$PATH APPIMAGE_EXTRACT_AND_RUN=1 QMAKE=${QMAKE:-/usr/bin/qmake6} NO_STRIP=1
export EXTRA_QT_MODULES=svg EXTRA_PLATFORM_PLUGINS="libqoffscreen.so;libqwayland-egl.so;libqwayland-generic.so"
export LDAI_OUTPUT="dist/LinDirStat-$version-x86_64.AppImage" OUTPUT="dist/LinDirStat-$version-x86_64.AppImage"
linuxdeploy-x86_64.AppImage --appdir "$app" --desktop-file "$app/usr/share/applications/lindirstat.desktop" --plugin qt --output appimage
