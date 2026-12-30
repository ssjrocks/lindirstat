// Finds files with the same content: first by size, then by the start of the file, then by a hash of all of it.
#pragma once
#include "tree.h"
#include <QString>
#include <atomic>
#include <functional>
#include <mutex>
#include <thread>

enum class Hash : int { XXH3 = 0, SHA256, SHA512, SHA1, MD5, BLAKE2b };
QString hashName(Hash h);

struct DupeOptions {
    Hash hash = Hash::XXH3;
    int64_t smallest = 1;     // leave out smaller files
    bool sparse = false;      // for files over 64 MiB, hash samples only and call the result probable
    bool network = false;     // also read files on network drives
    int threads = 0;
};

struct DupeGroup {
    QByteArray hash;
    int64_t size = 0;
    bool probable = false; // compared by samples only
    std::vector<Node *> files;
};

class DupeFinder {
public:
    struct Progress {
        uint64_t filesDone = 0, filesTotal = 0;
        int64_t bytesDone = 0, bytesTotal = 0;
        uint64_t unreadable = 0;
        bool done = false;
    };
    // Collects the candidates from the tree right away; reading happens in the background.
    DupeFinder(const Tree &tree, Node *under, const DupeOptions &options);
    ~DupeFinder();
    void start();
    void cancel() { stop = true; }
    void pause(bool on) { paused = on; }
    Progress progress() const;
    std::vector<DupeGroup> take(); // groups found since the last call
    void wait();

private:
    struct Candidate {
        Node *node;
        QByteArray path;
    };
    using Set = std::vector<Candidate>;
    void run();
    void handle(const Set &sameSize);

    DupeOptions options;
    std::vector<Set> sets;
    std::atomic<size_t> next = 0;
    std::atomic<bool> stop = false, paused = false, finished = false;
    std::atomic<uint64_t> filesDone = 0, unreadable = 0;
    std::atomic<int64_t> bytesDone = 0;
    uint64_t filesTotal = 0;
    int64_t bytesTotal = 0;
    int threadCount = 1;
    std::atomic<int> running = 0;
    mutable std::mutex lock;
    std::vector<DupeGroup> found;
    std::vector<std::thread> threads;
};

// The hash of a file's whole content as lowercase hex; empty on failure or when stopped.
QByteArray hashFile(const QByteArray &path, Hash h, const std::atomic<bool> *stop = nullptr, const std::function<void(int64_t)> &read = {});
// Byte by byte.
bool sameContent(const QByteArray &a, const QByteArray &b);
