#include "treemodel.h"
#include "core/format.h"
#include "settings.h"
#include "theme.h"
#include <QApplication>
#include <QCollator>
#include <QDateTime>
#include <QFile>
#include <QMimeData>
#include <QPainter>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstring>

TreeModel::TreeModel(Session *s, QObject *parent) : QAbstractItemModel(parent), session(s) {
    connect(s, &Session::aboutToReset, this, [this] {
        beginResetModel();
        clearRows();
        // The tree still exists until reset(); an empty model in between keeps the view off it.
        endResetModel();
    });
    connect(s, &Session::reset, this, [this] {
        beginResetModel();
        clearRows();
        endResetModel();
    });
    connect(s, &Session::removed, this, [this](const std::vector<Node *> &nodes) {
        // Take the rows out while the nodes can still say where they were.
        for (Node *n : nodes) {
            Node *p = n->parent;
            const auto it = shown.find(p);
            if (it == shown.end())
                continue;
            auto &rows = it->second;
            const auto at = std::find(rows.begin(), rows.end(), n);
            if (at == rows.end())
                continue;
            const int row = int(at - rows.begin());
            const QModelIndex pi = p == session->root() ? index(0, 0) : createIndex(int(p->row), 0, p);
            beginRemoveRows(pi, row, row);
            rows.erase(at);
            for (size_t i = size_t(row); i < rows.size(); ++i)
                rows[i]->row = uint32_t(i);
            forget(n);
            endRemoveRows();
        }
        sync();
    });
    connect(s, &Session::contentChanged, this, &TreeModel::sync);
}

void TreeModel::clearRows() {
    shown.clear();
}
void TreeModel::forget(Node *n) {
    const auto it = shown.find(n);
    if (it == shown.end())
        return;
    const auto rows = std::move(it->second);
    shown.erase(it);
    for (Node *c : rows)
        if (c->dir)
            forget(c);
}

QModelIndex TreeModel::index(int row, int column, const QModelIndex &parent) const {
    if (row < 0 || column < 0 || column >= ColumnCount)
        return {};
    if (!parent.isValid())
        return row == 0 && session->root() ? createIndex(0, column, session->root()) : QModelIndex();
    const auto it = shown.find(node(parent));
    if (it == shown.end() || size_t(row) >= it->second.size())
        return {};
    return createIndex(row, column, it->second[size_t(row)]);
}
QModelIndex TreeModel::parent(const QModelIndex &i) const {
    const Node *n = node(i);
    if (!n || !n->parent)
        return {};
    Node *p = n->parent;
    return createIndex(p->parent ? int(p->row) : 0, 0, p);
}
int TreeModel::rowCount(const QModelIndex &parent) const {
    if (!parent.isValid())
        return session->root() ? 1 : 0;
    if (parent.column())
        return 0;
    const auto it = shown.find(node(parent));
    return it == shown.end() ? 0 : int(it->second.size());
}
bool TreeModel::hasChildren(const QModelIndex &parent) const {
    if (!parent.isValid())
        return session->root() != nullptr;
    const Node *n = node(parent);
    return !parent.column() && n->dir && !n->dir->children.empty();
}
bool TreeModel::canFetchMore(const QModelIndex &parent) const {
    const Node *n = node(parent);
    return n && n->dir && !parent.column() && !n->dir->children.empty() && !shown.count(const_cast<Node *>(n));
}
void TreeModel::fetchMore(const QModelIndex &parent) {
    if (!canFetchMore(parent))
        return;
    Node *n = node(parent);
    std::vector<Node *> rows = n->dir->children;
    order(rows);
    beginInsertRows(parent, 0, int(rows.size()) - 1);
    shown.emplace(n, std::move(rows));
    endInsertRows();
}

QModelIndex TreeModel::indexOf(Node *n) {
    if (!session->root() || !n || n->has(Gone))
        return {};
    std::vector<Node *> way;
    for (Node *p = n; p; p = p->parent)
        way.push_back(p);
    if (way.back() != session->root())
        return {};
    QModelIndex i = index(0, 0);
    for (size_t k = way.size() - 1; k-- > 0;) {
        fetchMore(i);
        const auto it = shown.find(way[k + 1]);
        if (it == shown.end())
            return {};
        const size_t row = way[k]->row;
        if (row >= it->second.size() || it->second[row] != way[k]) {
            sync(); // not among the rows yet
            const auto again = shown.find(way[k + 1]);
            if (again == shown.end() || way[k]->row >= again->second.size() || again->second[way[k]->row] != way[k])
                return {};
        }
        i = createIndex(int(way[k]->row), 0, way[k]);
    }
    return i;
}

bool TreeModel::before(const Node *a, const Node *b) const {
    static const QCollator collate = [] {
        QCollator c;
        c.setNumericMode(true);
        c.setCaseSensitivity(Qt::CaseInsensitive);
        return c;
    }();
    const auto compare = [&](auto x, auto y) { return x < y ? -1 : x > y ? 1 : 0; };
    const auto items = [](const Node *n) { return n->dir ? n->dir->files + n->dir->dirs : 0; };
    int c = 0;
    switch (sortColumn) {
    case Name: break;
    case Share:
    case Percent: c = compare(Tree::weight(a, Settings::get().basis), Tree::weight(b, Settings::get().basis)); break;
    case Disk: c = compare(a->alloc, b->alloc); break;
    case Size: c = compare(a->size, b->size); break;
    case Items: c = compare(items(a), items(b)); break;
    case Files: c = compare(a->dir ? a->dir->files : 0, b->dir ? b->dir->files : 0); break;
    case Folders: c = compare(a->dir ? a->dir->dirs : 0, b->dir ? b->dir->dirs : 0); break;
    case Changed: c = compare(a->time, b->time); break;
    case Mode: c = compare(a->mode & 07777, b->mode & 07777); break;
    case Owner: c = a->uid == b->uid ? 0 : format::user(a->uid).compare(format::user(b->uid)); break;
    case GroupName: c = a->gid == b->gid ? 0 : format::group(a->gid).compare(format::group(b->gid)); break;
    case Links: c = compare(a->links, b->links); break;
    case Inode: c = compare(a->ino, b->ino); break;
    }
    if (c)
        return descending ? c > 0 : c < 0;
    if (sortColumn != Name && !strcmp(a->name, b->name))
        return a < b;
    const int byName = collate.compare(nameOf(a), nameOf(b));
    return sortColumn == Name && descending ? byName > 0 : byName < 0;
}
void TreeModel::order(std::vector<Node *> &rows) {
    std::sort(rows.begin(), rows.end(), [this](const Node *a, const Node *b) { return before(a, b); });
    for (size_t i = 0; i < rows.size(); ++i)
        rows[i]->row = uint32_t(i);
}

void TreeModel::sync() {
    if (!session->root())
        return;
    fetchMore(index(0, 0)); // the scanned place is always open
    // New children first ...
    std::vector<Node *> folders;
    for (const auto &[n, rows] : shown)
        folders.push_back(n);
    for (Node *n : folders) {
        const auto it = shown.find(n);
        if (it == shown.end() || n->dir->children.size() <= it->second.size())
            continue;
        std::vector<Node *> &rows = it->second, fresh;
        // Children only get appended between two syncs, or replaced as a whole after a refresh.
        std::unordered_map<const Node *, bool> have;
        for (const Node *r : rows)
            have.emplace(r, true);
        for (Node *c : n->dir->children)
            if (!have.count(c))
                fresh.push_back(c);
        if (fresh.empty())
            continue;
        const int from = int(rows.size());
        beginInsertRows(n == session->root() ? index(0, 0) : createIndex(int(n->row), 0, n), from, from + int(fresh.size()) - 1);
        for (Node *c : fresh) {
            c->row = uint32_t(rows.size());
            rows.push_back(c);
        }
        endInsertRows();
    }
    // ... then the order, as sizes have grown.
    sort(sortColumn, descending ? Qt::DescendingOrder : Qt::AscendingOrder);
    if (session->root())
        emit dataChanged(index(0, 0), index(0, ColumnCount - 1));
}

void TreeModel::sort(int column, Qt::SortOrder o) {
    sortColumn = column;
    descending = o == Qt::DescendingOrder;
    if (shown.empty())
        return;
    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    const QModelIndexList old = persistentIndexList();
    for (auto &[n, rows] : shown)
        order(rows);
    QModelIndexList now;
    for (const QModelIndex &i : old) {
        Node *n = node(i);
        now << (n->has(Gone) ? QModelIndex() : createIndex(n->parent ? int(n->row) : 0, i.column(), n));
    }
    changePersistentIndexList(old, now);
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
}

QString TreeModel::nameOf(const Node *n) {
    switch (n->kind) {
    case Kind::Places: return tr("Selected places");
    case Kind::Group: return tr("‹files here›");
    case Kind::Free: return tr("‹free space›");
    case Kind::Unknown: return tr("‹not accounted for›");
    default: return QString::fromUtf8(n->name);
    }
}
QString TreeModel::stateOf(const Node *n) {
    QStringList l;
    if (n->has(ReadError))
        l << tr("could not be read");
    if (n->has(Unfinished))
        l << tr("not scanned: the scan was stopped");
    if (n->has(NotEntered))
        l << tr("another file system, not part of this scan");
    if (n->has(LinkCopy))
        l << tr("another name of a file that is already counted");
    if (n->has(Sparse))
        l << tr("sparse: takes less room than its size");
    if (n->dir && n->dir->errors && !n->has(ReadError))
        l << tr("%n folder(s) inside could not be read", nullptr, int(n->dir->errors));
    return l.join("; ");
}
double TreeModel::share(const Node *n, const Node *whole) {
    const Basis b = Settings::get().basis;
    const int64_t w = whole ? Tree::weight(whole, b) : 0;
    return w > 0 ? double(Tree::weight(n, b)) / double(w) : n == whole ? 1 : 0;
}
QString TreeModel::text(const Node *n, int column) {
    const bool real = n->isReal();
    switch (column) {
    case Name: return nameOf(n);
    case Disk: return format::size(n->alloc);
    case Size: return format::size(n->size);
    case Items: return n->dir ? format::count(n->dir->files + n->dir->dirs) : QString();
    case Files: return n->dir ? format::count(n->dir->files) : QString();
    case Folders: return n->dir ? format::count(n->dir->dirs) : QString();
    case Changed: return format::date(n->time);
    case Mode: return real ? format::mode(n->mode) : QString();
    case Owner: return real ? format::user(n->uid) : QString();
    case GroupName: return real ? format::group(n->gid) : QString();
    case Links: return n->isFileLike() ? format::count(n->links) : QString();
    case Inode: return real && n->ino ? QString::number(n->ino) : QString();
    }
    return {};
}
QVariant TreeModel::iconOf(const Node *n) {
    switch (n->kind) {
    case Kind::Places: return theme::icon("places");
    case Kind::Root: return theme::icon(n->has(MountPoint) ? "disk" : "folder-open");
    case Kind::Group: return theme::icon("files");
    case Kind::Free: return theme::icon("free");
    case Kind::Unknown: return theme::icon("unknown");
    case Kind::Dir: return n->has(NotEntered) ? theme::icon("disk") : theme::fileIcon({}, true);
    case Kind::Link: return theme::icon("link");
    default: break;
    }
    const char *dot = strrchr(n->name, '.');
    return theme::fileIcon(dot && dot != n->name && strlen(dot) < 12 ? QString::fromUtf8(dot).toLower() : QString(), false);
}

QVariant TreeModel::data(const QModelIndex &i, int role) const {
    const Node *n = node(i);
    if (!n)
        return {};
    const Node *whole = Settings::get().percentOfAll || !n->parent ? session->root() : n->parent;
    switch (role) {
    case Qt::DisplayRole:
        if (i.column() == Share)
            return {};
        if (i.column() == Percent)
            return n->has(LinkCopy) ? QString() : format::percent(share(n, whole));
        return text(n, i.column());
    case Qt::DecorationRole: return i.column() == Name ? iconOf(n) : QVariant();
    case Qt::TextAlignmentRole:
        return int((i.column() == Name || i.column() == Changed || (i.column() >= Mode && i.column() <= GroupName) ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
    case Qt::ForegroundRole:
        if (n->has(ReadError) || n->has(Unfinished))
            return theme::warning();
        if (n->has(LinkCopy) || n->has(NotEntered) || n->kind == Kind::Group || n->kind == Kind::Free || n->kind == Kind::Unknown)
            return theme::quiet();
        return {};
    case Qt::ToolTipRole: {
        if (i.column() == Disk || i.column() == Size)
            return format::bytes(i.column() == Disk ? n->alloc : n->size);
        const QString s = stateOf(n);
        if (i.column() != Name)
            return s.isEmpty() ? QVariant() : s;
        return QString::fromUtf8(Tree::path(n)) + (s.isEmpty() ? "" : "\n" + s);
    }
    case ShareRole: return share(n, whole);
    case LevelRole: {
        int d = 0;
        for (const Node *p = n->parent; p; p = p->parent)
            d += p->kind != Kind::Group;
        return d;
    }
    case BusyRole: return n->dir && n->dir->pending > 0;
    case NodeRole: return QVariant::fromValue(static_cast<void *>(const_cast<Node *>(n)));
    }
    return {};
}
QVariant TreeModel::headerData(int c, Qt::Orientation o, int role) const {
    if (o != Qt::Horizontal)
        return {};
    static const char *const names[] = {QT_TR_NOOP("Name"), QT_TR_NOOP("Share"), QT_TR_NOOP("Percent"), QT_TR_NOOP("On disk"), QT_TR_NOOP("Size"), QT_TR_NOOP("Items"),
                                        QT_TR_NOOP("Files"), QT_TR_NOOP("Folders"), QT_TR_NOOP("Last change"), QT_TR_NOOP("Permissions"), QT_TR_NOOP("Owner"),
                                        QT_TR_NOOP("Group"), QT_TR_NOOP("Links"), QT_TR_NOOP("Inode")};
    if (role == Qt::DisplayRole && c < ColumnCount)
        return tr(names[c]);
    if (role == Qt::ToolTipRole) {
        if (c == Disk)
            return tr("The room it takes on the disk");
        if (c == Size)
            return tr("The length of the content, as programs see it");
        if (c == Changed)
            return tr("For folders: the newest change anywhere inside");
    }
    return {};
}
Qt::ItemFlags TreeModel::flags(const QModelIndex &i) const {
    const Node *n = node(i);
    if (!n)
        return {};
    return Qt::ItemIsEnabled | Qt::ItemIsSelectable | (n->isReal() ? Qt::ItemIsDragEnabled : Qt::NoItemFlags);
}
QMimeData *TreeModel::mimeData(const QModelIndexList &l) const {
    QList<QUrl> urls;
    for (const QModelIndex &i : l)
        if (i.column() == Name && node(i)->isReal())
            urls << QUrl::fromLocalFile(QFile::decodeName(Tree::path(node(i))));
    auto *m = new QMimeData;
    m->setUrls(urls);
    return m;
}

void ShareDelegate::paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &i) const {
    QStyleOptionViewItem o = opt;
    initStyleOption(&o, i);
    o.text.clear();
    o.widget->style()->drawControl(QStyle::CE_ItemViewItem, &o, p, o.widget);
    const Settings &s = Settings::get();
    const int level = i.data(TreeModel::LevelRole).toInt();
    const double share = std::clamp(i.data(TreeModel::ShareRole).toDouble(), 0.0, 1.0);
    QRectF r = QRectF(opt.rect).adjusted(4 + std::min(level, 8) * 5, 3.5, -4, -3.5);
    if (r.width() < 6)
        return;
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    QColor track = opt.palette.color(QPalette::Text);
    track.setAlpha(theme::dark() ? 28 : 20);
    p->setPen(Qt::NoPen);
    p->setBrush(track);
    p->drawRoundedRect(r, 2.5, 2.5);
    const QColor c = s.levels[level % s.levels.size()];
    if (share > 0) {
        p->setBrush(theme::dark() ? c.lighter(115) : c);
        p->drawRoundedRect(QRectF(r.x(), r.y(), std::max(2.0, r.width() * share), r.height()), 2.5, 2.5);
    }
    if (i.data(TreeModel::BusyRole).toBool()) {
        // A light sweeps along the track while the folder is being read.
        const double t = double(QDateTime::currentMSecsSinceEpoch() % 1600) / 1600, w = r.width() * 0.28, x = r.x() - w + (r.width() + w) * t;
        QLinearGradient g(x, 0, x + w, 0);
        QColor glow = theme::dark() ? QColor(255, 255, 255) : c.lighter(150);
        glow.setAlpha(0);
        g.setColorAt(0, glow);
        glow.setAlpha(150);
        g.setColorAt(0.7, glow);
        glow.setAlpha(0);
        g.setColorAt(1, glow);
        p->setBrush(g);
        p->drawRoundedRect(r, 2.5, 2.5);
    }
    p->restore();
}
