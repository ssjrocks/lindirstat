#include "fsops.h"
#include "dupes.h"
#include "format.h"
#include "volumes.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QStandardPaths>
#include <set>
#include <algorithm>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/ioctl.h>
#include <sys/sendfile.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>
#include <unordered_set>

namespace fsops {
static QString tr(const char *s) {
    return QCoreApplication::translate("Operations", s);
}
static QString shown(const QByteArray &p) {
    return QString::fromUtf8(p);
}
static QString failed(const QByteArray &path, int e) {
    return shown(path) + ": " + format::error(e);
}

Target target(const Node *n, bool withContent) {
    Target t{Tree::path(n), n->ino, n->dev, n->isFolder(), {}};
    if (withContent && t.folder) {
        // Built from the top down, so each path is put together once.
        std::vector<std::pair<const Node *, QByteArray>> todo{{n, t.path.endsWith('/') ? t.path : t.path + '/'}};
        while (!todo.empty()) {
            auto [d, base] = std::move(todo.back());
            todo.pop_back();
            for (const Node *c : d->dir->children) {
                if (c->kind == Kind::Group) {
                    todo.emplace_back(c, base);
                } else if (c->isReal()) {
                    t.known.push_back(base + c->name);
                    if (c->dir)
                        todo.emplace_back(c, t.known.back() + '/');
                }
            }
        }
        std::sort(t.known.begin(), t.known.end());
    }
    return t;
}

bool isProtected(const QByteArray &path) {
    static const std::unordered_set<std::string> fixed{
        "/", "/bin", "/boot", "/boot/efi", "/dev", "/etc", "/home", "/lib", "/lib32", "/lib64", "/libx32", "/media", "/mnt", "/opt", "/proc", "/root",
        "/run", "/sbin", "/srv", "/sys", "/tmp", "/usr", "/usr/bin", "/usr/lib", "/usr/lib64", "/usr/libexec", "/usr/local", "/usr/sbin", "/usr/share", "/var",
        "/var/lib", "/var/lib/dpkg", "/var/lib/rpm", "/var/lib/pacman", "/var/log", "/var/cache", "/var/tmp"};
    QByteArray p = QDir::cleanPath(QString::fromUtf8(path)).toUtf8();
    return p.isEmpty() || fixed.contains(p.toStdString()) || p == QFile::encodeName(QDir::homePath());
}

bool unchanged(const Target &t, QString *why) {
    struct stat st;
    if (::lstat(t.path.constData(), &st) != 0) {
        *why = failed(t.path, errno);
        return false;
    }
    if (t.ino && (st.st_ino != t.ino || uint32_t(st.st_dev) != t.dev || bool(S_ISDIR(st.st_mode)) != t.folder)) {
        *why = tr("%1 was replaced by something else since the scan. Refresh it first.").arg(shown(t.path));
        return false;
    }
    return true;
}

Result trash(const std::vector<Target> &items, const std::atomic<bool> &stop, const Step &step) {
    Result r;
    for (const Target &t : items) {
        if (stop)
            break;
        QString why;
        if (isProtected(t.path)) {
            r.problems << tr("%1 belongs to the system and stays.").arg(shown(t.path));
            continue;
        }
        if (!unchanged(t, &why)) {
            r.problems << why;
            continue;
        }
        step(t.path);
        QFile f(QFile::decodeName(t.path));
        if (f.moveToTrash())
            r.done++;
        else
            r.problems << tr("%1 couldn't be moved to the trash: %2").arg(shown(t.path), f.errorString());
    }
    return r;
}

namespace {
struct Eraser {
    const std::atomic<bool> &stop;
    const Step &step;
    Result &r;
    const std::vector<QByteArray> *known;
    uint64_t kept = 0;

    // Empties the folder behind fd (which is closed). True if nothing is left in it.
    bool content(int fd, const QByteArray &path, dev_t dev) {
        DIR *d = ::fdopendir(fd);
        if (!d) {
            r.problems << failed(path, errno);
            ::close(fd);
            return false;
        }
        std::vector<QByteArray> names;
        while (const dirent *e = ::readdir(d))
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                names.emplace_back(e->d_name);
        bool empty = true;
        for (const QByteArray &name : names) {
            if (stop) {
                empty = false;
                break;
            }
            const QByteArray full = path + '/' + name;
            if (known && !std::binary_search(known->begin(), known->end(), full)) {
                kept++;
                empty = false;
                continue;
            }
            empty = one(::dirfd(d), name, full, dev) && empty;
        }
        ::closedir(d);
        return empty;
    }

    bool one(int parent, const QByteArray &name, const QByteArray &full, dev_t dev) {
        struct stat st;
        if (::fstatat(parent, name.constData(), &st, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno == ENOENT)
                return true;
            r.problems << failed(full, errno);
            return false;
        }
        if (S_ISDIR(st.st_mode)) {
            if (st.st_dev != dev && isMount(full)) {
                r.problems << tr("%1 is another file system and stays.").arg(shown(full));
                return false;
            }
            const int fd = ::openat(parent, name.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (fd < 0) {
                r.problems << failed(full, errno);
                return false;
            }
            if (!content(fd, full, st.st_dev))
                return false;
            if (::unlinkat(parent, name.constData(), AT_REMOVEDIR) != 0) {
                r.problems << failed(full, errno);
                return false;
            }
            r.done++;
            return true;
        }
        if (!(r.done & 63))
            step(full);
        if (::unlinkat(parent, name.constData(), 0) != 0) {
            r.problems << failed(full, errno);
            return false;
        }
        r.done++;
        if (st.st_nlink == 1)
            r.bytes += int64_t(st.st_blocks) * 512;
        return true;
    }

    // Btrfs subvolumes have a device number of their own without being mounted.
    static bool isMount(const QByteArray &path) {
        for (const Mount &m : readMounts())
            if (m.point == path)
                return true;
        return false;
    }
};
} // namespace

Result erase(const std::vector<Target> &items, bool contentOnly, const std::atomic<bool> &stop, const Step &step) {
    Result r;
    for (const Target &t : items) {
        if (stop)
            break;
        QString why;
        if (isProtected(t.path)) {
            r.problems << tr("%1 belongs to the system and stays.").arg(shown(t.path));
            continue;
        }
        if (!unchanged(t, &why)) {
            r.problems << why;
            continue;
        }
        step(t.path);
        Eraser e{stop, step, r, t.folder ? &t.known : nullptr};
        struct stat st;
        if (::lstat(t.path.constData(), &st) != 0) {
            r.problems << failed(t.path, errno);
            continue;
        }
        if (contentOnly && t.folder) {
            const int fd = ::open(t.path.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (fd < 0)
                r.problems << failed(t.path, errno);
            else
                e.content(fd, t.path, st.st_dev);
        } else {
            const qsizetype cut = t.path.lastIndexOf('/');
            const int parent = ::open(cut > 0 ? t.path.left(cut).constData() : "/", O_PATH | O_DIRECTORY | O_CLOEXEC);
            if (parent < 0) {
                r.problems << failed(t.path, errno);
            } else {
                // A mount point chosen itself: its content belongs to another file system.
                e.one(parent, t.path.mid(cut + 1), t.path, Eraser::isMount(t.path) ? 0 : st.st_dev);
                ::close(parent);
            }
        }
        if (e.kept)
            r.problems << tr("%1: %2 new items weren't part of the scan and were kept. Refresh the folder to see them.").arg(shown(t.path)).arg(e.kept);
    }
    return r;
}

static bool copyAttributes(int from, int to, const struct stat &st) {
    char names[8192], value[8192];
    const ssize_t n = ::flistxattr(from, names, sizeof names);
    for (ssize_t i = 0; i < n; i += ssize_t(strlen(names + i)) + 1) {
        const ssize_t v = ::fgetxattr(from, names + i, value, sizeof value);
        if (v >= 0)
            ::fsetxattr(to, names + i, value, size_t(v), 0); // (some kinds only root may set)
    }
    [[maybe_unused]] const int owner = ::fchown(to, st.st_uid, st.st_gid);
    ::fchmod(to, st.st_mode & 07777);
    const timespec times[2] = {st.st_atim, st.st_mtim};
    return ::futimens(to, times) == 0;
}

// Copies a file or folder, links as links. Stops at the first problem.
static bool copyTree(const QByteArray &from, const QByteArray &to, const std::atomic<bool> &stop, const Step &step, QString *why) {
    struct stat st;
    if (stop || ::lstat(from.constData(), &st) != 0) {
        *why = stop ? tr("stopped") : failed(from, errno);
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        char link[PATH_MAX];
        const ssize_t n = ::readlink(from.constData(), link, sizeof link - 1);
        if (n < 0 || (link[n] = 0, ::symlink(link, to.constData()) != 0)) {
            *why = failed(from, errno);
            return false;
        }
        return true;
    }
    if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) {
        *why = tr("%1 is a device, pipe or socket and can't be copied.").arg(shown(from));
        return false;
    }
    const int in = ::open(from.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (in < 0) {
        *why = failed(from, errno);
        return false;
    }
    if (S_ISDIR(st.st_mode)) {
        bool ok = ::mkdir(to.constData(), 0700) == 0;
        if (!ok)
            *why = failed(to, errno);
        DIR *d = ok ? ::fdopendir(::dup(in)) : nullptr;
        while (ok && d) {
            const dirent *e = ::readdir(d);
            if (!e)
                break;
            if (strcmp(e->d_name, ".") && strcmp(e->d_name, ".."))
                ok = copyTree(from + '/' + e->d_name, to + '/' + e->d_name, stop, step, why);
        }
        if (d)
            ::closedir(d);
        const int out = ok ? ::open(to.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC) : -1;
        if (out >= 0) {
            copyAttributes(in, out, st);
            ::close(out);
        }
        ::close(in);
        return ok;
    }
    step(from);
    const int out = ::open(to.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (out < 0) {
        *why = failed(to, errno);
        ::close(in);
        return false;
    }
    int64_t left = st.st_size;
    int e = 0;
    while (left > 0 && !stop) {
        ssize_t n = ::copy_file_range(in, nullptr, out, nullptr, size_t(std::min<int64_t>(left, 64 << 20)), 0);
        if (n < 0 && (errno == EXDEV || errno == EINVAL || errno == ENOSYS || errno == EOPNOTSUPP))
            n = ::sendfile(out, in, nullptr, size_t(std::min<int64_t>(left, 16 << 20)));
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            e = n < 0 ? errno : 0;
            break;
        }
        left -= n;
    }
    const bool ok = !left && !e && ::fsync(out) == 0;
    if (ok)
        copyAttributes(in, out, st);
    else
        *why = stop ? tr("stopped") : e ? failed(from, e) : tr("%1 changed while it was copied.").arg(shown(from));
    ::close(in);
    if (::close(out) != 0 && ok) {
        *why = failed(to, errno);
        return false;
    }
    return ok;
}

Result move(const std::vector<Target> &items, const QByteArray &to, const std::atomic<bool> &stop, const Step &step) {
    Result r;
    for (const Target &t : items) {
        if (stop)
            break;
        QString why;
        if (isProtected(t.path)) {
            r.problems << tr("%1 belongs to the system and stays.").arg(shown(t.path));
            continue;
        }
        if (!unchanged(t, &why)) {
            r.problems << why;
            continue;
        }
        const QByteArray name = t.path.mid(t.path.lastIndexOf('/') + 1);
        const QByteArray dest = (to.endsWith('/') ? to : to + '/') + name;
        if (t.folder && (dest + '/').startsWith(t.path + '/')) {
            r.problems << tr("%1 can't be moved into itself.").arg(shown(t.path));
            continue;
        }
        step(t.path);
        if (::renameat2(AT_FDCWD, t.path.constData(), AT_FDCWD, dest.constData(), RENAME_NOREPLACE) == 0) {
            r.done++;
            continue;
        }
        if (errno == EEXIST) {
            r.problems << tr("There already is a %1 in %2.").arg(shown(name), shown(to));
            continue;
        }
        struct stat st;
        if (errno != EXDEV && errno != EINVAL) {
            r.problems << failed(t.path, errno);
            continue;
        }
        if (::lstat(dest.constData(), &st) == 0) {
            r.problems << tr("There already is a %1 in %2.").arg(shown(name), shown(to));
            continue;
        }
        // Another disk: copy everything first, and only then delete the original.
        const std::atomic<bool> never = false;
        Result clean;
        if (!copyTree(t.path, dest, stop, step, &why)) {
            r.problems << why;
            Eraser e{never, step, clean, nullptr};
            const int parent = ::open(to.constData(), O_PATH | O_DIRECTORY | O_CLOEXEC);
            if (parent >= 0 && ::fstatat(parent, name.constData(), &st, AT_SYMLINK_NOFOLLOW) == 0)
                e.one(parent, name, dest, st.st_dev);
            if (parent >= 0)
                ::close(parent);
            continue;
        }
        const Result gone = erase({t}, false, never, step);
        r.problems << gone.problems;
        r.bytes += gone.bytes;
        r.done++;
    }
    return r;
}

static bool emptyBelow(const QByteArray &path, bool isTop, const std::atomic<bool> &stop, const Step &step, Result &r, dev_t dev) {
    struct stat st;
    if (stop || ::lstat(path.constData(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_dev != dev)
        return false;
    DIR *d = ::opendir(path.constData());
    if (!d)
        return false;
    step(path);
    bool empty = true;
    std::vector<QByteArray> folders;
    while (const dirent *e = ::readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        folders.emplace_back(path + '/' + e->d_name);
    }
    ::closedir(d);
    for (const QByteArray &f : folders)
        empty = emptyBelow(f, false, stop, step, r, dev) && empty;
    if (!empty || isTop || stop)
        return empty && !isTop;
    if (::rmdir(path.constData()) != 0) {
        r.problems << failed(path, errno);
        return false;
    }
    r.done++;
    return true;
}
Result removeEmptyFolders(const QByteArray &folder, const std::atomic<bool> &stop, const Step &step) {
    Result r;
    struct stat st;
    if (::lstat(folder.constData(), &st) != 0)
        r.problems << failed(folder, errno);
    else
        emptyBelow(folder, true, stop, step, r, st.st_dev);
    return r;
}

static timespec newestBelow(const QByteArray &path, const std::atomic<bool> &stop, const Step &step, Result &r) {
    timespec newest{0, 0};
    DIR *d = ::opendir(path.constData());
    if (!d) {
        r.problems << failed(path, errno);
        return newest;
    }
    step(path);
    while (const dirent *e = stop ? nullptr : ::readdir(d)) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        struct stat st;
        if (::fstatat(::dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        const timespec t = S_ISDIR(st.st_mode) ? newestBelow(path + '/' + e->d_name, stop, step, r) : st.st_mtim;
        if (t.tv_sec > newest.tv_sec || (t.tv_sec == newest.tv_sec && t.tv_nsec > newest.tv_nsec))
            newest = t;
    }
    if (newest.tv_sec && !stop) {
        const timespec times[2] = {{0, UTIME_OMIT}, newest};
        if (::futimens(::dirfd(d), times) == 0)
            r.done++;
        else
            r.problems << failed(path, errno);
    }
    ::closedir(d);
    return newest;
}
Result datesFromContent(const QByteArray &folder, const std::atomic<bool> &stop, const Step &step) {
    Result r;
    newestBelow(folder, stop, step, r);
    return r;
}

Result punchZeros(const std::vector<QByteArray> &files, const std::atomic<bool> &stop, const Step &step) {
    Result r;
    constexpr size_t Block = 64 * 1024;
    std::vector<char> buffer(Block);
    static const std::vector<char> zeros(Block);
    for (const QByteArray &path : files) {
        if (stop)
            break;
        step(path);
        const int fd = ::open(path.constData(), O_RDWR | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        struct stat before, after;
        if (fd < 0 || ::fstat(fd, &before) != 0 || !S_ISREG(before.st_mode)) {
            r.problems << failed(path, fd < 0 ? errno : EINVAL);
            if (fd >= 0)
                ::close(fd);
            continue;
        }
        bool ok = true;
        // Whole blocks only: the last, partial one costs a block anyway.
        for (int64_t at = 0; ok && !stop && at + int64_t(Block) <= before.st_size;) {
            const int64_t data = ::lseek(fd, at, SEEK_DATA); // holes need no work
            if (data < 0)
                break;
            at = std::max(at, data / int64_t(Block) * int64_t(Block));
            if (at + int64_t(Block) > before.st_size)
                break;
            const ssize_t n = ::pread(fd, buffer.data(), Block, at);
            if (n != ssize_t(Block)) {
                ok = n >= 0;
                break;
            }
            if (memcmp(buffer.data(), zeros.data(), Block) == 0 && ::fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, at, Block) != 0)
                ok = false;
            at += Block;
        }
        if (!ok)
            r.problems << failed(path, errno);
        const timespec times[2] = {before.st_atim, before.st_mtim}; // the content is the same, so is its date
        ::futimens(fd, times);
        ::fsync(fd);
        if (::fstat(fd, &after) == 0)
            r.bytes += std::max<int64_t>(0, int64_t(before.st_blocks - after.st_blocks) * 512);
        r.done += ok;
        ::close(fd);
    }
    return r;
}

Result hardLink(const std::vector<QByteArray> &same, const std::atomic<bool> &stop, const Step &step) {
    Result r;
    if (same.size() < 2)
        return r;
    const QByteArray &keep = same.front();
    struct stat k;
    if (::lstat(keep.constData(), &k) != 0 || !S_ISREG(k.st_mode)) {
        r.problems << failed(keep, errno);
        return r;
    }
    for (size_t i = 1; i < same.size() && !stop; ++i) {
        const QByteArray &p = same[i];
        step(p);
        struct stat st;
        if (::lstat(p.constData(), &st) != 0 || !S_ISREG(st.st_mode)) {
            r.problems << failed(p, errno);
            continue;
        }
        if (st.st_ino == k.st_ino && st.st_dev == k.st_dev)
            continue;
        if (st.st_dev != k.st_dev) {
            r.problems << tr("%1 is on another disk: names of one file must be on the same disk.").arg(shown(p));
            continue;
        }
        if (st.st_uid != k.st_uid || st.st_gid != k.st_gid || (st.st_mode & 07777) != (k.st_mode & 07777)) {
            r.problems << tr("%1 has another owner or other permissions and was left alone.").arg(shown(p));
            continue;
        }
        if (!sameContent(keep, p)) {
            r.problems << tr("%1 isn't the same any more and was left alone.").arg(shown(p));
            continue;
        }
        // Link under a passing name first, then replace the copy in one step: at no moment is the name missing.
        const QByteArray passing = p.left(p.lastIndexOf('/') + 1) + ".lindirstat-" + QByteArray::number(::getpid()) + '-' + QByteArray::number(qulonglong(i));
        if (::link(keep.constData(), passing.constData()) != 0) {
            r.problems << failed(p, errno);
            continue;
        }
        if (::rename(passing.constData(), p.constData()) != 0) {
            r.problems << failed(p, errno);
            ::unlink(passing.constData());
            continue;
        }
        r.done++;
        if (st.st_nlink == 1)
            r.bytes += int64_t(st.st_blocks) * 512;
    }
    return r;
}

bool canShareBlocks(const QByteArray &path) {
    const QByteArray t = typeOf(path);
    return t == "btrfs" || t == "xfs" || t == "bcachefs" || t == "ocfs2";
}
bool canCompress(const QByteArray &path) {
    return typeOf(path) == "btrfs" && !QStandardPaths::findExecutable("btrfs").isEmpty();
}

Result shareBlocks(const std::vector<QByteArray> &same, const std::atomic<bool> &stop, const Step &step) {
    Result r;
    if (same.size() < 2)
        return r;
    const int src = ::open(same.front().constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    struct stat k;
    if (src < 0 || ::fstat(src, &k) != 0) {
        r.problems << failed(same.front(), errno);
        if (src >= 0)
            ::close(src);
        return r;
    }
    for (size_t i = 1; i < same.size() && !stop; ++i) {
        const QByteArray &p = same[i];
        step(p);
        int fd = ::open(p.constData(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0)
            fd = ::open(p.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0) {
            r.problems << failed(p, errno);
            continue;
        }
        alignas(file_dedupe_range) char raw[sizeof(file_dedupe_range) + sizeof(file_dedupe_range_info)];
        int64_t at = 0;
        bool ok = true;
        while (ok && at < k.st_size && !stop) {
            memset(raw, 0, sizeof raw);
            auto *q = reinterpret_cast<file_dedupe_range *>(raw);
            q->src_offset = uint64_t(at);
            q->src_length = uint64_t(std::min<int64_t>(k.st_size - at, 16 << 20));
            q->dest_count = 1;
            q->info[0].dest_fd = fd;
            q->info[0].dest_offset = uint64_t(at);
            if (::ioctl(src, FIDEDUPERANGE, q) != 0) {
                r.problems << failed(p, errno);
                ok = false;
            } else if (q->info[0].status < 0) {
                r.problems << failed(p, -q->info[0].status);
                ok = false;
            } else if (q->info[0].status == FILE_DEDUPE_RANGE_DIFFERS || !q->info[0].bytes_deduped) {
                r.problems << tr("%1 isn't the same any more and was left alone.").arg(shown(p));
                ok = false;
            } else {
                at += int64_t(q->info[0].bytes_deduped);
                r.bytes += int64_t(q->info[0].bytes_deduped);
            }
        }
        r.done += ok;
        ::close(fd);
    }
    ::close(src);
    return r;
}

static std::vector<QByteArray> trashFolders() {
    std::vector<QByteArray> out;
    std::set<std::pair<dev_t, ino_t>> seen; // one file system can be mounted in several places
    const auto use = [&](const QByteArray &p) {
        struct stat st;
        if (::lstat(p.constData(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == ::getuid() && seen.insert({st.st_dev, st.st_ino}).second)
            out.push_back(p);
    };
    use(QFile::encodeName(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)) + "/Trash");
    const QByteArray uid = QByteArray::number(::getuid());
    for (const Mount &m : readMounts()) {
        // A server that is gone never answers, and the kernel's own file systems hold no files.
        if (isNetworkType(m.type) || isVirtualType(m.type) || m.type.startsWith("fuse."))
            continue;
        const QByteArray base = m.point.endsWith('/') ? m.point : m.point + '/';
        use(base + ".Trash-" + uid);
        use(base + ".Trash/" + uid);
    }
    return out;
}

static void measure(int parent, const char *name, Trash &t) {
    const int fd = ::openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    DIR *d = fd >= 0 ? ::fdopendir(fd) : nullptr;
    if (!d)
        return;
    while (const dirent *e = ::readdir(d)) {
        struct stat st;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || ::fstatat(::dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0)
            continue;
        t.bytes += int64_t(st.st_blocks) * 512;
        t.items++;
        if (S_ISDIR(st.st_mode))
            measure(::dirfd(d), e->d_name, t);
    }
    ::closedir(d);
}
std::vector<Trash> trashes() {
    std::vector<Trash> out;
    for (const QByteArray &p : trashFolders()) {
        Trash t{p};
        measure(AT_FDCWD, (p + "/files").constData(), t);
        if (t.items)
            out.push_back(t);
    }
    return out;
}

Result emptyTrash(const std::atomic<bool> &stop, const Step &step) {
    Result r;
    for (const QByteArray &p : trashFolders())
        for (const char *part : {"/files", "/info", "/expunged"}) {
            Result here;
            Eraser e{stop, step, part[1] == 'f' ? r : here, nullptr};
            const QByteArray path = p + part;
            const int fd = ::open(path.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            struct stat st;
            if (fd >= 0 && ::fstat(fd, &st) == 0)
                e.content(fd, path, st.st_dev);
            else if (fd >= 0)
                ::close(fd);
            if (&e.r == &here)
                r.problems << here.problems;
        }
    QFile::remove(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/Trash/directorysizes");
    return r;
}
} // namespace fsops
