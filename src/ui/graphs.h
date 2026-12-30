// The pictures of the scan: treemap, sunburst and flame graph. They share zooming, selection, hints and menus.
#pragma once
#include "session.h"
#include "settings.h"
#include "treemap.h"
#include <QElapsedTimer>
#include <QPainterPath>
#include <QPixmap>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QWidget>

class GraphView : public QWidget {
    Q_OBJECT
public:
    GraphView(Session *session, QWidget *parent);
    void zoomIn();  // one folder closer to the selected item
    void zoomOut();
    void invalidate();
    virtual Node *nodeAt(QPointF p) const = 0;
    QPixmap picture(); // for tests and saving as an image

signals:
    void menuWanted(const QPoint &global);
    void hovered(Node *n);
    void openWanted(Node *n);

protected:
    virtual void build(QSize pixels, qreal scale) = 0;
    virtual void draw(QPainter &p, qreal scale) = 0;               // in device pixels
    virtual QPainterPath outline(const Node *n) const = 0;         // in widget coordinates; empty if not visible
    virtual QRectF place(const Node *) const { return {}; }        // where a zoom starts, if the view can tell

    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void leaveEvent(QEvent *) override;
    void wheelEvent(QWheelEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    bool event(QEvent *e) override;

    QRgb colorOf(const Node *n) const; // dimmed if another file type is highlighted
    struct Part {
        Node *node;
        int64_t weight;
    };
    // A folder's content with the files group dissolved, largest first.
    std::vector<Part> parts(Node *folder) const;

    Session *session;

private:
    void ensure();
    void busy(QPainter &p);
    Node *stepTowards(Node *n) const;

    QPixmap image, before;
    bool dirty = true;
    Node *shownRoot = nullptr, *lastRoot = nullptr;
    QTimer frames;
    QElapsedTimer moved;
    QRectF from; // widget coordinates: what grows to the whole view (zooming in) or shrinks from it (out)
    bool inwards = true;
    int wheel = 0;
};

class TreemapView : public GraphView {
    Q_OBJECT
public:
    using GraphView::GraphView;
    Node *nodeAt(QPointF p) const override;
    const treemap::Map &map() const { return tiles; }

protected:
    void build(QSize pixels, qreal scale) override;
    void draw(QPainter &p, qreal scale) override;
    QPainterPath outline(const Node *n) const override;
    QRectF place(const Node *n) const override;

private:
    treemap::Map tiles;
    qreal factor = 1;
};

class SunburstView : public GraphView {
    Q_OBJECT
public:
    using GraphView::GraphView;
    Node *nodeAt(QPointF p) const override;

protected:
    void build(QSize pixels, qreal scale) override;
    void draw(QPainter &p, qreal scale) override;
    QPainterPath outline(const Node *n) const override;

private:
    struct Arc {
        Node *node;
        double from, to; // parts of a full turn, clockwise from the top
        int ring;
    };
    QPainterPath shape(const Arc &a) const;
    std::vector<Arc> arcs;
    QPointF center;
    double inner = 0, thickness = 0;
    int rings = 0;
};

class FlameView : public GraphView {
    Q_OBJECT
public:
    using GraphView::GraphView;
    Node *nodeAt(QPointF p) const override;

protected:
    void build(QSize pixels, qreal scale) override;
    void draw(QPainter &p, qreal scale) override;
    QPainterPath outline(const Node *n) const override;
    QRectF place(const Node *n) const override;

private:
    struct Bar {
        Node *node;
        QRectF rect;
        int depth;
    };
    std::vector<Bar> bars;
};

// The way from the scanned place to the folder the graph shows.
class Crumbs : public QWidget {
    Q_OBJECT
public:
    Crumbs(Session *session, QWidget *parent);

private:
    void rebuild();
    Session *session;
};

// One of the graphs, with the path above it.
class GraphPane : public QWidget {
    Q_OBJECT
public:
    GraphPane(Session *session, QWidget *parent);
    void setKind(GraphKind k);
    GraphView *view() const;
    void invalidate();

signals:
    void menuWanted(const QPoint &global);
    void hovered(Node *n);
    void openWanted(Node *n);

private:
    QStackedWidget *stack;
};

QColor folderTint(const Node *n);
