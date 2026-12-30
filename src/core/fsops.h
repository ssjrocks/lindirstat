// Changes on the disk. Everything here works without a window; the interface asks first.
#pragma once
#include "tree.h"
#include <QString>
#include <QStringList>
#include <atomic>
#include <functional>

namespace fsops {
struct Result {
    int done = 0;
    int64_t bytes = 0; // room freed
    QStringList problems;
    bool ok() const { return problems.isEmpty(); }
};
using Step = std::function<void(const QByteArray &path)>; // called before each item

// What was scanned at a path, so that an operation doesn't hit something else that has taken its place since.
struct Target {
    QByteArray path;
    uint64_t ino = 0;
    uint32_t dev = 0;
    bool folder = false;
    std::vector<QByteArray> known; // for folders: the paths below it that the scan found, sorted
};
Target target(const Node *n, bool withContent);

// System folders and the home folder itself: never deleted as a whole.
bool isProtected(const QByteArray &path);
// False with a reason if something else is at the path now.
bool unchanged(const Target &t, QString *why);

Result trash(const std::vector<Target> &items, const std::atomic<bool> &stop, const Step &step);
// Deletes for good. Leaves files that weren't in the scan (created since) where they are, and says so. Never follows
// links and never crosses into another file system.
Result erase(const std::vector<Target> &items, bool contentOnly, const std::atomic<bool> &stop, const Step &step);
// Moves items into a folder, copying when it's on another disk.
Result move(const std::vector<Target> &items, const QByteArray &to, const std::atomic<bool> &stop, const Step &step);
// Removes folders that hold nothing but empty folders.
Result removeEmptyFolders(const QByteArray &folder, const std::atomic<bool> &stop, const Step &step);
// Sets each folder's date to the newest date inside it.
Result datesFromContent(const QByteArray &folder, const std::atomic<bool> &stop, const Step &step);
// Gives back the room taken by blocks of zeros.
Result punchZeros(const std::vector<QByteArray> &files, const std::atomic<bool> &stop, const Step &step);
// Replaces copies by hard links to the first file, after comparing every byte.
Result hardLink(const std::vector<QByteArray> &same, const std::atomic<bool> &stop, const Step &step);
// Lets copies share their blocks (btrfs, xfs, bcachefs). The kernel compares the content itself.
Result shareBlocks(const std::vector<QByteArray> &same, const std::atomic<bool> &stop, const Step &step);
bool canShareBlocks(const QByteArray &path);
// Turns on btrfs / f2fs compression for items and rewrites what is there (btrfs).
bool canCompress(const QByteArray &path);

struct Trash {
    QByteArray folder;
    int64_t bytes = 0;
    uint64_t items = 0;
};
std::vector<Trash> trashes();
Result emptyTrash(const std::atomic<bool> &stop, const Step &step);
} // namespace fsops
