#include "perms.h"
#include "format.h"
#include <QCoreApplication>
#include <QStringList>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <utility>

QString permNotes(uint16_t n) {
    const auto tr = [](const char *s) { return QCoreApplication::translate("Permissions", s); };
    QStringList l;
    if (n & SetUid)
        l << tr("runs as its owner");
    if (n & SetGid)
        l << tr("runs as / passes on its group");
    if (n & Sticky)
        l << tr("only owners delete");
    if (n & WorldWritable)
        l << tr("everyone can write");
    if (n & NoOwner)
        l << tr("unknown owner");
    if (n & HasAcl)
        l << tr("access list");
    if (n & DefaultAcl)
        l << tr("default access list");
    if (n & HasCapability)
        l << tr("special rights");
    return l.join(", ");
}

QString aclText(const QByteArray &raw) {
    // Version (2) as a 32-bit number, then entries of 16-bit tag, 16-bit rights and 32-bit id, all little-endian.
    const auto u16 = [&](qsizetype i) { return uint32_t(uchar(raw[i])) | uint32_t(uchar(raw[i + 1])) << 8; };
    if (raw.size() < 4 || u16(0) != 2)
        return {};
    QStringList l;
    for (qsizetype i = 4; i + 8 <= raw.size(); i += 8) {
        const uint32_t tag = u16(i), rights = u16(i + 2), id = u16(i + 4) | u16(i + 6) << 16;
        QString who;
        switch (tag) {
        case 0x02: who = "user:" + format::user(id); break;
        case 0x08: who = "group:" + format::group(id); break;
        case 0x10: who = "mask"; break;
        default: continue; // owner, group and others are in the mode already
        }
        l << who + ':' + (rights & 4 ? 'r' : '-') + (rights & 2 ? 'w' : '-') + (rights & 1 ? 'x' : '-');
    }
    return l.join(", ");
}

static QByteArray attribute(const QByteArray &path, const char *name) {
    char buffer[4096];
    const ssize_t n = ::lgetxattr(path.constData(), name, buffer, sizeof buffer);
    return n > 0 ? QByteArray(buffer, n) : QByteArray();
}

PermEntry readPermissions(Node *n, const QByteArray &path) {
    PermEntry e{n, n->mode, n->uid, n->gid, 0, {}};
    if (e.mode & S_ISUID)
        e.notes |= SetUid;
    if (e.mode & S_ISGID)
        e.notes |= SetGid;
    if (e.mode & S_ISVTX)
        e.notes |= Sticky;
    if ((e.mode & S_IWOTH) && !S_ISLNK(e.mode))
        e.notes |= WorldWritable;
    if (!format::knownUser(e.uid) || !format::knownGroup(e.gid))
        e.notes |= NoOwner;
    if (S_ISLNK(e.mode) || path.isEmpty())
        return e;
    e.acl = aclText(attribute(path, "system.posix_acl_access"));
    if (!e.acl.isEmpty())
        e.notes |= HasAcl;
    if (S_ISDIR(e.mode)) {
        const QString d = aclText(attribute(path, "system.posix_acl_default"));
        if (!d.isEmpty()) {
            e.notes |= DefaultAcl;
            e.acl += (e.acl.isEmpty() ? "" : "; ") + QCoreApplication::translate("Permissions", "default: ") + d;
        }
    }
    if (S_ISREG(e.mode) && (e.mode & 0111) && !attribute(path, "security.capability").isEmpty())
        e.notes |= HasCapability;
    return e;
}

PermReader::PermReader(Node *under, const PermOptions &o) : options(o) {
    Tree::walk(under, [&](Node *n) {
        if (n->isFolder() || (options.files && n->isFileLike()))
            items.push_back(n);
        return true;
    });
}
PermReader::~PermReader() {
    cancel();
    wait();
}
void PermReader::start() {
    thread = std::thread([this] { run(); });
}
void PermReader::wait() {
    if (thread.joinable())
        thread.join();
}
std::vector<PermEntry> PermReader::take() {
    std::lock_guard g(lock);
    return std::exchange(found, {});
}

void PermReader::run() {
    std::vector<PermEntry> batch;
    const auto hand = [&] {
        std::lock_guard g(lock);
        found.insert(found.end(), std::make_move_iterator(batch.begin()), std::make_move_iterator(batch.end()));
        batch.clear();
    };
    for (Node *n : items) {
        if (stop)
            break;
        count++;
        PermEntry e = readPermissions(n, Tree::path(n));
        if (options.onlyDifferent && n->kind != Kind::Root) {
            const Node *folder = Tree::folderOf(n);
            const uint32_t mask = S_ISDIR(e.mode) ? 0777 : 0666; // the x of folders means something else on files
            const bool same = folder && e.uid == folder->uid && e.gid == folder->gid && (S_ISLNK(e.mode) || (e.mode & mask) == (folder->mode & mask));
            const uint16_t loud = e.notes & uint16_t(~(WorldWritable | NoOwner));
            if (same && !loud)
                continue;
        }
        batch.push_back(std::move(e));
        if (batch.size() >= 2000)
            hand();
    }
    hand();
    finished = true;
}
