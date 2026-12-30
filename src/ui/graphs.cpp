#include "graphs.h"
#include "core/format.h"
#include "theme.h"
#include "treemodel.h"
#include <QContextMenuEvent>
#include <QDateTime>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

QColor folderTint(const Node *n) {
    uint32_t h = 2166136261u;
    for (const char *p = n->name; *p; ++p)
        h = (h ^ uchar(*p)) * 16777619u;
    return theme::folderColor(h);
}

// ---- what all graphs share

GraphView::GraphView(Session *s, QWidget *parent) : QWidget(parent), session(s) {
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(60, 40);
    setAttribute(Qt::WA_OpaquePaintEvent);
    frames.setInterval(16);
    connect(&frames, &QTimer::timeout, this, qOverload<>(&QWidget::update));
    connect(s, &Session::aboutToReset, this, [this] {
        shownRoot = lastRoot = nullptr;
        before = {};
        invalidate();
    });
    for (const auto signal : {&Session::reset, &Session::stateChanged, &Session::contentChanged, &Session::colorsChanged})
        connect(s, signal, this, &GraphView::invalidate);
    connect(s, &Session::zoomChanged, this, [this] {
        if (isVisible() && Settings::get().animate && !dirty) {
            before = image;
            lastRoot = shownRoot;
        }
        invalidate();
    });
    connect(s, &Session::selectionChanged, this, qOverload<>(&QWidget::update));
}

void GraphView::invalidate() {
    dirty = true;
    if (session->scanning() && isVisible())
        frames.start();
    update();
}

QRgb GraphView::colorOf(const Node *n) const {
    const QRgb c = session->colorOf(n);
    if (session->markedType() == ~0u || (n->isFileLike() && n->ext == session->markedType()))
        return c;
    const int g = qGray(c) / 3 + (theme::dark() ? 22 : 130);
    return qRgb(g, g, g + 4);
}

std::vector<GraphView::Part> GraphView::parts(Node *folder) const {
    const Basis b = Settings::get().basis;
    std::vector<Part> out;
    bool mixed = false;
    for (Node *c : session->tree()->largestFirst(folder, b)) {
        if (c->kind != Kind::Group) {
            out.push_back({c, Tree::weight(c, b)});
            continue;
        }
        mixed = true;
        for (Node *f : session->tree()->largestFirst(c, b))
            out.push_back({f, Tree::weight(f, b)});
    }
    if (mixed)
        std::stable_sort(out.begin(), out.end(), [](const Part &x, const Part &y) { return x.weight > y.weight; });
    return out;
}

void GraphView::ensure() {
    const qreal scale = devicePixelRatioF();
    const QSize pixels(int(std::lround(width() * scale)), int(std::lround(height() * scale)));
    if (!dirty && image.size() == pixels && image.devicePixelRatio() == scale)
        return;
    dirty = false;
    shownRoot = session->zoom();
    build(pixels, scale);
    image = QPixmap(pixels);
    image.fill(theme::canvas());
    QPainter p(&image);
    draw(p, scale);
    p.end();
    image.setDevicePixelRatio(scale);
    if (before.isNull())
        return;
    // A zoom: work out what moves where.
    inwards = lastRoot && Tree::isInside(shownRoot, lastRoot);
    if (inwards)
        moved.start();
    else
        from = lastRoot ? place(lastRoot) : QRectF(), moved.start();
    frames.start();
}

QPixmap GraphView::picture() {
    before = {};
    ensure();
    return image;
}

void GraphView::paintEvent(QPaintEvent *) {
    QPainter p(this);
    if (!session->root()) {
        p.fillRect(rect(), theme::canvas());
        p.setPen(theme::quiet());
        p.drawText(rect(), Qt::AlignCenter | Qt::TextWordWrap, tr("Choose File → Scan to see what takes the room."));
        frames.stop();
        return;
    }
    if (session->scanning()) {
        busy(p);
        return;
    }
    if (dirty && !before.isNull())
        from = place(session->zoom()); // still the old picture's geometry
    ensure();
    const double t = before.isNull() ? 1 : std::min(1.0, double(moved.elapsed()) / 260);
    if (t >= 1) {
        before = {};
        frames.stop();
        p.drawPixmap(0, 0, image);
    } else {
        const double e = 1 - std::pow(1 - t, 3);
        const QRectF full = rect();
        if (from.isEmpty()) {
            p.drawPixmap(0, 0, before);
            p.setOpacity(e);
            p.drawPixmap(0, 0, image);
        } else {
            // The small rectangle and the whole view are two ends of one movement; the outer picture is stretched so
            // that its part always lies where the inner picture is.
            const double k = inwards ? e : 1 - e;
            const QRectF at(from.x() * (1 - k), from.y() * (1 - k), from.width() + (full.width() - from.width()) * k, from.height() + (full.height() - from.height()) * k);
            const double sx = at.width() / from.width(), sy = at.height() / from.height();
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            p.drawPixmap(QRectF(at.x() - from.x() * sx, at.y() - from.y() * sy, full.width() * sx, full.height() * sy), inwards ? before : image, inwards ? before.rect() : image.rect());
            p.setOpacity(inwards ? e : 1 - e);
            p.drawPixmap(at, inwards ? image : before, inwards ? image.rect() : before.rect());
        }
        p.setOpacity(1);
        return;
    }
    // The selection: a dark line under a light one is visible on every colour.
    p.setRenderHint(QPainter::Antialiasing);
    int drawn = 0;
    for (const Node *n : session->selection()) {
        const QPainterPath o = outline(n);
        if (o.isEmpty())
            continue;
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(QColor(0, 0, 0, 170), 4));
        p.drawPath(o);
        p.setPen(QPen(Settings::get().highlight, 2));
        p.drawPath(o);
        if (++drawn > 2000)
            break;
    }
    if (hasFocus()) {
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setPen(QPen(palette().color(QPalette::Highlight), 1));
        p.drawRect(rect().adjusted(0, 0, -1, -1));
    }
}

// While folders are read: a mosaic that fills up as the scan goes on.
void GraphView::busy(QPainter &p) {
    if (!frames.isActive())
        frames.start();
    p.fillRect(rect(), theme::canvas());
    const int cell = 26;
    const int columns = width() / cell + 1, rows = height() / cell + 1;
    const double time = session->paused() ? 0 : double(QDateTime::currentMSecsSinceEpoch() % 1000000) / 1000;
    const double known = session->progress();
    const double filled = known >= 0 ? known : 1 - std::exp(-double(session->root()->dir->files) / 200000);
    const auto colors = theme::typeColors();
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < columns; ++x) {
            const uint32_t h = (uint32_t(x) * 73856093u ^ uint32_t(y) * 19349663u) * 2654435761u;
            const double order = double(h >> 8) / double(1 << 24);
            const double wave = 0.5 + 0.5 * std::sin(time * 2.2 + x * 0.35 - y * 0.55 + order * 2);
            QColor c = QColor(colors[qsizetype(h >> 3) % colors.size()]);
            c.setAlphaF(float(order < filled ? 0.30 + 0.35 * wave : 0.05 + 0.05 * wave));
            p.setBrush(c);
            const double s = order < filled ? cell - 4 - 3 * wave : cell - 9;
            p.drawRoundedRect(QRectF(x * cell + (cell - s) / 2, y * cell + (cell - s) / 2, s, s), 4, 4);
        }
    const Node *r = session->root();
    const QString text = (session->paused() ? tr("Paused") : known >= 0 ? tr("Scanning, %1").arg(format::percent(known)) : tr("Scanning")) + '\n' +
                         tr("%1 in %2 files").arg(format::size(Tree::weight(r, Settings::get().basis)), format::count(r->dir->files));
    QFont f = font();
    f.setPointSizeF(f.pointSizeF() * 1.25);
    p.setFont(f);
    QRectF box = QFontMetricsF(f).boundingRect(QRectF(rect()), Qt::AlignCenter, text).adjusted(-18, -12, 18, 12);
    box.setWidth(std::max(box.width(), 240.0));
    box.moveCenter(QRectF(rect()).center());
    QColor back = palette().color(QPalette::Window);
    back.setAlpha(235);
    p.setBrush(back);
    p.drawRoundedRect(box, 8, 8);
    p.setPen(palette().color(QPalette::WindowText));
    p.drawText(box, Qt::AlignCenter, text);
}

void GraphView::resizeEvent(QResizeEvent *) {
    before = {};
    dirty = true;
}

Node *GraphView::stepTowards(Node *n) const {
    Node *z = session->zoom();
    if (!n || !Tree::isInside(n, z) || n == z)
        return nullptr;
    Node *step = nullptr;
    for (Node *p = n; p != z; p = p->parent)
        if (p->dir && p->kind != Kind::Group)
            step = p;
    return step;
}
void GraphView::zoomIn() {
    if (Node *n = stepTowards(session->current()))
        session->setZoom(n);
}
void GraphView::zoomOut() {
    Node *z = session->zoom();
    if (z && z->parent)
        session->setZoom(z->parent);
}

void GraphView::mousePressEvent(QMouseEvent *e) {
    if (session->scanning() || !session->root())
        return;
    if (e->button() == Qt::BackButton)
        return zoomOut();
    if (e->button() == Qt::ForwardButton)
        return zoomIn();
    Node *n = nodeAt(e->position());
    if (!n)
        return;
    auto s = session->selection();
    if (e->button() == Qt::LeftButton) {
        if (e->modifiers() & Qt::ControlModifier) {
            const auto it = std::find(s.begin(), s.end(), n);
            it == s.end() ? s.push_back(n) : void(s.erase(it));
        } else {
            s = {n};
        }
        session->select(s, this);
    } else if (e->button() == Qt::RightButton && std::none_of(s.begin(), s.end(), [n](Node *x) { return Tree::isInside(n, x); })) {
        // The right button keeps a selection it is pressed on, so a menu works for a whole chosen folder.
        session->select({n}, this);
    }
}
void GraphView::mouseReleaseEvent(QMouseEvent *) {}
void GraphView::mouseDoubleClickEvent(QMouseEvent *e) {
    if (session->scanning() || e->button() != Qt::LeftButton)
        return;
    if (Node *n = stepTowards(nodeAt(e->position())))
        session->setZoom(n);
}
void GraphView::mouseMoveEvent(QMouseEvent *e) {
    if (session->root() && !session->scanning())
        emit hovered(nodeAt(e->position()));
}
void GraphView::leaveEvent(QEvent *) {
    emit hovered(nullptr);
}
void GraphView::wheelEvent(QWheelEvent *e) {
    if (session->scanning() || !session->root())
        return;
    wheel += e->angleDelta().y();
    if (std::abs(wheel) < 120)
        return;
    const bool in = wheel > 0;
    wheel = 0;
    if (!before.isNull())
        return; // one step at a time
    if (!in)
        zoomOut();
    else if (Node *n = stepTowards(nodeAt(e->position())))
        session->setZoom(n);
}
void GraphView::contextMenuEvent(QContextMenuEvent *e) {
    if (!session->scanning() && !session->selection().empty())
        emit menuWanted(e->reason() == QContextMenuEvent::Keyboard ? mapToGlobal(rect().center()) : e->globalPos());
}
void GraphView::keyPressEvent(QKeyEvent *e) {
    Node *n = session->current();
    const auto go = [&](Node *to) {
        if (to)
            session->select({to}, this);
    };
    if (!n || session->scanning())
        return QWidget::keyPressEvent(e);
    const auto siblings = [&]() -> const std::vector<Node *> * { return n->parent ? &session->tree()->largestFirst(n->parent, Settings::get().basis) : nullptr; };
    switch (e->key()) {
    case Qt::Key_Up: // to the folder around it
        if (n != session->zoom())
            go(n->parent);
        return;
    case Qt::Key_Down:
        if (n->dir) {
            const auto &k = session->tree()->largestFirst(n, Settings::get().basis);
            go(k.empty() ? nullptr : k.front());
        }
        return;
    case Qt::Key_Left:
    case Qt::Key_Right:
        if (const auto *s = siblings(); s && n != session->zoom()) {
            const auto it = std::find(s->begin(), s->end(), n);
            if (it != s->end() && e->key() == Qt::Key_Right && it + 1 != s->end())
                go(*(it + 1));
            else if (it != s->end() && e->key() == Qt::Key_Left && it != s->begin())
                go(*(it - 1));
        }
        return;
    case Qt::Key_Return:
    case Qt::Key_Enter: emit openWanted(n); return;
    default: QWidget::keyPressEvent(e);
    }
}

bool GraphView::event(QEvent *e) {
    if (e->type() == QEvent::ToolTip && session->root() && !session->scanning() && Settings::get().graphTips) {
        const auto *h = static_cast<QHelpEvent *>(e);
        const Node *n = nodeAt(h->pos());
        if (!n) {
            QToolTip::hideText();
            return true;
        }
        const Node *folder = Tree::folderOf(const_cast<Node *>(n));
        QString t = "<b>" + TreeModel::nameOf(n).toHtmlEscaped() + "</b>";
        if (folder)
            t += "<br>" + QString::fromUtf8(Tree::path(folder)).toHtmlEscaped();
        t += "<br>" + tr("%1 on disk, %2 long").arg(format::size(n->alloc), format::size(n->size));
        if (n->dir)
            t += "<br>" + tr("%1 files in %2 folders").arg(format::count(n->dir->files), format::count(n->dir->dirs));
        t += "<br>" + tr("%1 of everything").arg(format::percent(TreeModel::share(n, session->root())));
        if (folder && folder != session->root())
            t += ", " + tr("%1 of %2").arg(format::percent(TreeModel::share(n, folder)), TreeModel::nameOf(folder).toHtmlEscaped());
        if (n->time)
            t += "<br>" + tr("changed %1").arg(format::date(n->time));
        const QString s = TreeModel::stateOf(n);
        if (!s.isEmpty())
            t += "<br><i>" + s.toHtmlEscaped() + "</i>";
        QToolTip::showText(h->globalPos(), t, this, QRect(h->pos() - QPoint(2, 2), QSize(4, 4)));
        return true;
    }
    if (e->type() == QEvent::PaletteChange) // (a change of scale shows in the size in pixels, see ensure)
        invalidate();
    return QWidget::event(e);
}

// ---- treemap

void TreemapView::build(QSize pixels, qreal scale) {
    factor = scale;
    treemap::Style s = Settings::get().map;
    s.frameFrom = int(s.frameFrom * scale);
    tiles = treemap::build(*session->tree(), session->zoom(), pixels, Settings::get().basis, s, int((fontMetrics().height() + 4) * scale), [this](const Node *n) { return colorOf(n); });
}
void TreemapView::draw(QPainter &p, qreal scale) {
    const treemap::Style s = Settings::get().map;
    p.drawImage(0, 0, treemap::render(tiles, s, theme::canvas().rgb()));
    if (tiles.frames.empty())
        return;
    QFont f = font();
    f.setPixelSize(int(QFontInfo(f).pixelSize() * scale));
    p.setFont(f);
    const QFontMetrics fm(f);
    const int title = int((fontMetrics().height() + 4) * scale);
    const QColor base(s.frameColor);
    for (const auto &fr : tiles.frames) {
        const QColor c = base.lighter(100 + std::min(fr.depth, 6) * 14);
        p.fillRect(QRect(fr.rect.topLeft(), QSize(fr.rect.width(), title)), c);
        p.fillRect(QRect(fr.rect.left(), fr.rect.top(), 3, fr.rect.height()), c);
        p.fillRect(QRect(fr.rect.right() - 2, fr.rect.top(), 3, fr.rect.height()), c);
        p.fillRect(QRect(fr.rect.left(), fr.rect.bottom() - 2, fr.rect.width(), 3), c);
        p.setPen(c.darker(150));
        p.drawRect(fr.rect.adjusted(0, 0, -1, -1));
        p.setPen(c.lightness() < 140 ? Qt::white : Qt::black);
        const QRect t(fr.rect.left() + int(6 * scale), fr.rect.top(), fr.rect.width() - int(12 * scale), title);
        p.drawText(t, Qt::AlignVCenter | Qt::AlignLeft, fm.elidedText(TreeModel::nameOf(fr.node) + "  " + format::size(Tree::weight(fr.node, Settings::get().basis)), Qt::ElideRight, t.width()));
    }
}
Node *TreemapView::nodeAt(QPointF p) const {
    return tiles.nodeAt(QPoint(int(p.x() * factor), int(p.y() * factor)));
}
QRectF TreemapView::place(const Node *n) const {
    const QRect r = tiles.rectOf(n);
    return QRectF(r.x() / factor, r.y() / factor, r.width() / factor, r.height() / factor);
}
QPainterPath TreemapView::outline(const Node *n) const {
    QPainterPath p;
    if (!tiles.root || !Tree::isInside(n, tiles.root))
        return p;
    QRectF r = place(n);
    if (r.isEmpty())
        return p;
    // Inside the item where there is room, around it where there isn't.
    r = r.width() > 6 && r.height() > 6 ? r.adjusted(1.5, 1.5, -1.5, -1.5) : r.adjusted(-2, -2, 2, 2);
    p.addRect(r);
    return p;
}

// ---- sunburst

void SunburstView::build(QSize, qreal) {
    arcs.clear();
    center = QRectF(rect()).center();
    const double radius = std::min(width(), height()) / 2.0 - 8;
    inner = std::max(24.0, radius * 0.2);
    rings = std::clamp(int((radius - inner) / 26), 2, 9);
    thickness = (radius - inner) / rings;
    if (radius < 30)
        return;
    struct Todo {
        Node *node;
        double from, to;
        int ring;
    };
    std::vector<Todo> todo{{session->zoom(), 0, 1, 0}};
    while (!todo.empty()) {
        const Todo t = todo.back();
        todo.pop_back();
        if (t.ring >= rings || !t.node->dir)
            continue;
        const double total = double(Tree::weight(t.node, Settings::get().basis));
        const double visible = 1.2 / (2 * std::numbers::pi * (inner + thickness * (t.ring + 1))); // about a pixel wide
        double at = t.from;
        for (const Part &c : parts(t.node)) {
            const double w = (t.to - t.from) * double(c.weight) / total;
            if (w < visible)
                break; // the rest is smaller still
            arcs.push_back({c.node, at, at + w, t.ring});
            todo.push_back({c.node, at, at + w, t.ring + 1});
            at += w;
        }
    }
}
QPainterPath SunburstView::shape(const Arc &a) const {
    const double r1 = inner + thickness * a.ring, r2 = r1 + thickness;
    const double start = 90 - a.from * 360, sweep = -(a.to - a.from) * 360;
    const QRectF outerBox(center.x() - r2, center.y() - r2, 2 * r2, 2 * r2), innerBox(center.x() - r1, center.y() - r1, 2 * r1, 2 * r1);
    QPainterPath p;
    if (a.to - a.from > 0.9999) {
        p.addEllipse(outerBox);
        p.addEllipse(innerBox);
        return p;
    }
    p.arcMoveTo(outerBox, start);
    p.arcTo(outerBox, start, sweep);
    p.arcTo(innerBox, start + sweep, -sweep);
    p.closeSubpath();
    return p;
}
void SunburstView::draw(QPainter &p, qreal scale) {
    p.scale(scale, scale);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor gap = theme::canvas();
    p.setFont(font());
    const QFontMetricsF fm(font());
    for (const Arc &a : arcs) {
        const bool folder = a.node->dir != nullptr;
        QColor c = folder ? folderTint(a.node) : QColor(colorOf(a.node));
        if (folder && session->markedType() != ~0u)
            c = QColor(theme::dark() ? "#2a3138" : "#c3ccd2");
        const double middle = (inner + thickness * (a.ring + 0.5)), length = middle * (a.to - a.from) * 2 * std::numbers::pi;
        p.setPen(length > 4 ? QPen(gap, 1) : Qt::NoPen);
        p.setBrush(c);
        p.drawPath(shape(a));
        if (length < 34 || thickness < fm.height())
            continue;
        // Names follow the ring, upright on both halves.
        const double turn = (a.from + a.to) / 2;
        p.save();
        p.translate(center);
        const bool below = turn > 0.25 && turn < 0.75;
        p.rotate(turn * 360 + (below ? 180 : 0));
        const double chord = 2 * middle * std::sin(std::min(0.5, a.to - a.from) * std::numbers::pi) - 8;
        const QRectF box(-chord / 2, (below ? middle : -middle) - fm.height() / 2, chord, fm.height());
        // Only as long as the text stays inside the bent ring.
        const double sag = middle - std::sqrt(std::max(0.0, middle * middle - chord * chord / 4));
        const double fits = sag > (thickness - fm.height()) / 2 ? 2 * std::sqrt(std::max(0.0, middle * middle - std::pow(middle - (thickness - fm.height()) / 2, 2))) : chord;
        const QString name = fm.elidedText(TreeModel::nameOf(a.node), Qt::ElideRight, std::min(chord, fits));
        if (name.size() > 2) {
            p.setPen(c.lightnessF() > 0.52 ? QColor("#10181d") : QColor("#f3f7f9"));
            p.drawText(box, Qt::AlignCenter, name);
        }
        p.restore();
    }
    const QRectF hub(center.x() - inner + 2, center.y() - inner + 2, 2 * inner - 4, 2 * inner - 4);
    p.setPen(Qt::NoPen);
    p.setBrush(palette().color(QPalette::Window));
    p.drawEllipse(hub);
    p.setPen(palette().color(QPalette::WindowText));
    const Node *z = session->zoom();
    const QString name = TreeModel::nameOf(z);
    const double w = hub.width() * 0.84;
    p.drawText(hub, Qt::AlignCenter, fm.elidedText(z->kind == Kind::Root && name.size() > 1 ? name.section('/', -1) : name, Qt::ElideMiddle, w) + '\n' + format::size(Tree::weight(z, Settings::get().basis)));
}
Node *SunburstView::nodeAt(QPointF q) const {
    const QPointF d = q - center;
    const double r = std::hypot(d.x(), d.y());
    if (r < inner)
        return session->zoom();
    const int ring = int((r - inner) / thickness);
    if (ring >= rings)
        return nullptr;
    double turn = std::atan2(d.x(), -d.y()) / (2 * std::numbers::pi);
    if (turn < 0)
        turn += 1;
    for (const Arc &a : arcs)
        if (a.ring == ring && turn >= a.from && turn < a.to)
            return a.node;
    return nullptr;
}
QPainterPath SunburstView::outline(const Node *n) const {
    for (const Arc &a : arcs)
        if (a.node == n)
            return shape(a);
    QPainterPath p;
    if (n == session->zoom())
        p.addEllipse(center, inner - 2, inner - 2);
    return p;
}

// ---- flame graph

void FlameView::build(QSize, qreal) {
    bars.clear();
    const double row = fontMetrics().height() + 7;
    const int rows = std::max(1, int((height() - 4) / row));
    struct Todo {
        Node *node;
        double x, width;
        int depth;
    };
    std::vector<Todo> todo{{session->zoom(), 2, double(width() - 4), 0}};
    while (!todo.empty()) {
        const Todo t = todo.back();
        todo.pop_back();
        bars.push_back({t.node, QRectF(t.x, 2 + row * t.depth, t.width, row), t.depth});
        if (!t.node->dir || t.depth + 1 >= rows)
            continue;
        const double total = double(Tree::weight(t.node, Settings::get().basis));
        double x = t.x;
        for (const Part &c : parts(t.node)) {
            const double w = t.width * double(c.weight) / total;
            if (w < 0.7)
                break;
            todo.push_back({c.node, x, w, t.depth + 1});
            x += w;
        }
    }
}
void FlameView::draw(QPainter &p, qreal scale) {
    p.scale(scale, scale);
    p.setFont(font());
    const QFontMetricsF fm(font());
    for (const Bar &b : bars) {
        const bool folder = b.node->dir != nullptr;
        QColor c = folder ? folderTint(b.node) : QColor(colorOf(b.node));
        if (folder && session->markedType() != ~0u)
            c = QColor(theme::dark() ? "#2a3138" : "#c3ccd2");
        const QRectF r = b.rect.adjusted(0, 0, b.rect.width() > 3 ? -1 : 0, -1);
        QLinearGradient g(r.topLeft(), r.bottomLeft());
        g.setColorAt(0, c.lighter(112));
        g.setColorAt(1, c);
        p.fillRect(r, g);
        if (r.width() < 26)
            continue;
        p.setPen(c.lightnessF() > 0.52 ? QColor("#10181d") : QColor("#f3f7f9"));
        QString t = TreeModel::nameOf(b.node);
        const QString size = "  " + format::size(Tree::weight(b.node, Settings::get().basis));
        if (fm.horizontalAdvance(t + size) < r.width() - 8)
            t += size;
        p.drawText(r.adjusted(4, 0, -4, 0), Qt::AlignVCenter | Qt::AlignLeft, fm.elidedText(t, Qt::ElideRight, r.width() - 8));
    }
}
Node *FlameView::nodeAt(QPointF q) const {
    for (const Bar &b : bars)
        if (b.rect.contains(q))
            return b.node;
    return nullptr;
}
QRectF FlameView::place(const Node *n) const {
    for (const Bar &b : bars)
        if (b.node == n)
            return QRectF(b.rect.x(), b.rect.y(), std::max(1.0, b.rect.width()), height() - b.rect.y());
    return {};
}
QPainterPath FlameView::outline(const Node *n) const {
    QPainterPath p;
    for (const Bar &b : bars)
        if (b.node == n)
            p.addRect(b.rect.adjusted(1, 1, -2, -2));
    return p;
}

// ---- path and pane

Crumbs::Crumbs(Session *s, QWidget *parent) : QWidget(parent), session(s) {
    auto *l = new QHBoxLayout(this);
    l->setContentsMargins(4, 1, 4, 1);
    l->setSpacing(0);
    for (const auto signal : {&Session::reset, &Session::zoomChanged, &Session::stateChanged})
        connect(s, signal, this, &Crumbs::rebuild);
    connect(s, &Session::aboutToReset, this, [this] { qDeleteAll(findChildren<QToolButton *>()); });
    rebuild();
}
void Crumbs::rebuild() {
    auto *l = static_cast<QHBoxLayout *>(layout());
    while (QLayoutItem *i = l->takeAt(0)) {
        if (i->widget())
            i->widget()->deleteLater();
        delete i;
    }
    std::vector<Node *> way;
    for (Node *n = session->zoom(); n; n = n->parent)
        way.push_back(n);
    std::reverse(way.begin(), way.end());
    for (size_t k = 0; k < way.size(); ++k) {
        Node *n = way[k];
        if (k)
            l->addWidget(new QLabel("›"));
        auto *b = new QToolButton;
        b->setAutoRaise(true);
        b->setText(fontMetrics().elidedText(TreeModel::nameOf(n), Qt::ElideMiddle, 220));
        QPixmap dot(20, 20);
        dot.fill(Qt::transparent);
        QPainter p(&dot);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(k ? folderTint(n).lighter(theme::dark() ? 150 : 100) : palette().color(QPalette::Highlight));
        p.drawRoundedRect(QRectF(4, 4, 12, 12), 3, 3);
        p.end();
        b->setIcon(dot);
        b->setIconSize({10, 10});
        b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        b->setEnabled(!session->scanning());
        connect(b, &QToolButton::clicked, this, [this, n] { session->setZoom(n); });
        l->addWidget(b);
    }
    l->addStretch();
}

GraphPane::GraphPane(Session *s, QWidget *parent) : QWidget(parent), stack(new QStackedWidget) {
    auto *l = new QVBoxLayout(this);
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(0);
    l->addWidget(new Crumbs(s, this));
    l->addWidget(stack, 1);
    for (GraphView *v : std::initializer_list<GraphView *>{new TreemapView(s, stack), new SunburstView(s, stack), new FlameView(s, stack)}) {
        stack->addWidget(v);
        connect(v, &GraphView::menuWanted, this, &GraphPane::menuWanted);
        connect(v, &GraphView::hovered, this, &GraphPane::hovered);
        connect(v, &GraphView::openWanted, this, &GraphPane::openWanted);
    }
}
void GraphPane::setKind(GraphKind k) {
    stack->setCurrentIndex(int(k));
}
GraphView *GraphPane::view() const {
    return static_cast<GraphView *>(stack->currentWidget());
}
void GraphPane::invalidate() {
    for (int i = 0; i < stack->count(); ++i)
        static_cast<GraphView *>(stack->widget(i))->invalidate();
}
