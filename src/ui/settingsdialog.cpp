#include "settingsdialog.h"
#include "core/helper.h"
#include "theme.h"
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTabWidget>
#include <QThread>
#include <QVBoxLayout>
#include <cmath>

namespace {
class ColorButton : public QPushButton {
public:
    explicit ColorButton(QColor c, std::function<void()> f = {}) : color(c), changed(std::move(f)) {
        setFixedWidth(54);
        connect(this, &QPushButton::clicked, this, [this] {
            const QColor n = QColorDialog::getColor(color, this);
            if (n.isValid()) {
                color = n;
                update();
                if (changed)
                    changed();
            }
        });
    }
    QColor color;

private:
    std::function<void()> changed;
    void paintEvent(QPaintEvent *e) override {
        QPushButton::paintEvent(e);
        QPainter p(this);
        p.setPen(palette().color(QPalette::Mid));
        p.setBrush(color);
        p.drawRect(rect().adjusted(7, 6, -8, -7));
    }
};

// Where the light stands: a pad with a sun to drag.
class LightPad : public QWidget {
public:
    LightPad(int lx, int ly, std::function<void()> f) : x(lx), y(ly), changed(std::move(f)) {
        setFixedSize(96, 96);
        setCursor(Qt::PointingHandCursor);
        setToolTip(QObject::tr("Drag to move the light; double-click to centre it"));
    }
    int x, y;

private:
    std::function<void()> changed;
    void to(QPointF p) {
        x = std::clamp(int((p.x() / width() * 2 - 1) * 100), -100, 100);
        y = std::clamp(int((p.y() / height() * 2 - 1) * 100), -100, 100);
        update();
        changed();
    }
    void mousePressEvent(QMouseEvent *e) override { to(e->position()); }
    void mouseMoveEvent(QMouseEvent *e) override { to(e->position()); }
    void mouseDoubleClickEvent(QMouseEvent *) override { to(QPointF(width() / 2.0, height() / 2.0)); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const QPointF sun((x + 100) / 200.0 * width(), (y + 100) / 200.0 * height());
        QRadialGradient g(sun, width());
        g.setColorAt(0, QColor("#fff3cf"));
        g.setColorAt(0.5, QColor("#7fa6ab"));
        g.setColorAt(1, QColor("#28434a"));
        p.setBrush(g);
        p.setPen(palette().color(QPalette::Mid));
        p.drawRoundedRect(rect().adjusted(1, 1, -2, -2), 6, 6);
        p.setBrush(QColor("#ffc23d"));
        p.setPen(QPen(QColor("#7a5200"), 1));
        p.drawEllipse(sun, 6, 6);
    }
};

// A made-up folder tree, drawn with the settings as they are being changed.
class Preview : public QWidget {
public:
    Preview() {
        setMinimumSize(240, 200);
        Node *top = node(Kind::Root, "/", nullptr);
        tree.adopt({top});
        uint32_t seed = 7;
        std::vector<std::pair<Node *, int>> todo{{top, 0}};
        while (!todo.empty()) {
            const auto [d, depth] = todo.back();
            todo.pop_back();
            Batch b;
            b.dir = d;
            for (int i = 0; i < 11 - depth * 2; ++i) {
                seed = seed * 1103515245 + 12345;
                const uint32_t r = seed >> 8;
                Node *n = node(depth < 3 && i < 4 - depth ? Kind::Dir : Kind::File, "x", d);
                if (n->dir) {
                    b.dirs++, b.toRead++;
                    todo.emplace_back(n, depth + 1);
                } else {
                    n->size = n->alloc = int64_t(std::pow(2.0, 6 + r % 60 / 10.0 - depth * 0.5));
                    n->ext = r / 64 % 9;
                    b.size += n->size, b.alloc += n->alloc, b.files++;
                }
                b.children.push_back(n);
            }
            tree.attach(b);
        }
    }
    treemap::Style style;

private:
    Tree tree;
    Node *node(Kind k, const char *name, Node *parent) {
        Node *n = tree.arena()->node();
        n->kind = k;
        n->name = name;
        n->parent = parent;
        if (k != Kind::File) {
            n->dir = tree.arena()->dir();
            n->dir->pending = 1;
        }
        return n;
    }
    void paintEvent(QPaintEvent *) override {
        const qreal s = devicePixelRatioF();
        const QSize px = (QSizeF(size()) * s).toSize();
        const auto colors = theme::typeColors();
        const auto m = treemap::build(tree, tree.root(), px, Basis::Disk, style, 0, [&](const Node *n) { return colors[qsizetype(n->ext)]; });
        QImage i = treemap::render(m, style, theme::canvas().rgb());
        i.setDevicePixelRatio(s);
        QPainter(this).drawImage(0, 0, i);
    }
};

QCheckBox *checkbox(const QString &t, bool on) {
    auto *c = new QCheckBox(t);
    c->setChecked(on);
    return c;
}
QLabel *note(const QString &t) {
    auto *l = new QLabel(t);
    l->setWordWrap(true);
    l->setForegroundRole(QPalette::PlaceholderText);
    return l;
}
QStringList lines(const QPlainTextEdit *e) {
    QStringList out;
    for (const QString &l : e->toPlainText().split('\n'))
        if (!l.trimmed().isEmpty())
            out << l.trimmed();
    return out;
}
} // namespace

SettingsDialog::SettingsDialog(QWidget *parent, int first) : QDialog(parent), tabs(new QTabWidget), cleanups(Settings::get().cleanups) {
    setWindowTitle(tr("Settings"));
    auto *l = new QVBoxLayout(this);
    l->addWidget(tabs, 1);
    general();
    folderTree();
    graphs();
    leavingOut();
    duplicates();
    commands();
    questions();
    tabs->setCurrentIndex(first);
    auto *b = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply);
    l->addWidget(b);
    connect(b, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(b, &QDialogButtonBox::clicked, this, [this, b](QAbstractButton *x) {
        if (b->buttonRole(x) == QDialogButtonBox::RejectRole)
            return;
        const QString why = check ? check() : QString();
        if (!why.isEmpty()) {
            QMessageBox::warning(this, windowTitle(), why);
            return;
        }
        apply();
        if (b->standardButton(x) == QDialogButtonBox::Ok)
            accept();
    });
    resize(720, 600);
}
void SettingsDialog::apply() {
    Settings &s = Settings::get();
    for (const auto &w : writers)
        w(s);
    s.save();
    emit applied();
}
QVBoxLayout *SettingsDialog::page(const QString &title) {
    auto *w = new QWidget;
    auto *l = new QVBoxLayout(w);
    auto *scroll = new QScrollArea; // so nothing is cut off with a large font
    scroll->setWidget(w);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    tabs->addTab(scroll, title);
    return l;
}

void SettingsDialog::general() {
    const Settings &s = Settings::get();
    auto *l = page(tr("General"));
    auto *f = new QFormLayout;
    l->addLayout(f);
    auto *look = new QComboBox;
    look->addItems({tr("Like the desktop"), tr("Light"), tr("Dark")});
    look->setCurrentIndex(int(s.look));
    f->addRow(tr("Look:"), look);
    auto *font = new QSpinBox;
    font->setRange(70, 200);
    font->setSuffix(" %");
    font->setSingleStep(10);
    font->setValue(s.fontPercent);
    f->addRow(tr("Text size:"), font);
    auto *bar = new QSpinBox;
    bar->setRange(16, 48);
    bar->setSuffix(tr(" px"));
    bar->setValue(s.toolbarIcons);
    f->addRow(tr("Toolbar icons:"), bar);
    auto *units = new QComboBox;
    units->addItems({tr("KiB, MiB, GiB (steps of 1024)"), tr("kB, MB, GB (steps of 1000)"), tr("Bytes")});
    units->setCurrentIndex(int(s.units));
    f->addRow(tr("Sizes in:"), units);
    auto *seconds = checkbox(tr("Show seconds in dates"), s.seconds), *updates = checkbox(tr("Look for new versions on GitHub once a day"), s.checkUpdates);
    f->addRow(seconds);
    f->addRow(updates);
    auto *menu = checkbox(tr("Offer “Scan with LinDirStat” in the file manager's menu (Files, Dolphin, Nemo)"), integration::installed());
    f->addRow(menu);

    auto *g = new QGroupBox(tr("While scanning"));
    auto *gf = new QFormLayout(g);
    auto *threads = new QSpinBox;
    threads->setRange(0, 64);
    threads->setSpecialValueText(tr("automatic"));
    threads->setValue(s.threads);
    gf->addRow(tr("Folders read at the same time:"), threads);
    auto *cpu = new QComboBox;
    cpu->addItems({tr("normal"), tr("low"), tr("lowest")});
    cpu->setCurrentIndex(s.nice >= 19 ? 2 : s.nice > 0 ? 1 : 0);
    gf->addRow(tr("Processor priority:"), cpu);
    auto *io = new QComboBox;
    io->addItems({tr("normal"), tr("low"), tr("only when the disk is idle")});
    io->setCurrentIndex(s.ioClass == 3 ? 2 : s.ioClass == 2 ? 1 : 0);
    gf->addRow(tr("Disk priority:"), io);
    l->addWidget(g);

    auto *row = new QHBoxLayout;
    auto *save = new QPushButton(tr("Export settings…")), *load = new QPushButton(tr("Import settings…")), *reset = new QPushButton(tr("Back to defaults"));
    for (QPushButton *b : {save, load, reset})
        row->addWidget(b);
    row->addStretch();
    l->addLayout(row);
    l->addWidget(note(tr("Settings are kept in %1.").arg(Settings::fileName()) + (Settings::portable() ? tr(" They travel with the program.") : tr(" Put a file named lindirstat.ini beside the program to keep them there."))));
    l->addStretch();
    connect(save, &QPushButton::clicked, this, [this] {
        const QString n = QFileDialog::getSaveFileName(this, tr("Export settings"), QDir::homePath() + "/lindirstat.ini", tr("Settings (*.ini)"));
        if (!n.isEmpty() && !Settings::get().exportTo(n))
            QMessageBox::warning(this, windowTitle(), tr("%1 couldn't be written.").arg(n));
    });
    connect(load, &QPushButton::clicked, this, [this] {
        const QString n = QFileDialog::getOpenFileName(this, tr("Import settings"), QDir::homePath(), tr("Settings (*.ini)"));
        if (n.isEmpty())
            return;
        if (!Settings::get().importFrom(n)) {
            QMessageBox::warning(this, windowTitle(), tr("%1 holds no LinDirStat settings.").arg(n));
            return;
        }
        emit applied();
        reject();
    });
    connect(reset, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, windowTitle(), tr("Set everything back to how it was at first, your own clean-up commands included?")) != QMessageBox::Yes)
            return;
        Settings::get().reset();
        emit applied();
        reject();
    });
    writers.push_back([=, this](Settings &s) {
        s.look = Look(look->currentIndex());
        s.fontPercent = font->value();
        s.toolbarIcons = bar->value();
        s.units = Units(units->currentIndex());
        s.seconds = seconds->isChecked();
        s.checkUpdates = updates->isChecked();
        s.threads = threads->value();
        s.nice = cpu->currentIndex() == 2 ? 19 : cpu->currentIndex() * 10;
        s.ioClass = io->currentIndex() ? io->currentIndex() + 1 : 0;
        if (menu->isChecked() != integration::installed()) {
            QString why;
            if (!integration::set(menu->isChecked(), &why))
                QMessageBox::warning(this, windowTitle(), why);
        }
    });
}

void SettingsDialog::folderTree() {
    const Settings &s = Settings::get();
    auto *l = page(tr("Folder tree"));
    auto *group = checkbox(tr("Gather the files of a folder that also has subfolders under ‹files here›"), s.groupFiles);
    auto *full = checkbox(tr("Select the whole row"), s.fullRow), *grid = checkbox(tr("Lines between rows"), s.gridLines), *stripes = checkbox(tr("Shade every second row"), s.stripes);
    auto *all = checkbox(tr("Show shares of the whole scan instead of the folder an item is in"), s.percentOfAll);
    auto *largest = new QSpinBox;
    largest->setRange(10, 100000);
    largest->setValue(s.largestCount);
    for (QWidget *w : std::initializer_list<QWidget *>{group, all, full, grid, stripes})
        l->addWidget(w);
    auto *f = new QFormLayout;
    f->addRow(tr("Files listed under Largest files:"), largest);
    l->addLayout(f);
    auto *g = new QGroupBox(tr("Colours of the share bars, by folder level"));
    auto *row = new QHBoxLayout(g);
    std::vector<ColorButton *> colors;
    for (const QColor &c : s.levels) {
        colors.push_back(new ColorButton(c));
        row->addWidget(colors.back());
    }
    row->addStretch();
    l->addWidget(g);
    l->addWidget(note(tr("Right-click a column header to choose the columns.")));
    l->addStretch();
    writers.push_back([=](Settings &s) {
        s.groupFiles = group->isChecked();
        s.fullRow = full->isChecked();
        s.gridLines = grid->isChecked();
        s.stripes = stripes->isChecked();
        s.percentOfAll = all->isChecked();
        s.largestCount = largest->value();
        s.levels.clear();
        for (const ColorButton *b : colors)
            s.levels << b->color;
    });
}

void SettingsDialog::graphs() {
    const Settings &s = Settings::get();
    auto *l = page(tr("Graphs"));
    auto *top = new QHBoxLayout;
    l->addLayout(top, 1);
    auto *f = new QFormLayout;
    top->addLayout(f, 3);
    auto *preview = new Preview;
    preview->style = s.map;
    top->addWidget(preview, 4);

    auto *layout = new QComboBox;
    layout->addItems({tr("Close to square"), tr("Rows"), tr("Slices"), tr("Hilbert curve"), tr("Moore curve")});
    layout->setCurrentIndex(int(s.map.layout));
    f->addRow(tr("Treemap layout:"), layout);
    auto *preset = new QComboBox;
    preset->addItem(tr("Own"));
    for (const auto &p : treemap::presets())
        preset->addItem(QCoreApplication::translate("Treemap", p.name));
    f->addRow(tr("Style:"), preset);
    const auto slider = [&](const QString &name, int value, int low) {
        auto *w = new QWidget;
        auto *h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        auto *x = new QSlider(Qt::Horizontal);
        auto *t = new QLabel;
        t->setMinimumWidth(38);
        x->setRange(low, 100);
        connect(x, &QSlider::valueChanged, t, [t](int v) { t->setText(QString::number(v) + " %"); });
        x->setValue(value);
        t->setText(QString::number(value) + " %");
        h->addWidget(x);
        h->addWidget(t);
        f->addRow(name, w);
        return x;
    };
    auto *bright = slider(tr("Brightness:"), s.map.brightness, 10), *height = slider(tr("Relief:"), s.map.height, 0), *falloff = slider(tr("Kept per level:"), s.map.falloff, 10),
         *ambient = slider(tr("Light in shadows:"), s.map.ambient, 0);
    auto redraw = std::make_shared<std::function<void()>>();
    auto *light = new LightPad(s.map.lightX, s.map.lightY, [redraw] { (*redraw)(); });
    f->addRow(tr("Light from:"), light);
    auto *grid = checkbox(tr("Lines between items"), s.map.grid), *frames = checkbox(tr("Frame folders and show their names"), s.map.frames);
    auto *gridColor = new ColorButton(QColor(s.map.gridColor), [redraw] { (*redraw)(); }), *frameColor = new ColorButton(QColor(s.map.frameColor), [redraw] { (*redraw)(); });
    auto *from = new QSpinBox;
    from->setRange(20, 400);
    from->setSuffix(tr(" px"));
    from->setValue(s.map.frameFrom);
    const auto pair = [](QWidget *a, QWidget *b) {
        auto *w = new QWidget;
        auto *h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        h->addWidget(a, 1);
        h->addWidget(b);
        return w;
    };
    f->addRow(pair(grid, gridColor));
    f->addRow(pair(frames, frameColor));
    f->addRow(tr("Frame folders from:"), from);
    const auto style = [=] {
        treemap::Style m;
        m.layout = treemap::Layout(layout->currentIndex());
        m.brightness = bright->value(), m.height = height->value(), m.falloff = falloff->value(), m.ambient = ambient->value();
        m.lightX = light->x, m.lightY = light->y;
        m.grid = grid->isChecked(), m.gridColor = gridColor->color.rgb();
        m.frames = frames->isChecked(), m.frameColor = frameColor->color.rgb(), m.frameFrom = from->value();
        return m;
    };
    *redraw = [=] {
        preview->style = style();
        preview->update();
        int match = 0;
        for (size_t i = 0; i < treemap::presets().size(); ++i) {
            const auto &p = treemap::presets()[i];
            if (p.brightness == bright->value() && p.height == height->value() && p.falloff == falloff->value() && p.ambient == ambient->value() && p.lightX == light->x && p.lightY == light->y)
                match = int(i) + 1;
        }
        preset->setCurrentIndex(match);
    };
    for (QSlider *x : {bright, height, falloff, ambient})
        connect(x, &QSlider::valueChanged, this, [redraw] { (*redraw)(); });
    for (QCheckBox *x : {grid, frames})
        connect(x, &QCheckBox::toggled, this, [redraw] { (*redraw)(); });
    connect(layout, &QComboBox::currentIndexChanged, this, [redraw] { (*redraw)(); });
    connect(from, &QSpinBox::valueChanged, this, [redraw] { (*redraw)(); });
    connect(preset, &QComboBox::activated, this, [=](int i) {
        if (!i)
            return;
        const treemap::Preset p = treemap::presets()[size_t(i - 1)];
        light->x = p.lightX, light->y = p.lightY;
        light->update();
        bright->setValue(p.brightness), height->setValue(p.height), falloff->setValue(p.falloff), ambient->setValue(p.ambient);
        (*redraw)();
    });
    (*redraw)();
    auto *row = new QHBoxLayout;
    auto *mark = new ColorButton(s.highlight);
    row->addWidget(new QLabel(tr("Outline of the selection:")));
    row->addWidget(mark);
    auto *move = checkbox(tr("Animate zooming"), s.animate), *tips = checkbox(tr("Show details under the pointer"), s.graphTips);
    row->addSpacing(16);
    row->addWidget(move);
    row->addWidget(tips);
    row->addStretch();
    l->addLayout(row);
    writers.push_back([=](Settings &s) {
        s.map = style();
        s.highlight = mark->color;
        s.animate = move->isChecked();
        s.graphTips = tips->isChecked();
    });
}

void SettingsDialog::leavingOut() {
    const Settings &s = Settings::get();
    auto *l = page(tr("Leaving out"));
    l->addWidget(note(tr("These stay out of the next scan. One pattern per line: a name such as node_modules or *.tmp, or a whole path such as /home/*/.cache. * stands for any text, ? for one character.")));
    auto *regex = checkbox(tr("Patterns are regular expressions"), s.filter.regex);
    l->addWidget(regex);
    auto *row = new QHBoxLayout;
    auto *folders = new QPlainTextEdit(s.filter.folders.join('\n')), *files = new QPlainTextEdit(s.filter.files.join('\n'));
    for (const auto &[name, e] : {std::pair{tr("Folders"), folders}, {tr("Files"), files}}) {
        auto *c = new QVBoxLayout;
        c->addWidget(new QLabel(name));
        c->addWidget(e);
        row->addLayout(c);
    }
    l->addLayout(row, 1);
    auto *f = new QFormLayout;
    const auto line = [&](const QString &label, const QStringList &how, Compare now, QWidget *value) {
        auto *c = new QComboBox;
        c->addItems(how);
        c->setCurrentIndex(int(now));
        value->setEnabled(now != Compare::Off);
        connect(c, &QComboBox::currentIndexChanged, value, [value](int i) { value->setEnabled(i); });
        auto *w = new QWidget;
        auto *h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        h->addWidget(c);
        h->addWidget(value);
        h->addStretch();
        f->addRow(label, w);
        return c;
    };
    auto *size = new QLineEdit(s.filter.size ? format::size(s.filter.size) : "1 MB");
    auto *days = new QSpinBox;
    days->setRange(0, 100000);
    days->setSuffix(tr(" days ago"));
    days->setValue(s.filter.days ? s.filter.days : 30);
    auto *sizeOp = line(tr("Files by size:"), {tr("all are scanned"), tr("leave out those smaller than"), tr("leave out those larger than")}, s.filter.sizeOp, size);
    auto *ageOp = line(tr("Files by date:"), {tr("all are scanned"), tr("leave out those changed less than"), tr("leave out those changed more than")}, s.filter.ageOp, days);
    l->addLayout(f);
    auto *hidden = checkbox(tr("Leave out hidden files and folders (names starting with a dot)"), s.filter.hidden);
    l->addWidget(hidden);
    const auto read = [=] {
        FilterSettings x;
        x.regex = regex->isChecked();
        x.folders = lines(folders);
        x.files = lines(files);
        x.sizeOp = Compare(sizeOp->currentIndex());
        x.size = format::parseSize(size->text());
        x.ageOp = Compare(ageOp->currentIndex());
        x.days = days->value();
        x.hidden = hidden->isChecked();
        return x;
    };
    check = [=]() -> QString {
        bool ok = true;
        format::parseSize(size->text(), &ok);
        if (!ok && sizeOp->currentIndex())
            return tr("“%1” isn't a size. Write it like 500 KB or 1.5 GB.").arg(size->text());
        return Filter::problem(read());
    };
    writers.push_back([=](Settings &s) { s.filter = read(); });
}

void SettingsDialog::duplicates() {
    const Settings &s = Settings::get();
    auto *l = page(tr("Duplicates"));
    auto *f = new QFormLayout;
    l->addLayout(f);
    auto *hash = new QComboBox;
    for (int i = 0; i <= int(Hash::BLAKE2b); ++i)
        hash->addItem(hashName(Hash(i)) + (i ? "" : tr(", the fastest")));
    hash->setCurrentIndex(int(s.dupes.hash));
    f->addRow(tr("Compare by:"), hash);
    auto *least = new QLineEdit(format::size(s.dupes.smallest));
    f->addRow(tr("Leave out files smaller than:"), least);
    auto *sparse = checkbox(tr("Compare only samples of files over 64 MiB"), s.dupes.sparse);
    l->addWidget(sparse);
    l->addWidget(note(tr("Much faster for videos and disk images, but such groups are only “probably the same”. Replacing them by hard links still compares every byte first.")));
    auto *net = checkbox(tr("Also read files on network drives"), s.dupes.network);
    l->addWidget(net);
    l->addWidget(note(tr("Off, so that looking for duplicates doesn't download everything from a server.")));
    auto *g = new QGroupBox(tr("Permissions tab"));
    auto *gl = new QVBoxLayout(g);
    auto *files = checkbox(tr("List files as well as folders"), s.perms.files), *diff = checkbox(tr("List only what differs from the folder it is in"), s.perms.onlyDifferent);
    gl->addWidget(files);
    gl->addWidget(diff);
    l->addWidget(g);
    l->addStretch();
    writers.push_back([=](Settings &s) {
        s.dupes.hash = Hash(hash->currentIndex());
        s.dupes.smallest = std::max<int64_t>(1, format::parseSize(least->text()));
        s.dupes.sparse = sparse->isChecked();
        s.dupes.network = net->isChecked();
        s.perms = {files->isChecked(), diff->isChecked()};
    });
}

void SettingsDialog::commands() {
    auto *l = page(tr("Own commands"));
    l->addWidget(note(tr("Commands of your own for the Clean up menu. They run in the chosen folder (for a file: the folder it is in) with "
                         "$ITEM as the full path, $NAME as the name and $PARENT as the folder around it. Keep the quotes, for names with blanks.")));
    auto *row = new QHBoxLayout;
    l->addLayout(row, 1);
    auto *list = new QListWidget;
    row->addWidget(list, 2);
    auto *side = new QVBoxLayout;
    row->addLayout(side, 5);
    auto *form = new QWidget;
    auto *f = new QFormLayout(form);
    f->setContentsMargins(0, 0, 0, 0);
    auto *title = new QLineEdit;
    auto *command = new QPlainTextEdit;
    command->setMaximumHeight(90);
    command->setFont(QFont("monospace"));
    auto *on = new QCheckBox(tr("In the menu")), *files = new QCheckBox(tr("Files")), *folders = new QCheckBox(tr("Folders")), *places = new QCheckBox(tr("Scanned places")),
         *each = new QCheckBox(tr("Run it in every folder below as well")), *ask = new QCheckBox(tr("Ask first")), *term = new QCheckBox(tr("Show it in a terminal"));
    auto *after = new QComboBox;
    after->addItems({tr("nothing"), tr("read the item again"), tr("read the folder around it again")});
    f->addRow(tr("Title:"), title);
    f->addRow(tr("Command:"), command);
    f->addRow(on);
    auto *kinds = new QHBoxLayout;
    for (QCheckBox *c : {files, folders, places})
        kinds->addWidget(c);
    kinds->addStretch();
    f->addRow(tr("Works on:"), kinds);
    f->addRow(each);
    f->addRow(ask);
    f->addRow(term);
    f->addRow(tr("Afterwards:"), after);
    side->addWidget(form);
    side->addStretch();
    auto *buttons = new QHBoxLayout;
    auto *add = new QPushButton(tr("Add")), *drop = new QPushButton(tr("Remove")), *up = new QPushButton(tr("Up")), *down = new QPushButton(tr("Down"));
    for (QPushButton *b : {add, drop, up, down})
        buttons->addWidget(b);
    buttons->addStretch();
    l->addLayout(buttons);

    auto loading = std::make_shared<bool>(false);
    const auto show = [=, this](int i) {
        form->setEnabled(i >= 0);
        *loading = true;
        const Cleanup c = i >= 0 && i < cleanups.size() ? cleanups[i] : Cleanup{};
        title->setText(c.title);
        command->setPlainText(c.command);
        on->setChecked(c.enabled), files->setChecked(c.files), folders->setChecked(c.folders), places->setChecked(c.places);
        each->setChecked(c.each), ask->setChecked(c.ask), term->setChecked(c.terminal);
        after->setCurrentIndex(c.after);
        *loading = false;
    };
    const auto keep = [=, this] {
        const int i = list->currentRow();
        if (*loading || i < 0)
            return;
        cleanups[i] = {title->text(), command->toPlainText(), on->isChecked(), files->isChecked(), folders->isChecked(), places->isChecked(), each->isChecked(), ask->isChecked(), term->isChecked(), after->currentIndex()};
        list->item(i)->setText(title->text().isEmpty() ? tr("(no title)") : title->text());
    };
    const auto refill = [=, this](int i) {
        *loading = true;
        list->clear();
        for (const Cleanup &c : std::as_const(cleanups))
            list->addItem(c.title.isEmpty() ? tr("(no title)") : c.title);
        *loading = false;
        list->setCurrentRow(std::clamp(i, -1, int(cleanups.size()) - 1));
        show(list->currentRow());
    };
    connect(list, &QListWidget::currentRowChanged, this, [=](int i) {
        if (!*loading)
            show(i);
    });
    connect(title, &QLineEdit::textEdited, this, keep);
    connect(command, &QPlainTextEdit::textChanged, this, keep);
    for (QCheckBox *c : {on, files, folders, places, each, ask, term})
        connect(c, &QCheckBox::clicked, this, keep);
    connect(after, &QComboBox::activated, this, keep);
    connect(add, &QPushButton::clicked, this, [=, this] {
        cleanups << Cleanup{tr("New command"), ""};
        refill(int(cleanups.size()) - 1);
        title->setFocus();
        title->selectAll();
    });
    connect(drop, &QPushButton::clicked, this, [=, this] {
        const int i = list->currentRow();
        if (i >= 0) {
            cleanups.removeAt(i);
            refill(std::max(0, i - 1));
        }
    });
    const auto shift = [=, this](int by) {
        const int i = list->currentRow(), j = i + by;
        if (i >= 0 && j >= 0 && j < cleanups.size()) {
            cleanups.swapItemsAt(i, j);
            refill(j);
        }
    };
    connect(up, &QPushButton::clicked, this, [shift] { shift(-1); });
    connect(down, &QPushButton::clicked, this, [shift] { shift(1); });
    refill(0);
    writers.push_back([this](Settings &s) { s.cleanups = cleanups; });
}

void SettingsDialog::questions() {
    const Settings &s = Settings::get();
    auto *l = page(tr("Questions"));
    l->addWidget(new QLabel(tr("Ask before:")));
    auto *trash = checkbox(tr("moving to the trash"), s.askTrash), *erase = checkbox(tr("deleting for good"), s.askErase), *clean = checkbox(tr("changing files or folders (dates, empty folders, hard links, …)"), s.askCleanup),
         *tools = checkbox(tr("starting system clean-up tools"), s.askTools);
    for (QCheckBox *c : {trash, erase, clean, tools})
        l->addWidget(c);
    l->addStretch();
    writers.push_back([=](Settings &s) {
        s.askTrash = trash->isChecked(), s.askErase = erase->isChecked(), s.askCleanup = clean->isChecked(), s.askTools = tools->isChecked();
    });
}

// ---- file managers

namespace integration {
static QString data() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
}
static QList<std::pair<QString, QString>> files() {
    const QString quoted = "'" + helper::program().replace("'", "'\\''") + "'";
    const QString name = QObject::tr("Scan with LinDirStat");
    return {
        // Files (Nautilus) lists the scripts in this folder under Scripts; it passes the paths in a variable.
        {data() + "/nautilus/scripts/" + name,
         "#!/bin/bash\n# Written by LinDirStat (Settings, General).\nmapfile -t items < <(printf '%s' \"$NAUTILUS_SCRIPT_SELECTED_FILE_PATHS\")\nfolders=()\n"
         "for i in \"${items[@]}\"; do\n  [ -d \"$i\" ] && folders+=(\"$i\")\ndone\n[ ${#folders[@]} -gt 0 ] || folders=(\"$PWD\")\nexec " + quoted + " \"${folders[@]}\"\n"},
        {data() + "/kio/servicemenus/lindirstat.desktop",
         "[Desktop Entry]\nType=Service\nMimeType=inode/directory;\nActions=scan;\nX-KDE-Priority=TopLevel\n\n[Desktop Action scan]\nName=" + name + "\nIcon=lindirstat\nExec=\"" + helper::program() + "\" %F\n"},
        {data() + "/nemo/actions/lindirstat.nemo_action",
         "[Nemo Action]\nName=" + name + "\nComment=" + name + "\nExec=\"" + helper::program() + "\" %F\nIcon-Name=lindirstat\nSelection=any\nExtensions=dir;\nQuote=double\n"},
    };
}
bool installed() {
    return QFile::exists(files().first().first);
}
bool set(bool on, QString *why) {
    for (const auto &[name, text] : files()) {
        if (!on) {
            QFile::remove(name);
            continue;
        }
        QDir().mkpath(QFileInfo(name).path());
        QSaveFile f(name);
        if (!f.open(QIODevice::WriteOnly) || f.write(text.toUtf8()) < 0 || !f.commit()) {
            *why = QObject::tr("%1 couldn't be written: %2").arg(name, f.errorString());
            return false;
        }
        QFile::setPermissions(name, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther);
    }
    return true;
}
} // namespace integration
