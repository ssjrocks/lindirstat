// The scan that is open in the window: the tree, the scan filling it, and what is selected.
#pragma once
#include "core/scanner.h"
#include "core/tree.h"
#include <QColor>
#include <QElapsedTimer>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <memory>

class Session : public QObject {
    Q_OBJECT
public:
    explicit Session(QObject *parent = nullptr);
    ~Session() override;

    Tree *tree() const { return data.get(); }
    Node *root() const { return data ? data->root() : nullptr; }
    bool scanning() const { return source != nullptr; }
    bool paused() const { return isPaused; }
    bool fromFile() const { return loaded; } // a saved scan: nothing on the disk behind it for sure
    QString fileName() const { return file; }
    int64_t elapsed() const;
    uint64_t excluded() const { return leftOut; }
    double progress() const; // 0..1, or -1 if it can't be told

    void scan(const QStringList &places, bool admin);
    bool open(const QString &file, QString *problem);
    void refresh(const std::vector<Node *> &nodes);
    void refreshAll();
    void stop();
    void setPaused(bool on);
    // Takes items out that are no longer on the disk, and tells every view.
    void removeNodes(const std::vector<Node *> &nodes);
    // Looks again at items after something was done to them: gone ones leave, folders are read again.
    void recheck(const std::vector<Node *> &nodes);

    // Selection, shared by all views. `from` is the view that made the change.
    const std::vector<Node *> &selection() const { return selected; }
    void select(const std::vector<Node *> &nodes, QObject *from);
    Node *current() const { return selected.empty() ? nullptr : selected.back(); }
    // Where the graphs are zoomed in.
    Node *zoom() const { return zoomed ? zoomed : root(); }
    void setZoom(Node *n);

    QRgb colorOf(const Node *n) const;
    QRgb colorOfType(uint32_t ext) const { return ext < colors.size() ? colors[ext] : 0xff888888; }
    void setTypeColor(uint32_t ext, QRgb c);
    uint32_t markedType() const { return marked; } // file type highlighted in the graphs, or ~0
    void markType(uint32_t ext);
    void updateSpace();
    void setBasis(Basis b);
    void setGrouping(bool on);

signals:
    void aboutToReset(); // the tree is about to be deleted
    void reset();        // there is another tree
    void grown();        // more was read
    void finished(bool complete);
    void stateChanged(); // started, paused, resumed, ended
    void contentChanged(); // sizes or items changed outside a scan
    void removed(const std::vector<Node *> &nodes);
    void selectionChanged(QObject *from);
    void zoomChanged();
    void colorsChanged();
    void problem(const QString &text);

private:
    void begin(const std::vector<Node *> &folders, bool admin);
    void drain();
    void end(bool complete);
    void assignColors();
    void dropGone();

    std::unique_ptr<Tree> data;
    std::unique_ptr<ScanSource> source;
    std::vector<QByteArray> places;
    QTimer timer;
    QElapsedTimer clock;
    int64_t pausedFor = 0, lastTime = 0;
    QElapsedTimer pauseClock;
    bool isPaused = false, loaded = false, admin = false;
    uint64_t leftOut = 0;
    QString file;
    std::vector<Node *> selected;
    Node *zoomed = nullptr;
    std::vector<QRgb> colors;
    uint32_t marked = ~0u;
    int64_t expect = 0; // bytes in use on the scanned disks, for the progress
};
