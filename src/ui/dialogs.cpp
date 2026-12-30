#include "dialogs.h"
#include "cli.h"
#include "core/dupes.h"
#include "core/format.h"
#include "core/perms.h"
#include "settings.h"
#include "theme.h"
#include "treemodel.h"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QMimeData>
#include <QMimeDatabase>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <sys/stat.h>
#include <thread>

// ---- choosing places

struct PlacesDialog::Reading {
    std::mutex lock;
    std::vector<std::pair<int, Volume>> done;
};

namespace {
class UsageBar : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *p, const QStyleOptionViewItem &o, const QModelIndex &i) const override {
        QStyleOptionViewItem s = o;
        initStyleOption(&s, i);
        s.text.clear();
        s.widget->style()->drawControl(QStyle::CE_ItemViewItem, &s, p, s.widget);
        const QVariant v = i.data(Qt::UserRole);
        if (!v.isValid())
            return;
        const double used = v.toDouble();
        const QRectF r = QRectF(o.rect).adjusted(6, 5, -6, -5);
        p->save();
        p->setRenderHint(QPainter::Antialiasing);
        p->setPen(Qt::NoPen);
        QColor track = o.palette.color(QPalette::Text);
        track.setAlpha(30);
        p->setBrush(track);
        p->drawRoundedRect(r, 3, 3);
        p->setBrush(used > 0.9 ? QColor("#c2502e") : used > 0.75 ? QColor("#d9962e") : QColor("#1a8c96"));
        p->drawRoundedRect(QRectF(r.x(), r.y(), std::max(3.0, r.width() * used), r.height()), 3, 3);
        p->setPen(o.palette.color(QPalette::Text));
        p->restore();
    }
};
} // namespace

PlacesDialog::PlacesDialog(QWidget *parent)
    : QDialog(parent), all(new QRadioButton(tr("All &local disks"))), some(new QRadioButton(tr("These &disks"))), own(new QRadioButton(tr("These &folders"))), disks(new QTreeWidget),
      folders(new QListWidget), dupes(new QCheckBox(tr("Look for duplicate files afterwards"))), cross(new QCheckBox(tr("Follow other file systems mounted inside"))),
      admin(new QCheckBox(tr("Scan as administrator"))), buttons(new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel)), reading(std::make_shared<Reading>()) {
    setWindowTitle(tr("What should be scanned?"));
    auto *l = new QVBoxLayout(this);
    l->addWidget(all);
    l->addWidget(some);
    disks->setHeaderLabels({tr("Disk"), tr("Mounted at"), tr("Type"), tr("Size"), tr("Free"), tr("Used")});
    disks->setRootIsDecorated(false);
    disks->setSelectionMode(QAbstractItemView::ExtendedSelection);
    disks->setItemDelegateForColumn(5, new UsageBar(disks));
    disks->setAlternatingRowColors(true);
    l->addWidget(disks, 3);
    l->addWidget(own);
    auto *row = new QHBoxLayout;
    folders->setSelectionMode(QAbstractItemView::ExtendedSelection);
    folders->setToolTip(tr("Folders can also be dropped or pasted here, one per line."));
    folders->setAcceptDrops(true);
    folders->installEventFilter(this);
    folders->viewport()->installEventFilter(this);
    row->addWidget(folders, 1);
    auto *side = new QVBoxLayout;
    auto *add = new QPushButton(theme::icon("add"), tr("Add…")), *drop = new QPushButton(theme::icon("remove"), tr("Remove"));
    side->addWidget(add);
    side->addWidget(drop);
    side->addStretch();
    row->addLayout(side);
    l->addLayout(row, 2);
    l->addWidget(dupes);
    l->addWidget(cross);
    l->addWidget(admin);
    admin->setToolTip(tr("Reads folders you have no access to. Asks for a password; the helper only reads."));
    admin->setEnabled(!QStandardPaths::findExecutable("pkexec").isEmpty());
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Scan"));
    l->addWidget(buttons);

    const Settings &s = Settings::get();
    dupes->setChecked(s.findDupes);
    cross->setChecked(s.crossMounts);
    QSettings &store = Settings::get().store();
    addFolders(store.value("places/folders", QStringList{QDir::homePath()}).toStringList());
    const int mode = store.value("places/mode", 2).toInt();
    (mode == 0 ? all : mode == 1 ? some : own)->setChecked(true);
    readVolumes();
    resize(store.value("places/size", QSize(760, 620)).toSize());

    connect(add, &QPushButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, tr("Folder to scan"), folders->count() ? folders->item(folders->count() - 1)->text() : QDir::homePath());
        if (!d.isEmpty()) {
            addFolders({d});
            own->setChecked(true);
        }
    });
    connect(drop, &QPushButton::clicked, this, [this] {
        qDeleteAll(folders->selectedItems());
        check();
    });
    for (QRadioButton *b : {all, some, own})
        connect(b, &QRadioButton::toggled, this, &PlacesDialog::check);
    connect(disks, &QTreeWidget::itemSelectionChanged, this, [this] {
        if (disks->hasFocus() && !disks->selectedItems().isEmpty())
            some->setChecked(true);
        check();
    });
    connect(folders, &QListWidget::itemClicked, this, [this] { own->setChecked(true); });
    connect(disks, &QTreeWidget::itemDoubleClicked, this, [this] {
        some->setChecked(true);
        if (buttons->button(QDialogButtonBox::Ok)->isEnabled())
            accept();
    });
    connect(this, &QDialog::finished, this, &PlacesDialog::store);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    check();
}
PlacesDialog::~PlacesDialog() = default;

void PlacesDialog::store() {
    QSettings &s = Settings::get().store();
    s.setValue("places/size", size());
    if (result() != Accepted)
        return;
    s.setValue("places/mode", all->isChecked() ? 0 : some->isChecked() ? 1 : 2);
    QStringList f, d;
    for (int i = 0; i < folders->count(); ++i)
        f << folders->item(i)->text();
    for (const QTreeWidgetItem *i : disks->selectedItems())
        d << i->text(1);
    s.setValue("places/folders", f);
    s.setValue("places/disks", d);
    Settings::get().findDupes = dupes->isChecked();
    Settings::get().crossMounts = cross->isChecked();
    Settings::get().save();
}

void PlacesDialog::readVolumes() {
    const QStringList chosen = Settings::get().store().value("places/disks").toStringList();
    const auto list = listVolumes();
    for (size_t k = 0; k < list.size(); ++k) {
        const Volume &v = list[k];
        auto *i = new QTreeWidgetItem(disks);
        i->setIcon(0, theme::icon(v.portable ? "phone" : v.network ? "network" : "disk"));
        i->setText(0, v.label.isEmpty() ? v.device : v.label);
        i->setToolTip(0, v.device);
        i->setText(1, QString::fromUtf8(v.mount));
        i->setText(2, v.type);
        i->setText(3, "…");
        i->setData(0, Qt::UserRole, v.network || v.portable);
        for (const int c : {3, 4})
            i->setTextAlignment(c, Qt::AlignRight | Qt::AlignVCenter);
        i->setSelected(chosen.contains(i->text(1)));
        // A network drive that is gone never answers, so nobody waits for it: each size comes in when it's there.
        std::thread([r = reading, v = Volume(v), k]() mutable {
            readSpace(v);
            std::lock_guard g(r->lock);
            r->done.emplace_back(int(k), v);
        }).detach();
    }
    auto *poll = new QTimer(this);
    connect(poll, &QTimer::timeout, this, [this] {
        std::vector<std::pair<int, Volume>> d;
        {
            std::lock_guard g(reading->lock);
            d = std::exchange(reading->done, {});
        }
        for (const auto &[k, v] : d) {
            QTreeWidgetItem *i = disks->topLevelItem(k);
            i->setText(3, v.answered && v.total ? format::size(v.total) : QString());
            i->setText(4, v.answered && v.total ? format::size(v.free) : QString());
            if (v.answered && v.total)
                i->setData(5, Qt::UserRole, double(v.total - v.free) / double(v.total));
            i->setToolTip(5, v.total ? format::percent(double(v.total - v.free) / double(v.total)) : QString());
        }
    });
    poll->start(60);
    disks->header()->setStretchLastSection(true);
    disks->setColumnWidth(0, 190);
    disks->setColumnWidth(1, 170);
    disks->setColumnWidth(2, 60);
    disks->setColumnWidth(3, 85);
    disks->setColumnWidth(4, 85);
}

void PlacesDialog::addFolders(const QStringList &l) {
    for (QString f : l) {
        f = f.trimmed();
        if (f.size() > 1 && f.startsWith('"') && f.endsWith('"'))
            f = f.mid(1, f.size() - 2);
        if (f.startsWith("file://"))
            f = QUrl(f).toLocalFile();
        if (f.startsWith("~/") || f == "~")
            f = QDir::homePath() + f.mid(1);
        if (!QFileInfo(f).isDir())
            continue;
        f = QDir::cleanPath(QFileInfo(f).absoluteFilePath());
        if (folders->findItems(f, Qt::MatchExactly).isEmpty())
            folders->addItem(new QListWidgetItem(theme::fileIcon({}, true), f));
    }
    check();
}
bool PlacesDialog::eventFilter(QObject *o, QEvent *e) {
    if (e->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(e)->matches(QKeySequence::Paste)) {
        addFolders(QApplication::clipboard()->text().split('\n'));
        own->setChecked(true);
        return true;
    }
    if (e->type() == QEvent::KeyPress && static_cast<QKeyEvent *>(e)->key() == Qt::Key_Delete) {
        qDeleteAll(folders->selectedItems());
        check();
        return true;
    }
    if (e->type() == QEvent::DragEnter || e->type() == QEvent::DragMove || e->type() == QEvent::Drop) {
        auto *d = static_cast<QDropEvent *>(e);
        if (d->mimeData()->hasUrls()) {
            d->setDropAction(Qt::CopyAction);
            d->accept();
            if (e->type() == QEvent::Drop) {
                QStringList l;
                for (const QUrl &u : d->mimeData()->urls())
                    l << u.toLocalFile();
                addFolders(l);
                own->setChecked(true);
            }
            return true;
        }
    }
    return QDialog::eventFilter(o, e);
}
void PlacesDialog::check() {
    if (auto *ok = buttons->button(QDialogButtonBox::Ok))
        ok->setEnabled(!places().isEmpty());
}
QStringList PlacesDialog::places() const {
    QStringList out;
    if (own->isChecked()) {
        for (int i = 0; i < folders->count(); ++i)
            out << folders->item(i)->text();
        return out;
    }
    for (int k = 0; k < disks->topLevelItemCount(); ++k) {
        const QTreeWidgetItem *i = disks->topLevelItem(k);
        if (some->isChecked() ? i->isSelected() : !i->data(0, Qt::UserRole).toBool())
            out << i->text(1);
    }
    return out;
}

// ---- properties

static QLabel *value(const QString &t) {
    auto *l = new QLabel(t);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    l->setWordWrap(true);
    l->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    return l;
}

PropertiesDialog::PropertiesDialog(Session *session, const std::vector<Node *> &nodes, QWidget *parent) : QDialog(parent), stop(std::make_shared<std::atomic<bool>>(false)) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(nodes.size() == 1 ? TreeModel::nameOf(nodes[0]) : tr("%1 items").arg(nodes.size()));
    auto *l = new QVBoxLayout(this);
    auto *f = new QFormLayout;
    f->setLabelAlignment(Qt::AlignRight);
    f->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    l->addLayout(f);
    int64_t size = 0, alloc = 0;
    uint64_t files = 0, dirs = 0;
    for (const Node *n : nodes) {
        size += n->size, alloc += n->alloc;
        files += n->dir ? n->dir->files : n->isFileLike();
        dirs += n->dir ? n->dir->dirs + (n->kind != Kind::Group) : 0;
    }
    const auto both = [](int64_t b) { return format::size(b) + "  (" + format::bytes(b) + ")"; };
    if (nodes.size() > 1) {
        f->addRow(tr("Files:"), value(format::count(files)));
        f->addRow(tr("Folders:"), value(format::count(dirs)));
        f->addRow(tr("On disk:"), value(both(alloc)));
        f->addRow(tr("Size:"), value(both(size)));
    } else {
        const Node *n = nodes[0];
        const QByteArray path = Tree::path(n);
        f->addRow(tr("Path:"), value(QString::fromUtf8(path)));
        if (n->isFileLike()) {
            const QMimeType t = QMimeDatabase().mimeTypeForFile(QFile::decodeName(path), n->kind == Kind::File && !session->fromFile() ? QMimeDatabase::MatchDefault : QMimeDatabase::MatchExtension);
            f->addRow(tr("Type:"), value(n->kind == Kind::Link ? tr("symbolic link to %1").arg(QFile::symLinkTarget(QFile::decodeName(path))) : t.comment() + "  (" + t.name() + ")"));
        } else {
            f->addRow(tr("Holds:"), value(tr("%1 files in %2 folders").arg(format::count(n->dir ? n->dir->files : 0), format::count(n->dir ? n->dir->dirs : 0))));
        }
        f->addRow(tr("On disk:"), value(both(n->alloc)));
        f->addRow(tr("Size:"), value(both(n->size)));
        f->addRow(tr("Share:"), value(tr("%1 of its folder, %2 of the scan").arg(format::percent(TreeModel::share(n, n->parent ? n->parent : n)), format::percent(TreeModel::share(n, session->root())))));
        f->addRow(n->dir ? tr("Newest change inside:") : tr("Changed:"), value(format::date(n->time)));
        struct stat st;
        if (!session->fromFile() && ::lstat(path.constData(), &st) == 0) {
            f->addRow(tr("Read:"), value(format::date(st.st_atime)));
            f->addRow(tr("Details changed:"), value(format::date(st.st_ctime)));
        }
        if (n->isReal()) {
            f->addRow(tr("Owner and group:"), value(format::user(n->uid) + ", " + format::group(n->gid)));
            const PermEntry e = readPermissions(const_cast<Node *>(n), session->fromFile() ? QByteArray() : path);
            f->addRow(tr("Permissions:"), value(format::mode(n->mode) + "  (" + format::octal(n->mode) + ")" + (e.notes ? "\n" + permNotes(e.notes) : QString())));
            if (!e.acl.isEmpty())
                f->addRow(tr("Access list:"), value(e.acl));
            f->addRow(tr("Inode and device:"), value(tr("%1 on %2:%3").arg(n->ino).arg(n->dev >> 8 & 0xfff).arg((n->dev & 0xff) | (n->dev >> 12 & 0xfff00))));
        }
        const QString state = TreeModel::stateOf(n);
        if (!state.isEmpty())
            f->addRow(tr("Note:"), value(state));
        if (n->links > 1 && n->isFileLike()) {
            QStringList names;
            for (const Node *o : session->tree()->otherNames(n))
                names << QString::fromUtf8(Tree::path(o));
            f->addRow(tr("Other names:"), value(names.isEmpty() ? tr("%1, outside this scan").arg(n->links - 1) : names.join('\n')));
        }
        if (n->kind == Kind::File && !session->fromFile()) {
            auto *row = new QWidget;
            auto *h = new QHBoxLayout(row);
            h->setContentsMargins(0, 0, 0, 0);
            auto *which = new QComboBox;
            for (int k = 0; k <= int(Hash::BLAKE2b); ++k)
                which->addItem(hashName(Hash(k)));
            which->setCurrentIndex(1);
            auto *go = new QPushButton(tr("Work out"));
            h->addWidget(which);
            h->addWidget(go);
            h->addStretch();
            auto *out = value({});
            out->setFont(QFont("monospace"));
            f->addRow(tr("Checksum:"), row);
            f->addRow(QString(), out);
            connect(go, &QPushButton::clicked, this, [this, which, go, out, path, all = n->size] {
                go->setEnabled(false);
                const Hash kind = Hash(which->currentIndex());
                // The thread may outlive this window for a moment: it only touches what is shared with it.
                std::thread([kind, path, all, s = stop, me = QPointer(this), out = QPointer(out), go = QPointer(go)] {
                    int64_t done = 0;
                    int shown = -1;
                    const auto tell = [&](const QString &t, bool end) {
                        QMetaObject::invokeMethod(qApp, [t, end, out, go] {
                            if (out)
                                out->setText(t);
                            if (go && end)
                                go->setEnabled(true);
                        });
                    };
                    const QByteArray h = hashFile(path, kind, s.get(), [&](int64_t b) {
                        done += b;
                        const int p = int(100 * done / std::max<int64_t>(all, 1));
                        if (p != shown)
                            tell(QString::number(shown = p) + " %", false);
                    });
                    tell(h.isEmpty() ? QObject::tr("It couldn't be read.") : QString::fromLatin1(h), true);
                }).detach();
            });
        }
    }
    l->addStretch();
    auto *b = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(b, &QDialogButtonBox::rejected, this, &QDialog::close);
    l->addWidget(b);
    resize(560, sizeHint().height());
}
PropertiesDialog::~PropertiesDialog() {
    *stop = true;
}

// ---- questions

bool askWithList(QWidget *parent, const QString &title, const QString &text, const QStringList &list, const QString &yes, bool *never, const QString &no) {
    QDialog d(parent);
    d.setWindowTitle(title);
    auto *l = new QVBoxLayout(&d);
    auto *t = new QLabel(text);
    t->setWordWrap(true);
    t->setMinimumWidth(430);
    l->addWidget(t);
    if (!list.isEmpty()) {
        auto *w = new QPlainTextEdit;
        w->setReadOnly(true);
        w->setLineWrapMode(QPlainTextEdit::NoWrap);
        w->setPlainText(list.size() > 1000 ? list.mid(0, 1000).join('\n') + "\n" + QObject::tr("… and %1 more").arg(list.size() - 1000) : list.join('\n'));
        w->setMinimumHeight(std::min(260, int(list.size() + 2) * w->fontMetrics().height()));
        l->addWidget(w, 1);
    }
    auto *box = new QCheckBox(QObject::tr("Don't ask this again"));
    box->setVisible(never);
    l->addWidget(box);
    QDialogButtonBox b;
    QPushButton *ok = b.addButton(yes, QDialogButtonBox::AcceptRole);
    if (no != "-") {
        QPushButton *cancel = b.addButton(no.isEmpty() ? QObject::tr("Cancel") : no, QDialogButtonBox::RejectRole);
        cancel->setDefault(true); // Enter must not delete anything by habit
        ok->setAutoDefault(false);
    }
    QObject::connect(&b, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    QObject::connect(&b, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    l->addWidget(&b);
    const bool r = d.exec() == QDialog::Accepted;
    b.setParent(nullptr);
    if (never)
        *never = r && box->isChecked();
    return r;
}
void showProblems(QWidget *parent, const QString &text, const QStringList &problems) {
    askWithList(parent, QObject::tr("LinDirStat"), text, problems, QObject::tr("Close"), nullptr, "-");
}
void showAbout(QWidget *parent) {
    QMessageBox m(parent);
    m.setWindowTitle(QObject::tr("About LinDirStat"));
    m.setIconPixmap(QIcon(":/icons/lindirstat.svg").pixmap(96, 96));
    m.setTextFormat(Qt::RichText);
    m.setText("<h3>LinDirStat " LINDIRSTAT_VERSION "</h3>" +
              QObject::tr("<p>Shows what takes the room on your disks, and helps you clear it.</p>"
                          "<p>Written from scratch for Linux, after the way WinDirStat and KDirStat work. It isn't made by or connected with either project.</p>"
                          "<p><a href='https://github.com/ssjrocks/lindirstat'>github.com/ssjrocks/lindirstat</a>, MIT licence</p>"));
    m.exec();
}
