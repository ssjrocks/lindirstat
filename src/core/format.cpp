#include "format.h"
#include <QDateTime>
#include <QHash>
#include <QLocale>
#include <QMutex>
#include <QRegularExpression>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>

namespace format {
Units units = Units::Binary;
bool showSeconds = false;

QString size(int64_t b) {
    if (units == Units::Bytes)
        return QLocale().toString(qlonglong(b));
    const double step = units == Units::Binary ? 1024 : 1000;
    static const char *const binary[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
    static const char *const decimal[] = {"B", "kB", "MB", "GB", "TB", "PB"};
    double v = double(b);
    int u = 0;
    while (std::abs(v) >= step && u < 5) {
        v /= step;
        ++u;
    }
    // Rounding must not print "1024.0 KiB".
    if (u && u < 5 && std::abs(v) >= step - 0.05) {
        v /= step;
        ++u;
    }
    return QLocale().toString(v, 'f', u ? 1 : 0) + ' ' + QLatin1String(units == Units::Binary ? binary[u] : decimal[u]);
}
QString bytes(int64_t b) {
    return QObject::tr("%1 bytes").arg(QLocale().toString(qlonglong(b)));
}
QString count(uint64_t n) {
    return QLocale().toString(qulonglong(n));
}
QString date(int64_t t) {
    if (!t)
        return {};
    const QDateTime d = QDateTime::fromSecsSinceEpoch(t);
    const QLocale l;
    return l.toString(d.date(), QLocale::ShortFormat) + ' ' + d.time().toString(showSeconds ? "HH:mm:ss" : "HH:mm");
}
QString percent(double share) {
    return QLocale().toString(share * 100, 'f', 1) + " %";
}

QString mode(uint32_t m) {
    QString s(10, '-');
    s[0] = S_ISDIR(m) ? 'd' : S_ISLNK(m) ? 'l' : S_ISCHR(m) ? 'c' : S_ISBLK(m) ? 'b' : S_ISFIFO(m) ? 'p' : S_ISSOCK(m) ? 's' : '-';
    static const char rwx[] = "rwxrwxrwx";
    for (int i = 0; i < 9; ++i)
        if (m & (0400u >> i))
            s[i + 1] = rwx[i];
    if (m & S_ISUID)
        s[3] = m & S_IXUSR ? 's' : 'S';
    if (m & S_ISGID)
        s[6] = m & S_IXGRP ? 's' : 'S';
    if (m & S_ISVTX)
        s[9] = m & S_IXOTH ? 't' : 'T';
    return s;
}
QString octal(uint32_t m) {
    return QString("%1").arg(m & 07777, 4, 8, QChar('0'));
}

static QMutex nameLock;
static QString lookUp(QHash<uint32_t, QString> &known, uint32_t id, bool isUser) {
    QMutexLocker g(&nameLock);
    const auto it = known.constFind(id);
    if (it != known.constEnd())
        return *it;
    char buffer[16384];
    QString name;
    if (isUser) {
        passwd p, *r = nullptr;
        if (::getpwuid_r(id, &p, buffer, sizeof buffer, &r) == 0 && r)
            name = QString::fromUtf8(r->pw_name);
    } else {
        struct group p, *r = nullptr;
        if (::getgrgid_r(id, &p, buffer, sizeof buffer, &r) == 0 && r)
            name = QString::fromUtf8(r->gr_name);
    }
    known.insert(id, name);
    return name;
}
static QString userName(uint32_t uid) {
    static QHash<uint32_t, QString> known;
    return lookUp(known, uid, true);
}
static QString groupName(uint32_t gid) {
    static QHash<uint32_t, QString> known;
    return lookUp(known, gid, false);
}
QString user(uint32_t uid) {
    const QString n = userName(uid);
    return n.isEmpty() ? QString::number(uid) : n;
}
QString group(uint32_t gid) {
    const QString n = groupName(gid);
    return n.isEmpty() ? QString::number(gid) : n;
}
bool knownUser(uint32_t uid) { return !userName(uid).isEmpty(); }
bool knownGroup(uint32_t gid) { return !groupName(gid).isEmpty(); }

QString duration(int64_t ms) {
    const int64_t s = ms / 1000;
    if (s < 60)
        return QObject::tr("%1 s").arg(QLocale().toString(double(ms) / 1000, 'f', ms < 10000 ? 1 : 0));
    if (s < 3600)
        return QString("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QChar('0'));
    return QString("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, QChar('0')).arg(s % 60, 2, 10, QChar('0'));
}

int64_t parseSize(const QString &text, bool *ok) {
    static const QRegularExpression re(R"(^\s*([0-9]+(?:[.,][0-9]+)?)\s*([kmgtp]?)(i?)b?(?:ytes?)?\s*$)", QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(text);
    if (ok)
        *ok = m.hasMatch();
    if (!m.hasMatch())
        return 0;
    const double v = m.captured(1).replace(',', '.').toDouble();
    const int power = m.captured(2).isEmpty() ? 0 : int(QString("kmgtp").indexOf(m.captured(2).toLower())) + 1;
    // "MiB" is always 1024-based; plain "M" and "MB" follow the units chosen in the settings.
    const double step = units == Units::Decimal && m.captured(3).isEmpty() ? 1000 : 1024;
    double f = 1;
    for (int i = 0; i < power; ++i)
        f *= step;
    return int64_t(v * f + 0.5);
}

QString error(int e) {
    return QString::fromLocal8Bit(strerror(e));
}
} // namespace format
