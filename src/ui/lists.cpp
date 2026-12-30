#include "lists.h"
#include "core/filter.h"
#include "core/format.h"
#include "core/fsops.h"
#include "settings.h"
#include "theme.h"
#include "treemodel.h"
#include <QDateTime>
#include <QEvent>
#include <QFile>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLocale>
#include <QMenu>
#include <QScrollBar>
#include <QVBoxLayout>
#include <algorithm>
#include <cstring>
#include <ctime>
#include <set>

void setUpHeader(QTreeView *v, const QString &key, const QList<int> &hidden, const QList<std::pair<int, int>> &widths, int sortBy, Qt::SortOrder order) {
    QHeaderView *h = v->header();
    h->setSectionsMovable(true);
    h->setStretchLastSection(false);
    h->setMinimumSectionSize(30);
    QSettings &s = Settings::get().store();
    if (!h->restoreState(s.value("columns/" + key).toByteArray())) {
        for (const auto &[c, w] : widths)
            h->resizeSection(c, w);
        for (const int c : hidden)
            h->hideSection(c);
        h->setSortIndicator(sortBy, order);
    }
    v->sortByColumn(h->sortIndicatorSection(), h->sortIndicatorOrder());
    h->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(h, &QHeaderView::customContextMenuRequested, v, [v, h](const QPoint &p) {
        QMenu m;
        for (int c = 0; c < h->count(); ++c) {
            QAction *a = m.addAction(v->model()->headerData(c, Qt::Horizontal).toString());
            a->setCheckable(true);
            a->setChecked(!h->isSectionHidden(c));
            a->setEnabled(c > 0); // the name stays
            QObject::connect(a, &QAction::toggled, v, [v, h, c](bool on) {
                h->setSectionHidden(c, !on);
                if (on && h->sectionSize(c) < 40)
                    v->resizeColumnToContents(c);
            });
        }
        m.addSeparator();
        QObject::connect(m.addAction(QObject::tr("Fit widths to content")), &QAction::triggered, v, [v, h] {
            for (int c = 0; c < h->count(); ++c)
                if (!h->isSectionHidden(c))
                    v->resizeColumnToContents(c);
        });
        m.exec(h->mapToGlobal(p));
    });
}
void saveHeader(QTreeView *v, const QString &key) {
    Settings::get().store().setValue("columns/" + key, v->header()->saveState());
}

static QString folderText(const Node *n) {
    const Node *f = Tree::folderOf(const_cast<Node *>(n));
    return f ? QString::fromUtf8(Tree::path(f)) : QString();
}

// ---- flat lists of items

NodeList::NodeList(Session *s, QObject *parent) : QAbstractTableModel(parent), session(s) {
    connect(s, &Session::aboutToReset, this, [this] { set({}); });
    connect(s, &Session::removed, this, &NodeList::dropGone);
}
void NodeList::set(std::vector<Node *> n) {
    beginResetModel();
    rows = std::move(n);
    arrange();
    endResetModel();
}
void NodeList::append(const std::vector<Node *> &n) {
    beginResetModel();
    rows.insert(rows.end(), n.begin(), n.end());
    arrange();
    endResetModel();
}
void NodeList::dropGone() {
    if (std::none_of(rows.begin(), rows.end(), [](Node *n) { return n->has(Gone); }))
        return;
    beginResetModel();
    std::erase_if(rows, [](Node *n) { return n->has(Gone); });
    endResetModel();
}
void NodeList::arrange() {
    // Texts are made once per item, not once per comparison.
    if (sortColumn == Name || sortColumn == Folder || sortColumn == Owner) {
        std::vector<std::pair<QString, Node *>> t;
        t.reserve(rows.size());
        for (Node *n : rows)
            t.emplace_back((sortColumn == Name ? QString::fromUtf8(n->name) : sortColumn == Folder ? folderText(n) : format::user(n->uid)).toCaseFolded(), n);
        std::stable_sort(t.begin(), t.end(), [this](const auto &a, const auto &b) { return descending ? b.first < a.first : a.first < b.first; });
        for (size_t i = 0; i < t.size(); ++i)
            rows[i] = t[i].second;
        return;
    }
    const auto value = [this](const Node *n) -> int64_t {
        switch (sortColumn) {
        case Disk: return n->alloc;
        case Size: return n->size;
        case Mode: return n->mode & 07777;
        default: return n->time;
        }
    };
    std::stable_sort(rows.begin(), rows.end(), [&](const Node *a, const Node *b) { return descending ? value(a) > value(b) : value(a) < value(b); });
}
void NodeList::sort(int column, Qt::SortOrder o) {
    beginResetModel();
    sortColumn = column;
    descending = o == Qt::DescendingOrder;
    arrange();
    endResetModel();
}
QVariant NodeList::data(const QModelIndex &i, int role) const {
    if (!i.isValid() || size_t(i.row()) >= rows.size())
        return {};
    const Node *n = rows[size_t(i.row())];
    switch (role) {
    case Qt::DisplayRole:
        switch (i.column()) {
        case Name: return TreeModel::nameOf(n);
        case Folder: return folderText(n);
        case Disk: return format::size(n->alloc);
        case Size: return format::size(n->size);
        case Changed: return format::date(n->time);
        case Owner: return format::user(n->uid);
        case Mode: return format::mode(n->mode);
        }
        return {};
    case Qt::DecorationRole: return i.column() == Name ? TreeModel::iconOf(n) : QVariant();
    case Qt::TextAlignmentRole: return int((i.column() == Disk || i.column() == Size ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    case Qt::ToolTipRole: return i.column() == Disk ? format::bytes(n->alloc) : i.column() == Size ? format::bytes(n->size) : QString::fromUtf8(Tree::path(n));
    case TreeModel::NodeRole: return QVariant::fromValue(static_cast<void *>(const_cast<Node *>(n)));
    }
    return {};
}
QVariant NodeList::headerData(int s, Qt::Orientation o, int role) const {
    if (o != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    const QString names[] = {tr("Name"), tr("Folder"), tr("On disk"), tr("Size"), tr("Last change"), tr("Owner"), tr("Permissions")};
    return s < ColumnCount ? names[s] : QVariant();
}

// ---- shared behaviour

ListPane::ListPane(Session *s, const QString &k, QWidget *parent) : QWidget(parent), session(s), table(new QTreeView), key(k) {
    auto *l = new QVBoxLayout(this);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(0);
    table->setRootIsDecorated(false);
    table->setUniformRowHeights(true);
    table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table->setAllColumnsShowFocus(true);
    table->setSortingEnabled(true);
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    table->setFrameShape(QFrame::NoFrame);
}
void ListPane::ready(QAbstractItemModel *m, const QList<int> &hidden, const QList<std::pair<int, int>> &widths, int sortBy, Qt::SortOrder order) {
    table->setModel(m);
    setUpHeader(table, key, hidden, widths, sortBy, order);
    layout()->addWidget(table);
    const auto nodeOf = [](const QModelIndex &i) { return static_cast<Node *>(i.data(TreeModel::NodeRole).value<void *>()); };
    connect(table->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this, nodeOf] {
        std::vector<Node *> n;
        for (const QModelIndex &i : table->selectionModel()->selectedRows())
            if (Node *x = nodeOf(i))
                n.push_back(x);
        if (!n.empty())
            session->select(n, this);
    });
    connect(table, &QTreeView::customContextMenuRequested, this, [this, nodeOf](const QPoint &p) {
        if (nodeOf(table->indexAt(p)))
            emit menuWanted(table->viewport()->mapToGlobal(p));
    });
    connect(table, &QTreeView::doubleClicked, this, [this, nodeOf](const QModelIndex &i) {
        if (Node *n = nodeOf(i))
            emit reveal(n);
    });
}
void ListPane::changeEvent(QEvent *e) {
    if (e->type() == QEvent::PaletteChange)
        table->viewport()->update();
    QWidget::changeEvent(e);
}

static QWidget *bar(QWidget *parent, const QList<QWidget *> &widgets, int stretchAfter = -1) {
    auto *w = new QWidget(parent);
    auto *l = new QHBoxLayout(w);
    l->setContentsMargins(6, 4, 6, 4);
    for (int i = 0; i < widgets.size(); ++i)
        l->addWidget(widgets[i], i == stretchAfter ? 1 : 0);
    if (stretchAfter < 0)
        l->addStretch();
    parent->layout()->addWidget(w);
    return w;
}

// ---- largest files

LargestPane::LargestPane(Session *s, QWidget *parent) : ListPane(s, "largest", parent), model(new NodeList(s, this)), info(new QLabel) {
    bar(this, {info});
    ready(model, {NodeList::Owner, NodeList::Mode}, {{0, 260}, {1, 340}, {2, 85}, {3, 85}, {4, 125}}, NodeList::Disk);
    connect(s, &Session::contentChanged, this, &LargestPane::restart);
}
void LargestPane::restart() {
    if (later(this))
        return;
    if (!session->root() || session->scanning())
        return info->setText(session->scanning() ? tr("Listed when the scan is done.") : QString());
    const Basis b = Settings::get().basis;
    const size_t most = size_t(Settings::get().largestCount);
    // A heap of the largest so far, its smallest on top.
    std::vector<Node *> heap;
    const auto more = [b](const Node *x, const Node *y) { return Tree::weight(x, b) > Tree::weight(y, b); };
    Tree::walk(session->root(), [&](Node *n) {
        if (n->kind != Kind::File || n->has(LinkCopy))
            return true;
        if (heap.size() == most) {
            if (!more(n, heap.front()))
                return true;
            std::pop_heap(heap.begin(), heap.end(), more);
            heap.pop_back();
        }
        heap.push_back(n);
        std::push_heap(heap.begin(), heap.end(), more);
        return true;
    });
    int64_t sum = 0;
    for (const Node *n : heap)
        sum += Tree::weight(n, b);
    info->setText(tr("The %1 largest files take %2, %3 of the scan.").arg(format::count(heap.size()), format::size(sum), format::percent(double(sum) / double(std::max<int64_t>(1, Tree::weight(session->root(), b))))));
    model->set(std::move(heap));
}

// ---- search

SearchPane::SearchPane(Session *s, QWidget *parent)
    : ListPane(s, "search", parent), model(new NodeList(s, this)), text(new QLineEdit), least(new QLineEdit), most(new QLineEdit), mode(new QComboBox), kind(new QComboBox),
      owner(new QComboBox), sensitive(new QCheckBox(tr("Match case"))), info(new QLabel) {
    text->setPlaceholderText(tr("Name, for example *.iso or holiday"));
    text->setClearButtonEnabled(true);
    mode->addItems({tr("Name contains, or * ?"), tr("Regular expression"), tr("Regular expression, whole path")});
    kind->addItems({tr("Files and folders"), tr("Files"), tr("Folders"), tr("Links")});
    owner->addItem(tr("Any owner"));
    least->setPlaceholderText(tr("from, e.g. 100 MB"));
    most->setPlaceholderText(tr("to"));
    least->setMaximumWidth(130);
    most->setMaximumWidth(100);
    auto *run = new QPushButton(tr("Search"));
    run->setIcon(theme::icon("search"));
    bar(this, {text, mode, sensitive, run}, 0);
    bar(this, {kind, owner, new QLabel(tr("Size")), least, most, info}, 5);
    info->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    ready(model, {NodeList::Mode}, {{0, 240}, {1, 280}, {2, 85}, {3, 85}, {4, 125}, {5, 80}}, NodeList::Disk);
    connect(run, &QPushButton::clicked, this, &SearchPane::find);
    for (QLineEdit *e : {text, least, most})
        connect(e, &QLineEdit::returnPressed, this, &SearchPane::find);
    connect(s, &Session::contentChanged, this, [this] {
        if (searched && !session->scanning())
            find(); // the results stay right after a refresh
    });
}
void SearchPane::focusInput() {
    text->setFocus();
    text->selectAll();
}
void SearchPane::searchFor(const QString &p) {
    text->setText(p);
    mode->setCurrentIndex(0);
    kind->setCurrentIndex(1);
    owner->setCurrentIndex(0);
    least->clear();
    most->clear();
    find();
}
void SearchPane::restart() {
    if (later(this))
        return;
    const QVariant chosen = owner->currentData();
    owner->clear();
    owner->addItem(tr("Any owner"));
    if (!session->root() || session->scanning()) {
        info->clear();
        return;
    }
    std::set<uint32_t> ids;
    Tree::walk(session->root(), [&](Node *n) {
        if (n->isReal())
            ids.insert(n->uid);
        return true;
    });
    for (const uint32_t id : ids)
        owner->addItem(format::user(id), id);
    owner->setCurrentIndex(std::max(0, owner->findData(chosen)));
    if (searched)
        find();
}
void SearchPane::find() {
    if (!session->root())
        return;
    const auto complain = [this](const QString &t) {
        info->setText("<span style='color:" + theme::warning().name() + "'>" + t.toHtmlEscaped() + "</span>");
    };
    bool ok1 = true, ok2 = true;
    const int64_t lo = least->text().trimmed().isEmpty() ? 0 : format::parseSize(least->text(), &ok1);
    const int64_t hi = most->text().trimmed().isEmpty() ? INT64_MAX : format::parseSize(most->text(), &ok2);
    if (!ok1 || !ok2)
        return complain(tr("Write sizes like 500 KB or 1.5 GB."));
    const int how = mode->currentIndex();
    const QString p = text->text();
    // Plain words match anywhere in the name; with * or ? the pattern stands for the whole name.
    const QRegularExpression re = patternToRegex(p, how > 0, sensitive->isChecked(), p.contains('*') || p.contains('?'));
    if (!re.isValid())
        return complain(re.errorString());
    re.optimize();
    const int what = kind->currentIndex();
    const QVariant who = owner->currentData();
    const Basis b = Settings::get().basis;
    std::vector<Node *> hits;
    int64_t sum = 0;
    Tree::walk(session->root(), [&](Node *n) {
        if (!n->isReal())
            return true;
        if ((what == 1 && n->kind != Kind::File) || (what == 2 && !n->isFolder()) || (what == 3 && n->kind != Kind::Link))
            return true;
        const int64_t size = b == Basis::Disk ? n->alloc : n->size;
        if (size < lo || size > hi || (who.isValid() && n->uid != who.toUInt()))
            return true;
        if (!p.isEmpty() && !re.match(how == 2 ? QString::fromUtf8(Tree::path(n)) : QString::fromUtf8(n->name)).hasMatch())
            return true;
        hits.push_back(n);
        if (!n->isFolder())
            sum += Tree::weight(n, b); // folders would count their files twice
        return true;
    });
    searched = true;
    info->setText(tr("%1 found, files take %2").arg(format::count(hits.size()), format::size(sum)));
    emit found(int(hits.size()));
    model->set(std::move(hits));
}

// ---- duplicates

void DupeModel::clear() {
    beginResetModel();
    groups.clear();
    endResetModel();
}
void DupeModel::add(std::vector<DupeGroup> more) {
    if (more.empty())
        return;
    beginResetModel();
    for (DupeGroup &g : more)
        groups.push_back(std::move(g));
    arrange();
    endResetModel();
}
void DupeModel::dropGone() {
    beginResetModel();
    for (DupeGroup &g : groups)
        std::erase_if(g.files, [](Node *n) { return n->has(Gone); });
    std::erase_if(groups, [](const DupeGroup &g) { return g.files.size() < 2; });
    endResetModel();
}
int64_t DupeModel::wasted() const {
    int64_t s = 0;
    for (const DupeGroup &g : groups)
        s += g.size * int64_t(g.files.size() - 1);
    return s;
}
void DupeModel::arrange() {
    const auto key = [this](const DupeGroup &g) -> int64_t {
        switch (sortColumn) {
        case Copies: return int64_t(g.files.size());
        case Size: return g.size;
        case Changed: {
            int64_t t = 0;
            for (const Node *n : g.files)
                t = std::max(t, n->time);
            return t;
        }
        default: return g.size * int64_t(g.files.size() - 1);
        }
    };
    std::stable_sort(groups.begin(), groups.end(), [&](const DupeGroup &a, const DupeGroup &b) {
        if (sortColumn == Name || sortColumn == Folder || sortColumn == HashText) {
            const int c = sortColumn == HashText ? a.hash.compare(b.hash)
                          : sortColumn == Name   ? QString::fromUtf8(a.files[0]->name).compare(QString::fromUtf8(b.files[0]->name), Qt::CaseInsensitive)
                                                 : folderText(a.files[0]).compare(folderText(b.files[0]), Qt::CaseInsensitive);
            return descending ? c > 0 : c < 0;
        }
        return descending ? key(a) > key(b) : key(a) < key(b);
    });
}
void DupeModel::sort(int column, Qt::SortOrder o) {
    beginResetModel();
    sortColumn = column;
    descending = o == Qt::DescendingOrder;
    arrange();
    endResetModel();
}
// The internal id is 0 for a group and the group's number + 1 for a file in it.
QModelIndex DupeModel::index(int row, int column, const QModelIndex &parent) const {
    if (row < 0 || column < 0 || column >= ColumnCount)
        return {};
    if (!parent.isValid())
        return size_t(row) < groups.size() ? createIndex(row, column, quintptr(0)) : QModelIndex();
    if (parent.internalId() || size_t(row) >= groups[size_t(parent.row())].files.size())
        return {};
    return createIndex(row, column, quintptr(parent.row() + 1));
}
QModelIndex DupeModel::parent(const QModelIndex &i) const {
    return i.isValid() && i.internalId() ? createIndex(int(i.internalId() - 1), 0, quintptr(0)) : QModelIndex();
}
int DupeModel::rowCount(const QModelIndex &p) const {
    if (!p.isValid())
        return int(groups.size());
    return p.internalId() || p.column() ? 0 : int(groups[size_t(p.row())].files.size());
}
Node *DupeModel::node(const QModelIndex &i) const {
    return i.isValid() && i.internalId() ? groups[size_t(i.internalId() - 1)].files[size_t(i.row())] : nullptr;
}
const DupeGroup *DupeModel::group(const QModelIndex &i) const {
    return i.isValid() ? &groups[i.internalId() ? size_t(i.internalId() - 1) : size_t(i.row())] : nullptr;
}
QVariant DupeModel::data(const QModelIndex &i, int role) const {
    if (!i.isValid())
        return {};
    const DupeGroup &g = *group(i);
    const Node *n = node(i);
    switch (role) {
    case Qt::DisplayRole:
        switch (i.column()) {
        case Name: return n ? QString::fromUtf8(n->name) : QString::fromUtf8(g.files[0]->name) + (g.probable ? tr("  (probably the same)") : QString());
        case Folder: return n ? folderText(n) : QString();
        case Copies: return n ? QString() : format::count(g.files.size());
        case Size: return format::size(g.size);
        case Wasted: return n ? QString() : format::size(g.size * int64_t(g.files.size() - 1));
        case Changed: return n ? format::date(n->time) : QString();
        case HashText: return n ? QString() : QString::fromLatin1(g.hash);
        }
        return {};
    case Qt::DecorationRole: return i.column() ? QVariant() : n ? TreeModel::iconOf(n) : QVariant(theme::icon("copies"));
    case Qt::TextAlignmentRole: return int((i.column() >= Copies && i.column() <= Wasted ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    case Qt::ToolTipRole: return n ? QString::fromUtf8(Tree::path(n)) : g.probable ? tr("Only samples of these large files were compared.") : QString();
    case TreeModel::NodeRole: return QVariant::fromValue(static_cast<void *>(const_cast<Node *>(n)));
    }
    return {};
}
QVariant DupeModel::headerData(int s, Qt::Orientation o, int role) const {
    if (o != Qt::Horizontal)
        return {};
    const QString names[] = {tr("Name"), tr("Folder"), tr("Copies"), tr("Size"), tr("Could be saved"), tr("Last change"), tr("Checksum")};
    if (role == Qt::ToolTipRole && s == Wasted)
        return tr("The size of all copies but one");
    return role == Qt::DisplayRole && s < ColumnCount ? names[s] : QVariant();
}

DupePane::DupePane(Session *s, QWidget *parent)
    : ListPane(s, "dupes", parent), dupes(new DupeModel(this)), go(new QPushButton), extras(new QToolButton), link(new QToolButton), share(new QToolButton), bar(new QProgressBar), info(new QLabel) {
    extras->setText(tr("Select extra copies"));
    extras->setToolTip(tr("Selects every copy but the first in the chosen groups, or in all groups if none is chosen. Nothing is deleted yet."));
    link->setText(tr("Replace by hard links"));
    link->setToolTip(tr("Copies become further names of one file and take no more room. Changing one then changes all."));
    share->setText(tr("Share blocks"));
    share->setToolTip(tr("Copies stay separate files but use the same blocks on the disk until one is changed. Needs btrfs, XFS or bcachefs."));
    auto *save = new QToolButton;
    save->setText(tr("Save…"));
    for (QToolButton *b : {extras, link, share, save})
        b->setAutoRaise(true);
    bar->setMaximumWidth(180);
    ::bar(this, {go, bar, extras, link, share, save, info}, 6);
    info->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    table->setRootIsDecorated(true);
    ready(dupes, {DupeModel::HashText}, {{0, 260}, {1, 280}, {2, 60}, {3, 85}, {4, 85}, {5, 125}, {6, 260}}, DupeModel::Wasted);
    timer.setInterval(250);
    connect(&timer, &QTimer::timeout, this, &DupePane::tick);
    connect(go, &QPushButton::clicked, this, [this] { finder ? stop() : start(); });
    connect(save, &QToolButton::clicked, this, &DupePane::saveWanted);
    connect(s, &Session::aboutToReset, this, [this] {
        finder.reset();
        timer.stop();
        dupes->clear();
    });
    connect(s, &Session::removed, this, [this] { dupes->dropGone(); });
    connect(extras, &QToolButton::clicked, this, [this] {
        std::vector<Node *> n;
        for (const DupeGroup *g : chosenGroups())
            n.insert(n.end(), g->files.begin() + 1, g->files.end());
        session->select(n, this);
        info->setText(tr("%1 copies selected").arg(format::count(n.size())));
    });
    const auto pass = [this](bool shareThem) {
        std::vector<std::vector<Node *>> g;
        for (const DupeGroup *d : chosenGroups())
            g.push_back(d->files);
        if (!g.empty())
            emit linkWanted(g, shareThem);
    };
    connect(link, &QToolButton::clicked, this, [pass] { pass(false); });
    connect(share, &QToolButton::clicked, this, [pass] { pass(true); });
    restart();
}
std::vector<const DupeGroup *> DupePane::chosenGroups() const {
    std::vector<const DupeGroup *> out;
    for (const QModelIndex &i : table->selectionModel()->selectedRows()) {
        const DupeGroup *g = dupes->group(i);
        if (std::find(out.begin(), out.end(), g) == out.end())
            out.push_back(g);
    }
    if (out.empty())
        for (const DupeGroup &g : dupes->all())
            out.push_back(&g);
    return out;
}
void DupePane::restart() {
    const bool usable = session->root() && !session->scanning() && !session->fromFile();
    go->setEnabled(usable);
    go->setText(finder ? tr("Stop") : tr("Find duplicates"));
    bar->setVisible(finder != nullptr);
    const bool any = !dupes->all().empty() && !finder;
    for (QToolButton *b : {extras, link, share})
        b->setEnabled(any);
    share->setVisible(usable && fsops::canShareBlocks(Tree::path(session->tree()->places().front())));
    if (!finder && usable && dupes->all().empty())
        info->setText(tr("Compares the content of files that have the same size."));
}
void DupePane::start() {
    if (!session->root() || session->scanning() || session->fromFile())
        return;
    dupes->clear();
    DupeOptions o = Settings::get().dupes;
    finder = std::make_unique<DupeFinder>(*session->tree(), session->root(), o);
    finder->start();
    timer.start();
    restart();
}
void DupePane::stop() {
    if (!finder)
        return;
    finder->cancel();
    finder->wait();
    tick();
}
void DupePane::tick() {
    if (!finder)
        return;
    const auto p = finder->progress();
    dupes->add(finder->take());
    bar->setRange(0, 1000);
    bar->setValue(p.bytesTotal ? int(1000.0 * double(p.bytesDone) / double(p.bytesTotal)) : 1000);
    QString t = tr("%1 groups, %2 could be saved").arg(format::count(dupes->all().size()), format::size(dupes->wasted()));
    if (!p.done)
        t += tr(" so far; %1 of %2 read").arg(format::size(p.bytesDone), format::size(p.bytesTotal));
    else if (p.unreadable)
        t += tr("; %1 files couldn't be read").arg(format::count(p.unreadable));
    if (p.done) {
        finder.reset();
        timer.stop();
        restart();
    }
    info->setText(t);
}

// ---- permissions

void PermModel::clear() {
    beginResetModel();
    rows.clear();
    endResetModel();
}
void PermModel::add(std::vector<PermEntry> more) {
    if (more.empty())
        return;
    beginInsertRows({}, int(rows.size()), int(rows.size() + more.size()) - 1);
    rows.insert(rows.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
    endInsertRows();
}
void PermModel::dropGone() {
    beginResetModel();
    std::erase_if(rows, [](const PermEntry &e) { return e.node->has(Gone); });
    endResetModel();
}
QVariant PermModel::data(const QModelIndex &i, int role) const {
    if (!i.isValid())
        return {};
    const PermEntry &e = rows[size_t(i.row())];
    switch (role) {
    case Qt::DisplayRole:
        switch (i.column()) {
        case Name: return TreeModel::nameOf(e.node);
        case Folder: return folderText(e.node);
        case Mode: return format::mode(e.mode);
        case Octal: return format::octal(e.mode);
        case Owner: return format::user(e.uid);
        case Group: return format::group(e.gid);
        case Acl: return e.acl;
        case Notes: return permNotes(e.notes);
        }
        return {};
    case Qt::DecorationRole: return i.column() == Name ? TreeModel::iconOf(e.node) : QVariant();
    case Qt::ForegroundRole: return i.column() == Notes ? QVariant(theme::warning()) : QVariant();
    case Qt::ToolTipRole: return i.column() == Acl ? e.acl : QString::fromUtf8(Tree::path(e.node));
    case TreeModel::NodeRole: return QVariant::fromValue(static_cast<void *>(e.node));
    }
    return {};
}
QVariant PermModel::headerData(int s, Qt::Orientation o, int role) const {
    if (o != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    const QString names[] = {tr("Name"), tr("Folder"), tr("Permissions"), tr("Octal"), tr("Owner"), tr("Group"), tr("Access list"), tr("Worth knowing")};
    return s < ColumnCount ? names[s] : QVariant();
}
void PermModel::sort(int column, Qt::SortOrder o) {
    beginResetModel();
    std::vector<std::pair<QString, size_t>> t;
    for (size_t r = 0; r < rows.size(); ++r)
        t.emplace_back(data(index(int(r), column), Qt::DisplayRole).toString().toCaseFolded(), r);
    std::stable_sort(t.begin(), t.end(), [o](const auto &a, const auto &b) { return o == Qt::AscendingOrder ? a.first < b.first : b.first < a.first; });
    std::vector<PermEntry> next;
    next.reserve(rows.size());
    for (const auto &[_, r] : t)
        next.push_back(std::move(rows[r]));
    rows = std::move(next);
    endResetModel();
}

PermPane::PermPane(Session *s, QWidget *parent)
    : ListPane(s, "perms", parent), model(new PermModel(this)), go(new QPushButton), files(new QCheckBox(tr("Files too"))), different(new QCheckBox(tr("Only what differs from its folder"))), info(new QLabel) {
    auto *save = new QToolButton;
    save->setText(tr("Save…"));
    save->setAutoRaise(true);
    bar(this, {go, different, files, save, info}, 4);
    info->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    ready(model, {PermModel::Octal}, {{0, 200}, {1, 260}, {2, 90}, {4, 80}, {5, 80}, {6, 100}, {7, 220}}, PermModel::Folder, Qt::AscendingOrder);
    timer.setInterval(200);
    connect(&timer, &QTimer::timeout, this, &PermPane::tick);
    connect(go, &QPushButton::clicked, this, [this] {
        if (reader) {
            reader->cancel();
            reader->wait();
            tick();
        } else {
            start();
        }
    });
    connect(save, &QToolButton::clicked, this, &PermPane::saveWanted);
    for (QCheckBox *c : {files, different})
        connect(c, &QCheckBox::clicked, this, [this] {
            Settings::get().perms = {files->isChecked(), different->isChecked()};
            if (!model->rows.empty())
                start();
        });
    connect(s, &Session::aboutToReset, this, [this] {
        reader.reset();
        timer.stop();
        model->clear();
    });
    connect(s, &Session::removed, this, [this] { model->dropGone(); });
    settingsChanged();
    restart();
}
void PermPane::settingsChanged() {
    files->setChecked(Settings::get().perms.files);
    different->setChecked(Settings::get().perms.onlyDifferent);
}
void PermPane::restart() {
    go->setEnabled(session->root() && !session->scanning() && !session->fromFile());
    go->setText(reader ? tr("Stop") : tr("Read permissions"));
}
void PermPane::start() {
    if (!session->root() || session->scanning())
        return;
    model->clear();
    reader = std::make_unique<PermReader>(session->root(), Settings::get().perms);
    reader->start();
    timer.start();
    restart();
}
void PermPane::tick() {
    if (!reader)
        return;
    const bool done = reader->done();
    model->add(reader->take());
    info->setText(done ? tr("%1 entries").arg(format::count(model->rows.size())) : tr("%1 of %2 looked at").arg(format::count(reader->looked()), format::count(reader->total())));
    if (done) {
        reader.reset();
        timer.stop();
        restart();
    }
}

// ---- changes

void ChangeModel::clear() {
    beginResetModel();
    rows.clear();
    endResetModel();
}
void ChangeModel::add(const std::vector<Change> &more) {
    if (more.empty())
        return;
    beginInsertRows({}, int(rows.size()), int(rows.size() + more.size()) - 1);
    rows.insert(rows.end(), more.begin(), more.end());
    endInsertRows();
    if (rows.size() > Most) {
        const auto extra = ptrdiff_t(rows.size() - Most * 9 / 10);
        beginRemoveRows({}, 0, int(extra) - 1);
        rows.erase(rows.begin(), rows.begin() + extra);
        endRemoveRows();
    }
}
QVariant ChangeModel::data(const QModelIndex &i, int role) const {
    if (!i.isValid())
        return {};
    const Change &c = rows[size_t(i.row())];
    const auto cut = c.path.lastIndexOf('/');
    if (role == Qt::DisplayRole)
        switch (i.column()) {
        case Time: return QDateTime::fromMSecsSinceEpoch(c.time).toString("HH:mm:ss.zzz");
        case What: return changeName(c.type);
        case Name: return QString::fromUtf8(c.path.mid(cut + 1));
        case Folder: return QString::fromUtf8(c.path.left(std::max<qsizetype>(cut, 1)));
        case Size: return c.size >= 0 ? format::size(c.size) : QString();
        }
    if (role == Qt::DecorationRole && i.column() == Name)
        return theme::fileIcon(c.path.lastIndexOf('.') > cut + 1 ? QString::fromUtf8(c.path.mid(c.path.lastIndexOf('.'))) : QString(), c.folder);
    if (role == Qt::ForegroundRole && i.column() == What)
        return c.type == Change::Deleted || c.type == Change::Lost ? QVariant(theme::warning()) : QVariant();
    if (role == Qt::TextAlignmentRole && i.column() == Size)
        return int(Qt::AlignRight | Qt::AlignVCenter);
    if (role == Qt::ToolTipRole)
        return QString::fromUtf8(c.path);
    return {};
}
QVariant ChangeModel::headerData(int s, Qt::Orientation o, int role) const {
    if (o != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    const QString names[] = {tr("Time"), tr("What happened"), tr("Name"), tr("Folder"), tr("Size")};
    return s < ColumnCount ? names[s] : QVariant();
}

WatchPane::WatchPane(Session *s, QWidget *parent)
    : ListPane(s, "watch", parent), model(new ChangeModel(this)), go(new QPushButton), follow(new QCheckBox(tr("Follow"))), filter(new QLineEdit), info(new QLabel) {
    auto *clear = new QToolButton;
    clear->setText(tr("Clear"));
    clear->setAutoRaise(true);
    follow->setChecked(true);
    follow->setToolTip(tr("Keeps the newest change in view"));
    filter->setPlaceholderText(tr("Only paths matching (regular expression)"));
    filter->setClearButtonEnabled(true);
    bar(this, {go, clear, follow, filter, info}, 3);
    table->setSortingEnabled(false);
    ready(model, {}, {{0, 125}, {1, 90}, {2, 230}, {3, 330}, {4, 85}}, 0);
    connect(go, &QPushButton::clicked, this, &WatchPane::toggle);
    connect(clear, &QToolButton::clicked, this, [this] {
        kept.clear();
        model->clear();
    });
    connect(&watcher, &Watcher::changed, this, &WatchPane::collect);
    connect(filter, &QLineEdit::textChanged, this, [this] {
        const QRegularExpression re(filter->text(), QRegularExpression::CaseInsensitiveOption);
        filter->setStyleSheet(re.isValid() ? QString() : "color:" + theme::warning().name());
        if (!re.isValid())
            return;
        std::vector<Change> fit;
        for (const Change &c : kept)
            if (filter->text().isEmpty() || re.match(QString::fromUtf8(c.path)).hasMatch())
                fit.push_back(c);
        model->clear();
        model->add(fit);
    });
    // Rows here are paths, which may be newer than the scan; a double click finds the nearest known folder.
    connect(table, &QTreeView::doubleClicked, this, [this](const QModelIndex &i) {
        if (!session->tree())
            return;
        QByteArray p = model->rows[size_t(i.row())].path;
        Node *n = nullptr;
        while (!(n = session->tree()->find(p)) && p.lastIndexOf('/') > 0)
            p.truncate(p.lastIndexOf('/'));
        if (n)
            emit reveal(n);
    });
    connect(s, &Session::aboutToReset, this, [this] { watcher.stop(); });
    restart();
}
void WatchPane::restart() {
    go->setEnabled(session->root() && !session->scanning() && !session->fromFile());
    showState();
}
void WatchPane::toggle() {
    if (watcher.running()) {
        watcher.stop();
        return showState();
    }
    if (!go->isEnabled())
        return;
    // Upper folders first: if the system's limit cuts the list short, the deepest ones are left out.
    std::vector<QByteArray> folders;
    std::vector<Node *> level{session->root()}, next;
    while (!level.empty()) {
        next.clear();
        for (Node *n : level) {
            if (n->isFolder() && !n->has(NotEntered))
                folders.push_back(Tree::path(n));
            for (Node *c : n->dir->children)
                if (c->dir && c->kind != Kind::Group)
                    next.push_back(c);
        }
        level.swap(next);
    }
    watcher.start(std::move(folders));
    showState();
    QTimer::singleShot(1500, this, &WatchPane::showState); // the watches are set up by then, or have hit the limit
}
void WatchPane::collect() {
    const auto more = watcher.take();
    kept.insert(kept.end(), more.begin(), more.end());
    if (kept.size() > ChangeModel::Most)
        kept.erase(kept.begin(), kept.begin() + ptrdiff_t(kept.size() - ChangeModel::Most * 9 / 10));
    const QRegularExpression re(filter->text(), QRegularExpression::CaseInsensitiveOption);
    std::vector<Change> fit;
    for (const Change &c : more)
        if (filter->text().isEmpty() || !re.isValid() || re.match(QString::fromUtf8(c.path)).hasMatch())
            fit.push_back(c);
    model->add(fit);
    if (follow->isChecked())
        table->scrollToBottom();
}
void WatchPane::showState() {
    go->setText(watcher.running() ? tr("Stop watching") : tr("Watch for changes"));
    if (watcher.error() && !watcher.running())
        info->setText(tr("Watching couldn't start: %1").arg(format::error(watcher.error())));
    else if (watcher.error())
        info->setText("<span style='color:" + theme::warning().name() + "'>" +
                      tr("Watching %1 of %2 folders: the system allows %3 (fs.inotify.max_user_watches).")
                          .arg(format::count(watcher.watched()), format::count(watcher.wanted()), format::count(uint64_t(Watcher::limit()))) + "</span>");
    else
        info->setText(watcher.running() ? tr("Watching %1 folders").arg(format::count(watcher.watched())) : QString());
}

// ---- costs

const std::vector<CostPane::Age> &CostPane::ages() {
    static const std::vector<Age> a{{QT_TR_NOOP("up to a month"), 30},      {QT_TR_NOOP("1 to 3 months"), 91}, {QT_TR_NOOP("3 to 6 months"), 183}, {QT_TR_NOOP("6 to 12 months"), 365},
                                    {QT_TR_NOOP("1 to 3 years"), 3 * 365}, {QT_TR_NOOP("over 3 years"), 1 << 30}};
    return a;
}
CostPane::CostPane(Session *s, QWidget *parent) : QWidget(parent), session(s), prices(new QTableWidget), plan(new QTableWidget), result(new QLabel), currency(new QLineEdit) {
    bytes.assign(ages().size(), 0);
    files.assign(ages().size(), 0);
    auto *l = new QVBoxLayout(this);
    auto *intro = new QLabel(tr("What this data would cost to keep on rented storage, and what you'd save by moving files that haven't changed for a while to cheaper classes. "
                                "The prices are examples: put in your provider's."));
    intro->setWordWrap(true);
    l->addWidget(intro);
    auto *row = new QHBoxLayout;
    l->addLayout(row, 1);
    auto *left = new QVBoxLayout;
    row->addLayout(left, 2);
    row->addWidget(plan, 3);
    auto *buttons = new QHBoxLayout;
    auto *add = new QPushButton(tr("Add class")), *drop = new QPushButton(tr("Remove class"));
    currency->setMaximumWidth(50);
    buttons->addWidget(add);
    buttons->addWidget(drop);
    buttons->addStretch();
    buttons->addWidget(new QLabel(tr("Currency")));
    buttons->addWidget(currency);
    left->addWidget(prices);
    left->addLayout(buttons);
    result->setWordWrap(true);
    result->setTextInteractionFlags(Qt::TextSelectableByMouse);
    l->addWidget(result);
    prices->setColumnCount(2);
    prices->setHorizontalHeaderLabels({tr("Storage class"), tr("Price per GB and month")});
    plan->setColumnCount(5);
    plan->setHorizontalHeaderLabels({tr("Last changed"), tr("Files"), tr("Size"), tr("Keep in"), tr("Per month")});
    plan->setEditTriggers(QAbstractItemView::NoEditTriggers);
    plan->setSelectionMode(QAbstractItemView::NoSelection);
    for (QTableWidget *t : {prices, plan}) {
        t->verticalHeader()->hide();
        t->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    }
    const auto store = [this] {
        if (filling)
            return;
        auto &tiers = Settings::get().tiers;
        tiers.clear();
        for (int i = 0; i < prices->rowCount(); ++i) {
            bool ok = false;
            double v = QLocale().toDouble(prices->item(i, 1)->text(), &ok);
            if (!ok)
                v = prices->item(i, 1)->text().toDouble();
            tiers << CostTier{prices->item(i, 0)->text(), std::max(0.0, v)};
        }
        Settings::get().currency = currency->text();
        fill();
    };
    connect(prices, &QTableWidget::itemChanged, this, store);
    connect(currency, &QLineEdit::editingFinished, this, store);
    connect(add, &QPushButton::clicked, this, [this] {
        Settings::get().tiers << CostTier{tr("New class"), 0.01};
        fill();
    });
    connect(drop, &QPushButton::clicked, this, [this] {
        auto &t = Settings::get().tiers;
        if (t.size() > 1) {
            t.removeAt(std::max(0, prices->currentRow()));
            fill();
        }
    });
    for (const QString &x : Settings::get().store().value("costs/plan", "0,1,1,2,2,3").toString().split(','))
        tierOf.push_back(x.toInt());
    tierOf.resize(ages().size(), 0);
    connect(s, &Session::contentChanged, this, &CostPane::restart);
    restart();
}
void CostPane::settingsChanged() {
    fill();
}
void CostPane::restart() {
    bytes.assign(ages().size(), 0);
    files.assign(ages().size(), 0);
    if (later(this))
        return;
    if (session->root() && !session->scanning()) {
        const int64_t now = time(nullptr);
        Tree::walk(session->root(), [&](Node *n) {
            if (n->kind != Kind::File)
                return true;
            const int64_t days = (now - n->time) / 86400;
            size_t a = 0;
            while (a + 1 < ages().size() && days > ages()[a].days)
                ++a;
            bytes[a] += Tree::weight(n, Basis::Apparent); // providers bill the length, not the blocks of this disk
            files[a]++;
            return true;
        });
    }
    fill();
}
void CostPane::fill() {
    filling = true;
    const auto &tiers = Settings::get().tiers;
    currency->setText(Settings::get().currency);
    prices->setRowCount(int(tiers.size()));
    for (int i = 0; i < tiers.size(); ++i) {
        prices->setItem(i, 0, new QTableWidgetItem(tiers[i].name));
        auto *p = new QTableWidgetItem(QLocale().toString(tiers[i].rate, 'g', 6));
        p->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        prices->setItem(i, 1, p);
    }
    plan->setRowCount(int(ages().size()));
    for (int i = 0; i < int(ages().size()); ++i) {
        plan->setItem(i, 0, new QTableWidgetItem(tr(ages()[size_t(i)].name)));
        for (const auto &[c, t] : {std::pair{1, format::count(files[size_t(i)])}, {2, format::size(bytes[size_t(i)])}}) {
            auto *x = new QTableWidgetItem(t);
            x->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            plan->setItem(i, c, x);
        }
        auto *box = new QComboBox;
        for (const CostTier &t : tiers)
            box->addItem(t.name);
        tierOf[size_t(i)] = std::clamp(tierOf[size_t(i)], 0, int(tiers.size()) - 1);
        box->setCurrentIndex(tierOf[size_t(i)]);
        connect(box, &QComboBox::activated, this, [this, i](int t) {
            tierOf[size_t(i)] = t;
            QStringList l;
            for (const int x : tierOf)
                l << QString::number(x);
            Settings::get().store().setValue("costs/plan", l.join(','));
            sum();
        });
        plan->setCellWidget(i, 3, box);
    }
    filling = false;
    sum();
}
void CostPane::sum() {
    const auto &tiers = Settings::get().tiers;
    const auto money = [](double v) { return Settings::get().currency + QLocale().toString(v, 'f', 2); };
    double planned = 0, dearest = 0, total = 0;
    int top = 0;
    for (int i = 1; i < tiers.size(); ++i)
        if (tiers[i].rate > tiers[top].rate)
            top = i;
    for (int i = 0; i < int(ages().size()); ++i) {
        const double gb = double(bytes[size_t(i)]) / 1e9, cost = gb * tiers[tierOf[size_t(i)]].rate;
        total += gb;
        planned += cost;
        auto *x = new QTableWidgetItem(money(cost));
        x->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        plan->setItem(i, 4, x);
    }
    dearest = total * tiers[top].rate;
    result->setText(tr("<b>%1 a month</b> with this plan. Everything in “%2” would be %3 a month, so the plan saves <b>%4 a year</b>.")
                        .arg(money(planned), tiers[top].name.toHtmlEscaped(), money(dearest), money((dearest - planned) * 12)));
}
