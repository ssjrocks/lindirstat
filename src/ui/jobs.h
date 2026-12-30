// Work on the disk in the background, one job after the other, with a strip at the bottom of the window.
#pragma once
#include "core/fsops.h"
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QWidget>
#include <deque>
#include <mutex>
#include <thread>

class JobStrip : public QWidget {
    Q_OBJECT
public:
    using Work = std::function<fsops::Result(const std::atomic<bool> &stop, const fsops::Step &step)>;
    using Done = std::function<void(const fsops::Result &)>;
    explicit JobStrip(QWidget *parent);
    ~JobStrip() override;
    void add(const QString &title, Work work, Done done);
    bool busy() const { return worker.joinable(); }

signals:
    void idle();

private:
    struct Job {
        QString title;
        Work work;
        Done done;
    };
    void next();
    void tick();
    std::deque<Job> queue;
    Job now;
    std::thread worker;
    std::atomic<bool> stop = false, finished = false;
    std::mutex lock;
    QByteArray at;
    fsops::Result result;
    QTimer timer;
    QLabel *text;
    QPushButton *cancel;
};

namespace launch {
// Opens with the program set for the file's type.
void open(const QByteArray &path);
void openWith(const QByteArray &path, QWidget *parent);
void showInFiles(const std::vector<QByteArray> &paths);
bool terminal(const QByteArray &folder, const QStringList &command = {});
// The words that make "command" run in a terminal window that stays open afterwards.
QStringList staying(const QString &command, const QStringList &environment = {});
} // namespace launch
