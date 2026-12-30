#include "volumes.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

// mountinfo writes blanks and backslashes as octal codes.
static QByteArray unescape(const QByteArray &s) {
    QByteArray out;
    out.reserve(s.size());
    for (qsizetype i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 3 < s.size()) {
            bool ok = false;
            const int c = s.mid(i + 1, 3).toInt(&ok, 8);
            if (ok) {
                out += char(c);
                i += 3;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

std::vector<Mount> readMounts() {
    std::vector<Mount> out;
    QFile f("/proc/self/mountinfo");
    if (!f.open(QIODevice::ReadOnly))
        return out;
    for (const QByteArray &line : f.readAll().split('\n')) {
        // 36 35 98:0 /inner /point options [optional fields] - type source superoptions
        const auto parts = line.split(' ');
        const auto dash = parts.indexOf("-", 6);
        if (parts.size() < 7 || dash < 0 || dash + 2 >= parts.size())
            continue;
        const auto dev = parts[2].split(':');
        Mount m;
        m.dev = uint32_t(makedev(dev[0].toUInt(), dev.value(1).toUInt()));
        m.inner = unescape(parts[3]);
        m.point = unescape(parts[4]);
        m.type = parts[dash + 1];
        m.source = unescape(parts[dash + 2]);
        out.push_back(m);
    }
    return out;
}

bool isVirtualType(const QByteArray &t) {
    static const QSet<QByteArray> types{
        "proc", "sysfs", "devtmpfs", "devpts", "cgroup", "cgroup2", "securityfs", "debugfs", "tracefs", "pstore", "bpf",
        "configfs", "fusectl", "mqueue", "hugetlbfs", "efivarfs", "autofs", "binfmt_misc", "rpc_pipefs", "nsfs", "selinuxfs",
        "fuse.portal", "fuse.gvfsd-fuse", "fuse.lxcfs", "ramfs"};
    return types.contains(t);
}

bool isNetworkType(const QByteArray &t) {
    static const QSet<QByteArray> types{"nfs", "nfs4", "cifs", "smb3", "smbfs", "afs", "ceph", "9p", "fuse.sshfs", "fuse.rclone",
                                        "fuse.glusterfs", "fuse.davfs", "davfs", "fuse.s3fs", "fuse.gvfsd-fuse", "ncpfs"};
    return types.contains(t);
}

bool isSpinning(uint32_t dev) {
    const QString base = QString("/sys/dev/block/%1:%2").arg(major(dev)).arg(minor(dev));
    // A partition has no queue folder of its own; its disk is one up.
    for (const QString &p : {base + "/queue/rotational", base + "/../queue/rotational"}) {
        QFile f(p);
        if (f.open(QIODevice::ReadOnly))
            return f.readAll().trimmed() == "1";
    }
    return false;
}

static QHash<QString, QString> diskLabels() {
    QHash<QString, QString> out;
    for (const QFileInfo &i : QDir("/dev/disk/by-label").entryInfoList(QDir::System | QDir::Files | QDir::NoDotAndDotDot)) {
        // udev writes unusual characters as \x20.
        QByteArray name = i.fileName().toUtf8(), plain;
        for (qsizetype k = 0; k < name.size(); ++k) {
            if (name.mid(k, 2) == "\\x" && k + 3 < name.size()) {
                plain += char(name.mid(k + 2, 2).toInt(nullptr, 16));
                k += 3;
            } else {
                plain += name[k];
            }
        }
        out.insert(i.canonicalFilePath(), QString::fromUtf8(plain));
    }
    return out;
}

std::vector<Volume> listVolumes() {
    std::vector<Volume> out;
    const auto labels = diskLabels();
    QSet<QString> seen;
    for (const Mount &m : readMounts()) {
        if (isVirtualType(m.type) || m.type == "tmpfs" || m.type == "squashfs" || m.type == "overlay" || m.type == "nullfs")
            continue;
        if (m.point.startsWith("/snap/") || m.point.startsWith("/var/snap/") || m.point.startsWith("/var/lib/docker/") || m.point.startsWith("/run/snapd/"))
            continue;
        // A folder of a file system that is mounted elsewhere already.
        const bool whole = m.inner == "/" || m.type == "btrfs";
        const QString key = QString::fromUtf8(m.source) + '|' + (m.type == "btrfs" ? QString::fromUtf8(m.inner) : QString::number(m.dev));
        if (!whole || seen.contains(key))
            continue;
        seen.insert(key);
        Volume v;
        v.mount = m.point;
        v.device = QString::fromUtf8(m.source);
        v.type = QString::fromUtf8(m.type);
        v.network = isNetworkType(m.type);
        v.label = labels.value(QFileInfo(v.device).canonicalFilePath());
        QFile rem(QString("/sys/dev/block/%1:%2/../removable").arg(major(m.dev)).arg(minor(m.dev)));
        v.removable = (rem.open(QIODevice::ReadOnly) && rem.readAll().trimmed() == "1") || m.point.startsWith("/media/") || m.point.startsWith("/run/media/");
        out.push_back(v);
    }
    // Phones and cameras opened in the file manager.
    const QString gvfs = QString("/run/user/%1/gvfs").arg(getuid());
    for (const QString &name : QDir(gvfs).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        Volume v;
        v.mount = QFile::encodeName(gvfs + '/' + name);
        const QString scheme = name.section(':', 0, 0);
        v.portable = scheme == "mtp" || scheme == "gphoto2" || scheme == "afc";
        v.network = !v.portable;
        v.type = scheme;
        v.device = name.section(':', 1);
        if (v.portable) {
            v.label = v.device.section('=', 1).replace('_', ' ');
        } else { // "server=nas.local,share=films"
            QHash<QString, QString> part;
            for (const QString &p : v.device.split(','))
                part.insert(p.section('=', 0, 0), p.section('=', 1));
            const QString host = part.value("server", part.value("host")), share = part.value("share");
            v.label = host.isEmpty() ? v.device : share.isEmpty() ? host : host + ": " + share;
        }
        out.push_back(v);
    }
    return out;
}

void readSpace(Volume &v) {
    struct statvfs s;
    if (::statvfs(v.mount.constData(), &s) != 0)
        return;
    const int64_t unit = int64_t(s.f_frsize ? s.f_frsize : s.f_bsize);
    v.total = int64_t(s.f_blocks) * unit;
    v.free = int64_t(s.f_bfree) * unit;
    v.answered = true;
}

uint32_t deviceOf(const QByteArray &path) {
    struct stat st;
    return ::stat(path.constData(), &st) == 0 ? uint32_t(st.st_dev) : 0;
}

QByteArray typeOf(const QByteArray &path) {
    QByteArray best, type;
    for (const Mount &m : readMounts()) {
        const bool inside = path == m.point || m.point == "/" || path.startsWith(m.point + '/');
        if (inside && m.point.size() >= best.size()) { // (a later mount hides an earlier one at the same place)
            best = m.point;
            type = m.type;
        }
    }
    return type;
}
