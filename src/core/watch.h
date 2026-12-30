// Reports changes below the scanned places as they happen (inotify).
#pragma once
#include <QByteArray>
#include <QObject>
#include <QString>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

struct Change {
    enum Type : uint8_t { Created, Deleted, Modified, MovedIn, MovedOut, Attributes, Lost };
    Type type = Modified;
    bool folder = false;
    int64_t time = 0; // ms since 1970
    int64_t size = -1;
    QByteArray path;
};
QString changeName(Change::Type t);

class Watcher : public QObject {
    Q_OBJECT
public:
    explicit Watcher(QObject *parent = nullptr);
    ~Watcher() override;
    // Folders as absolute paths. Watches are set up in the background.
    void start(std::vector<QByteArray> folders);
    void stop();
    bool running() const { return on; }
    std::vector<Change> take();
    size_t watched() const { return count; }
    size_t wanted() const { return asked; }
    int error() const { return failure; } // errno when watching couldn't start or is incomplete
    static int64_t limit();               // the system's highest number of watched folders per user

signals:
    void changed(); // something to take(); comes at most a few times a second

private:
    void run(std::vector<QByteArray> folders);
    bool watch(const QByteArray &folder);
    void push(Change c);

    int fd = -1, wake = -1;
    std::atomic<bool> on = false, quit = false;
    std::atomic<size_t> count = 0, asked = 0;
    std::atomic<int> failure = 0;
    std::unordered_map<int, QByteArray> byWatch;
    std::mutex lock;
    std::vector<Change> pending;
    std::thread thread;
};
