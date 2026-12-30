#!/bin/sh
# Builds the tests and runs them side by side. "tools/test.sh shots" also saves pictures of the window in build/shots.
cd "$(dirname "$0")/.." || exit 1
B=${BUILD:-build}
[ -d "$B" ] || cmake -S . -B "$B" -G Ninja $CMAKE_ARGS >/dev/null
cmake --build "$B" >"$B/build.log" 2>&1 || { grep -E 'error|undefined' "$B/build.log" | sort -u | head -40; exit 1; }
grep warning: "$B/build.log" | sort -u
run() { # name, command...
    log=$B/test-$1.log; shift
    ( "$@" >"$log" 2>&1; echo "exit $?" >>"$log" ) &
}
rm -f "$B"/test-*.log
run core "$B/coretest"
if [ "$1" = shots ]; then
    SHOTS=$PWD/$B/shots run pictures "$B/uitest" pictures
    SHOTS=$PWD/$B/shots run settings "$B/uitest" settingsPages
fi
run layouts "$B/uitest" splits curves settingsPages
run busy "$B/uitest" scanWhileScanning closeWhileScanning
run window "$B/uitest" $("$B/uitest" -functions | sed 's/()//' | grep -vE '^(splits|curves|settingsPages|scanWhileScanning|closeWhileScanning|pictures|large)$')
wait
grep -hE -A6 '^FAIL|^QFATAL|signal|ERROR|runtime error|Dialog:' "$B"/test-*.log | head -80
grep -H '^Totals' "$B"/test-*.log
! grep -q '^exit [1-9]' "$B"/test-*.log
