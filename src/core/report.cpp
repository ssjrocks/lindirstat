#include "report.h"
#include "format.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringDecoder>
#include <sys/stat.h>

namespace report {
static QString tr(const char *s) {
    return QCoreApplication::translate("Report", s);
}

Format formatFor(const QString &name) {
    return name.endsWith(".json", Qt::CaseInsensitive) ? Format::Json : Format::Csv;
}

static bool isUtf8(const QByteArray &b) {
    QStringDecoder d(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    [[maybe_unused]] const QString s = d(b);
    return !d.hasError();
}
static QByteArray quoted(const QByteArray &b) {
    if (!b.contains('"') && !b.contains(',') && !b.contains('\n') && !b.contains('\r') && !b.startsWith(' ') && !b.endsWith(' '))
        return b;
    QByteArray out = b;
    out.replace("\"", "\"\"");
    return '"' + out + '"';
}
static QByteArray jsonText(const QByteArray &b) {
    QByteArray out = "\"";
    for (const char c : QString::fromUtf8(b).toUtf8()) {
        if (c == '"' || c == '\\')
            out += '\\', out += c;
        else if (uchar(c) < 0x20)
            out += "\\u" + QByteArray::number(uchar(c), 16).rightJustified(4, '0');
        else
            out += c;
    }
    return out + '"';
}
static QByteArray when(int64_t t) {
    return t ? QDateTime::fromSecsSinceEpoch(t).toUTC().toString(Qt::ISODate).toLatin1() : QByteArray();
}

namespace {
// Collects lines and writes them in large pieces.
class Writer {
public:
    Writer(QIODevice &d, Format f, const QByteArray &kind, const QList<QByteArray> &columns) : to(d), format(f), names(columns) {
        if (format == Format::Csv)
            line(names.join(','));
        else
            buffer = "{\"format\":\"lindirstat-" + kind + "\",\"version\":1,\"items\":[";
    }
    // Text values are quoted as needed; numbers are written as they are.
    void row(const QList<QByteArray> &values, const QList<bool> &isText) {
        if (format == Format::Csv) {
            QList<QByteArray> cells;
            for (qsizetype i = 0; i < values.size(); ++i)
                cells << (isText[i] ? quoted(values[i]) : values[i]);
            line(cells.join(','));
            return;
        }
        buffer += first ? "\n{" : ",\n{";
        first = false;
        bool any = false;
        for (qsizetype i = 0; i < values.size(); ++i) {
            if (values[i].isEmpty() && i)
                continue;
            if (any)
                buffer += ',';
            any = true;
            buffer += '"' + names[i] + "\":" + (isText[i] ? jsonText(values[i]) : values[i]);
            // JSON holds only Unicode, file names can hold any bytes.
            if (!i && !isUtf8(values[i]))
                buffer += ",\"PathBytes\":\"" + values[i].toBase64() + '"';
        }
        buffer += '}';
        spill();
    }
    bool end() {
        if (format == Format::Json)
            buffer += "\n]}\n";
        return write();
    }

private:
    void line(const QByteArray &l) {
        buffer += l + "\r\n";
        spill();
    }
    void spill() {
        if (buffer.size() > (1 << 20))
            write();
    }
    bool write() {
        ok = ok && to.write(buffer) == buffer.size();
        buffer.clear();
        return ok;
    }
    QIODevice &to;
    Format format;
    QList<QByteArray> names;
    QByteArray buffer;
    bool first = true, ok = true;
};
} // namespace

static const char *kindName(Kind k) {
    switch (k) {
    case Kind::Root: return "place";
    case Kind::Dir: return "folder";
    case Kind::Link: return "link";
    case Kind::Special: return "special";
    case Kind::Free: return "free";
    case Kind::Unknown: return "unknown";
    default: return "file";
    }
}
static QByteArray stateText(const Node *n) {
    QByteArrayList l;
    if (n->has(ReadError))
        l << "unreadable";
    if (n->has(Unfinished))
        l << "unfinished";
    if (n->has(NotEntered))
        l << "not-entered";
    if (n->has(LinkCopy))
        l << "counted-elsewhere";
    if (n->has(MountPoint))
        l << "mount";
    return l.join(' ');
}

static const QList<QByteArray> treeColumns{"Path", "Kind", "Size", "Allocated", "Files", "Folders", "Changed", "Mode", "Owner", "Group", "Links", "Inode", "Device", "State"};

bool saveTree(QIODevice &to, const Tree &tree, Format f) {
    static const QList<bool> isText{true, true, false, false, false, false, true, true, true, true, false, false, false, true};
    Writer w(to, f, "scan", treeColumns);
    const auto num = [](auto v) { return QByteArray::number(qlonglong(v)); };
    // Parents always come before what's in them; load() counts on it.
    Tree::walk(tree.root(), [&](Node *n) {
        if (n->kind == Kind::Places || n->kind == Kind::Group)
            return true;
        const bool real = n->isReal();
        w.row({Tree::path(n), kindName(n->kind), num(n->size), num(n->alloc), n->dir ? num(n->dir->files) : QByteArray(), n->dir ? num(n->dir->dirs) : QByteArray(),
               when(n->dir ? n->dir->ownTime : n->time), real ? QByteArray::number(n->mode & 07777, 8).rightJustified(4, '0') : QByteArray(),
               real ? format::user(n->uid).toUtf8() : QByteArray(), real ? format::group(n->gid).toUtf8() : QByteArray(), real ? num(n->links) : QByteArray(),
               real ? QByteArray::number(qulonglong(n->ino)) : QByteArray(), real ? num(n->dev) : QByteArray(), stateText(n)},
              isText);
        return true;
    });
    return w.end();
}

bool saveDupes(QIODevice &to, const std::vector<DupeGroup> &groups, Format f) {
    Writer w(to, f, "duplicates", {"Path", "Hash", "Match", "Copies", "Size", "Allocated", "Changed"});
    for (const DupeGroup &g : groups)
        for (const Node *n : g.files) {
            if (n->has(Gone))
                continue;
            w.row({Tree::path(n), g.hash, g.probable ? "probable" : "same", QByteArray::number(qulonglong(g.files.size())), QByteArray::number(qlonglong(n->size)),
                   QByteArray::number(qlonglong(n->alloc)), when(n->time)},
                  {true, true, true, false, false, false, true});
        }
    return w.end();
}

bool savePerms(QIODevice &to, const std::vector<PermEntry> &entries, Format f) {
    Writer w(to, f, "permissions", {"Path", "Kind", "Mode", "Rights", "Owner", "Group", "AccessList", "Notes"});
    for (const PermEntry &e : entries) {
        if (e.node->has(Gone))
            continue;
        w.row({Tree::path(e.node), kindName(e.node->kind), QByteArray::number(e.mode & 07777, 8).rightJustified(4, '0'), format::mode(e.mode).toLatin1(),
               format::user(e.uid).toUtf8(), format::group(e.gid).toUtf8(), e.acl.toUtf8(), permNotes(e.notes).toUtf8()},
              QList<bool>(8, true));
    }
    return w.end();
}

// One CSV record; quoted cells may contain line ends. False at the end of the file.
static bool readRecord(QIODevice &in, QList<QByteArray> &cells) {
    cells.clear();
    QByteArray line = in.readLine();
    if (line.isEmpty())
        return false;
    QByteArray cell;
    bool quotes = false;
    for (;;) {
        for (qsizetype i = 0; i < line.size(); ++i) {
            const char c = line[i];
            if (quotes) {
                if (c != '"')
                    cell += c;
                else if (i + 1 < line.size() && line[i + 1] == '"')
                    cell += '"', ++i;
                else
                    quotes = false;
            } else if (c == '"') {
                quotes = true;
            } else if (c == ',') {
                cells << cell;
                cell.clear();
            } else if (c != '\r' && c != '\n') {
                cell += c;
            }
        }
        if (!quotes)
            break;
        line = in.readLine();
        if (line.isEmpty())
            break; // the file ends inside quotes
    }
    cells << cell;
    return true;
}

namespace {
struct Loader {
    Tree &tree;
    struct Folder {
        Node *node;
        std::vector<Node *> children;
    };
    std::vector<Folder> folders;
    QHash<QByteArray, qsizetype> byPath;
    std::vector<Node *> places;
    QHash<QByteArray, uint32_t> users, groups;

    static uint32_t id(QHash<QByteArray, uint32_t> &known, const QByteArray &name, bool isUser) {
        bool ok = false;
        const uint32_t n = name.toUInt(&ok);
        if (ok)
            return n;
        const auto it = known.constFind(name);
        if (it != known.constEnd())
            return *it;
        uint32_t found = uint32_t(-2);
        for (uint32_t i = 0; i < 65536 && !name.isEmpty(); ++i) {
            // (names saved on another computer may not exist here; they then show as a number)
            if ((isUser ? format::user(i) : format::group(i)).toUtf8() == name) {
                found = i;
                break;
            }
            if (i == 2000)
                i = 65533;
        }
        known.insert(name, found);
        return found;
    }

    bool row(const QHash<QByteArray, QByteArray> &v, QString *problem) {
        const QByteArray path = v["Path"], kind = v["Kind"];
        const auto number = [&](const char *k) { return v[k].toLongLong(); };
        if (path.isEmpty()) {
            *problem = tr("An entry has no path.");
            return false;
        }
        Node *n = tree.arena()->node();
        n->kind = kind == "place" ? Kind::Root : kind == "folder" ? Kind::Dir : kind == "link" ? Kind::Link : kind == "special" ? Kind::Special
                  : kind == "free" ? Kind::Free : kind == "unknown" ? Kind::Unknown : Kind::File;
        n->mode = v["Mode"].toUInt(nullptr, 8) | (n->isFolder() ? S_IFDIR : n->kind == Kind::Link ? S_IFLNK : S_IFREG);
        n->uid = id(users, v["Owner"], true);
        n->gid = id(groups, v["Group"], false);
        n->links = std::max(1u, v["Links"].toUInt());
        n->ino = v["Inode"].toULongLong();
        n->dev = v["Device"].toUInt();
        n->time = v["Changed"].isEmpty() ? 0 : QDateTime::fromString(QString::fromLatin1(v["Changed"]), Qt::ISODate).toSecsSinceEpoch();
        const QByteArray state = v["State"];
        for (const auto &[word, flag] : {std::pair{"unreadable", ReadError}, {"unfinished", Unfinished}, {"not-entered", NotEntered}, {"mount", MountPoint}})
            if (state.contains(word))
                n->flags |= flag;
        const bool space = n->kind == Kind::Free || n->kind == Kind::Unknown;
        if (!n->isFolder()) {
            n->size = std::max(0ll, number("Size"));
            n->alloc = std::max(0ll, number("Allocated"));
            if (n->kind == Kind::File && n->alloc + 4096 < n->size)
                n->flags |= Sparse;
        } else {
            n->dir = tree.arena()->dir();
            n->dir->ownTime = n->time;
            n->dir->pending = 1;
        }
        if (n->kind == Kind::Root) {
            n->name = tree.arena()->name({path.constData(), size_t(path.size())});
            places.push_back(n);
        } else {
            const qsizetype cut = space ? path.size() : path.lastIndexOf('/');
            auto at = byPath.constFind(cut > 0 ? path.left(cut) : QByteArray("/"));
            if (at == byPath.constEnd()) {
                *problem = tr("%1 isn't inside any folder listed before it.").arg(QString::fromUtf8(path));
                return false;
            }
            Folder &f = folders[size_t(*at)];
            n->parent = f.node;
            n->name = space ? "" : tree.arena()->name({path.constData() + cut + 1, size_t(path.size() - cut - 1)});
            f.children.push_back(n);
        }
        if (n->dir) {
            byPath.insert(path, qsizetype(folders.size()));
            folders.push_back({n, {}});
        }
        return true;
    }
};
} // namespace

std::unique_ptr<Tree> load(QIODevice &in, bool grouping, QString *problem) {
    auto tree = std::make_unique<Tree>();
    Loader l{*tree, {}, {}, {}, {}, {}};
    if (in.peek(3) == "\xEF\xBB\xBF")
        in.read(3);
    if (in.peek(1) == "{") {
        // Our own files have one item per line, which needs far less memory than parsing them as a whole.
        const auto item = [&](const QJsonObject &o) {
            QHash<QByteArray, QByteArray> v;
            for (auto it = o.begin(); it != o.end(); ++it)
                v.insert(it.key().toUtf8(), it->isString() ? it->toString().toUtf8() : QByteArray::number(it->toInteger()));
            if (v.contains("PathBytes"))
                v["Path"] = QByteArray::fromBase64(v["PathBytes"]);
            return l.row(v, problem);
        };
        const QByteArray head = in.readLine().trimmed();
        if (!head.startsWith("{\"format\":\"lindirstat-scan\"")) {
            const QJsonObject o = QJsonDocument::fromJson(head + in.readAll()).object();
            if (o["format"].toString() != "lindirstat-scan") {
                *problem = tr("This isn't a scan saved by LinDirStat.");
                return nullptr;
            }
            for (const auto &x : o["items"].toArray())
                if (!item(x.toObject()))
                    return nullptr;
        } else {
            for (;;) {
                QByteArray line = in.readLine().trimmed();
                if (line.isEmpty()) {
                    *problem = tr("The file is cut off.");
                    return nullptr;
                }
                if (line.startsWith("]"))
                    break;
                if (line.endsWith(','))
                    line.chop(1);
                QJsonParseError e;
                const QJsonDocument d = QJsonDocument::fromJson(line, &e);
                if (!d.isObject()) {
                    *problem = tr("The file is damaged: %1").arg(e.errorString());
                    return nullptr;
                }
                if (!item(d.object()))
                    return nullptr;
            }
        }
    } else {
        QList<QByteArray> head, cells;
        if (!readRecord(in, head) || !head.contains("Path") || !head.contains("Kind") || !head.contains("Allocated")) {
            *problem = tr("This isn't a scan saved by LinDirStat.");
            return nullptr;
        }
        QHash<QByteArray, QByteArray> v;
        while (readRecord(in, cells)) {
            if (cells.size() == 1 && cells[0].isEmpty())
                continue;
            if (cells.size() != head.size()) {
                *problem = tr("The file is damaged: a line has %1 values instead of %2.").arg(cells.size()).arg(head.size());
                return nullptr;
            }
            for (qsizetype i = 0; i < head.size(); ++i)
                v[head[i]] = cells[i];
            if (!l.row(v, problem))
                return nullptr;
        }
    }
    if (l.places.empty()) {
        *problem = tr("The file holds no scanned place.");
        return nullptr;
    }
    tree->setGroupingForScan(false);
    tree->adopt(l.places);
    // The totals are added up again from the files, exactly as in a scan.
    for (Loader::Folder &f : l.folders) {
        Batch b;
        b.dir = f.node;
        const bool failed = f.node->has(ReadError);
        for (Node *n : f.children) {
            if (n->isFolder()) {
                b.dirs++;
                b.toRead++;
            } else {
                b.size += n->size;
                b.alloc += n->alloc;
                if (n->isFileLike()) {
                    b.files++;
                    if (n->links > 1 && n->ino)
                        b.linked.push_back(n);
                }
            }
            b.time = std::max(b.time, n->time);
        }
        b.children = std::move(f.children);
        b.error = failed ? 1 : 0;
        tree->attach(b);
    }
    if (grouping)
        tree->setGrouping(true);
    tree->finishLoaded();
    return tree;
}
} // namespace report
