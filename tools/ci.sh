#!/bin/sh
# Waits for GitHub's build of the newest commit (or of tag $1) and says how it went.
cd "$(dirname "$0")/.." || exit 1
repo=ssjrocks/lindirstat what=${1:-main}
sha=$(git rev-parse "$what^{commit}")
for i in $(seq 60); do
    set -- $(gh run list -R $repo -b "$what" -L 5 --json databaseId,headSha,status,conclusion -q ".[] | select(.headSha == \"$sha\") | \"\(.databaseId) \(.status) \(.conclusion)\"" | head -1)
    [ "$2" = completed ] && break
    sleep 8
done
echo "$what: run $1 $2 $3"
[ "$3" = success ] && exit 0
gh run view "$1" -R $repo --log-failed | sed 's/^.*Z //' | grep -E 'error|FAIL|Loc:|undefined|Error|E: ' | sort -u | head -40
exit 1
