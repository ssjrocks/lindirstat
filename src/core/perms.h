// Who may do what: owner, mode, access control lists and capabilities of scanned items.
#pragma once
#include "tree.h"
#include <QString>
#include <atomic>
#include <mutex>
#include <thread>

struct PermOptions {
    bool files = true;          // folders only when off
    bool onlyDifferent = true;  // only items whose owner, group or access differ from their folder's
};

enum PermNote : uint16_t {
    SetUid = 1, SetGid = 2, Sticky = 4, WorldWritable = 8, NoOwner = 16, HasAcl = 32, HasCapability = 64, DefaultAcl = 128,
};

struct PermEntry {
    Node *node = nullptr;
    uint32_t mode = 0, uid = 0, gid = 0;
    uint16_t notes = 0;
    QString acl; // "user:anna:rwx, group:team:r-x"
};

QString permNotes(uint16_t notes);
PermEntry readPermissions(Node *n, const QByteArray &path);
QString aclText(const QByteArray &raw); // from the "system.posix_acl_*" attribute

class PermReader {
public:
    PermReader(Node *under, const PermOptions &options);
    ~PermReader();
    void start();
    void cancel() { stop = true; }
    std::vector<PermEntry> take();
    bool done() const { return finished; }
    void wait();
    uint64_t looked() const { return count; }
    uint64_t total() const { return items.size(); }

private:
    void run();
    PermOptions options;
    std::vector<Node *> items;
    std::atomic<bool> stop = false, finished = false;
    std::atomic<uint64_t> count = 0;
    std::mutex lock;
    std::vector<PermEntry> found;
    std::thread thread;
};
