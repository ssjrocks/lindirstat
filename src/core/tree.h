// The scanned tree. Nodes, names and folder records live in arenas that are freed all at once with the tree, so a
// Node pointer stays readable until then, even after the item was removed (NodeFlag::Gone).
//
// Only one thread (the GUI's, or main() on the command line) changes a tree. Scanner threads create new nodes in
// arenas of their own and hand them over in batches; from existing nodes they read only `parent` and `name`, which
// never change.
#pragma once
#include <QByteArray>
#include <QString>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

enum class Kind : uint8_t { Places, Root, Dir, File, Link, Special, Group, Free, Unknown };

enum NodeFlag : uint16_t {
    ReadError = 1,    // the folder couldn't be read (completely)
    NotEntered = 2,   // a mount point of another file system, left out on purpose
    LinkCopy = 4,     // another name of a file already counted elsewhere: adds nothing to the totals
    Unfinished = 8,   // the scan was stopped before this folder was read
    Gone = 16,        // removed from the tree
    Sparse = 32,      // takes less room than its size says
    MountPoint = 64,
};

struct Node;

struct DirInfo {
    std::vector<Node *> children;
    std::vector<Node *> bySize; // children that take room, largest first; made on demand by Tree::largestFirst
    uint64_t files = 0;         // in the whole subtree
    uint64_t dirs = 0;
    int64_t ownTime = 0;  // the folder's own date; Node::time is the newest in the subtree
    uint32_t pending = 0; // folders of the subtree still to be read, itself included
    uint32_t errors = 0;  // folders of the subtree that couldn't be read
    int8_t bySizeBasis = -1;
};

struct Node {
    Node *parent = nullptr;
    DirInfo *dir = nullptr; // containers only
    const char *name = "";
    int64_t size = 0;  // apparent size; for containers the subtree's total
    int64_t alloc = 0; // room taken on the disk
    int64_t time = 0;  // last change, seconds since 1970
    uint64_t ino = 0;
    uint32_t dev = 0;
    uint32_t mode = 0;
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint32_t links = 1;
    uint32_t row = 0; // position in the tree view's parent
    uint32_t ext = 0; // index into Tree::extensions()
    uint16_t flags = 0;
    Kind kind = Kind::File;

    bool isContainer() const { return dir != nullptr; }
    bool isFolder() const { return kind == Kind::Dir || kind == Kind::Root; }
    bool isFileLike() const { return kind == Kind::File || kind == Kind::Link || kind == Kind::Special; }
    // Exists on the disk, so actions can work on it.
    bool isReal() const { return isFolder() || isFileLike(); }
    bool has(NodeFlag f) const { return flags & f; }
};

class Arena {
public:
    Node *node();
    DirInfo *dir();
    const char *name(std::string_view s);

private:
    std::vector<std::unique_ptr<Node[]>> nodeBlocks;
    size_t nodesUsed = 0;
    std::deque<DirInfo> dirs;
    std::vector<std::unique_ptr<char[]>> nameBlocks;
    size_t nameUsed = 0, nameSize = 0;
};

// Shared between the tree and its scanner threads: a thread stuck on a dead network drive keeps the memory alive.
class ArenaSet {
public:
    Arena *add();

private:
    std::mutex lock;
    std::vector<std::unique_ptr<Arena>> arenas;
};

// One folder's content, as read by a scanner thread.
struct Batch {
    Node *dir = nullptr;
    std::vector<Node *> children;
    std::vector<Node *> linked; // files with more than one name
    int64_t size = 0, alloc = 0, time = 0;
    uint64_t files = 0, dirs = 0;
    uint32_t toRead = 0; // folders among the children that will get a batch of their own
    int error = 0;       // errno
};

struct Extension {
    QString name; // ".txt", or empty for files without one
    int64_t size = 0, alloc = 0;
    uint64_t files = 0;
};

enum class Basis : int8_t { Disk = 0, Apparent = 1 };

class Tree {
public:
    Tree();
    ~Tree();
    Tree(const Tree &) = delete;
    Tree &operator=(const Tree &) = delete;

    Node *root() const { return rootNode; }
    Arena *arena() { return own; }
    std::shared_ptr<ArenaSet> arenaSet() const { return arenas; }

    // The places to scan. One place becomes the root itself; several get a common parent.
    std::vector<Node *> setPlaces(const std::vector<QByteArray> &paths);
    std::vector<Node *> places() const;
    void adopt(const std::vector<Node *> &placeNodes); // the same with finished nodes, from a saved scan

    void attach(Batch &b);
    void remove(Node *n);
    // Empties a folder so that it can be read again.
    void clear(Node *dir);
    // Marks folders that were never read, after a stopped scan.
    void markUnfinished();
    // After a scan: settles hard links in path order, adds free and unknown space, and numbers the extensions.
    void finish(bool space);
    void finishLoaded(); // for a saved scan, which brings its own free and unknown space
    void updateSpace(bool show);
    void countExtensions();
    void setGrouping(bool on);
    // Changes a file's size or date and carries it up.
    void setFile(Node *n, int64_t size, int64_t alloc, int64_t time);
    void add(Node *parentDir, Node *child);

    const std::vector<Extension> &extensions() const { return exts; }
    const std::vector<Node *> &largestFirst(Node *dir, Basis b);
    bool groupsFiles() const { return grouping; }
    void setGroupingForScan(bool on) { grouping = on; }

    // The other names of a file with several hard links.
    std::vector<Node *> otherNames(const Node *n) const;
    Node *find(const QByteArray &path) const;

    static QByteArray path(const Node *n);
    static int64_t weight(const Node *n, Basis b) {
        return n->has(LinkCopy) ? 0 : b == Basis::Disk ? n->alloc : n->size;
    }
    static bool isInside(const Node *n, const Node *ancestor);
    static Node *folderOf(Node *n); // the folder on the disk this item is in (skips the files group)
    // Every node under n, n included. Return false from f to skip a subtree.
    static void walk(Node *n, const std::function<bool(Node *)> &f);

private:
    void addUp(Node *from, int64_t size, int64_t alloc, int64_t files, int64_t dirs);
    void newestUp(Node *from);
    void forget(Node *subtree);
    void link(Node *n);
    void unlink(Node *n);
    void settleLinks();
    static void touch(Node *dir);

    struct Key {
        uint64_t ino;
        uint32_t dev;
        bool operator==(const Key &o) const { return ino == o.ino && dev == o.dev; }
    };
    struct KeyHash {
        size_t operator()(const Key &k) const { return k.ino * 0x9E3779B97F4A7C15ull ^ (uint64_t(k.dev) << 17); }
    };

    std::shared_ptr<ArenaSet> arenas;
    Arena *own;
    Node *rootNode = nullptr;
    bool grouping = true;
    std::unordered_map<Key, std::vector<Node *>, KeyHash> hardLinks;
    std::vector<Extension> exts;
};
