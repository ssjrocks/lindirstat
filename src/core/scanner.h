// Reads folders with several threads. The threads only create nodes and queue finished batches; whoever owns the tree
// takes the batches and attaches them.
#pragma once
#include "filter.h"
#include "tree.h"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <thread>

struct ScanOptions {
    bool crossMounts = false; // follow other file systems mounted inside the chosen places
    bool group = true;        // put the files of a folder that also has subfolders into a group
    FilterSettings filter;
    int threads = 0; // 0: chosen from the processor and the kind of disk
    int nice = 0;    // 0 to 19
    int ioClass = 0; // 0: normal, 2: low, 3: only when the disk is idle
};

// Where batches come from: the scanner itself, or a scan running as administrator in another process.
class ScanSource {
public:
    virtual ~ScanSource() = default;
    // Moves up to max finished batches into out; waits up to ms milliseconds for the first one.
    virtual size_t take(std::vector<Batch> &out, size_t max, int ms) = 0;
    virtual bool done() = 0; // everything was read and taken
    virtual void pause(bool on) = 0;
    virtual void cancel() = 0;
    virtual QString problem() { return {}; }
    virtual uint64_t excluded() { return 0; }
};

class Scanner : public ScanSource {
public:
    Scanner(Tree &tree, const ScanOptions &options);
    ~Scanner() override;
    void start(const std::vector<Node *> &folders);

    size_t take(std::vector<Batch> &out, size_t max, int ms) override;
    bool done() override;
    void pause(bool on) override;
    void cancel() override;
    uint64_t excluded() override;

    static int threadsFor(const ScanOptions &o, uint32_t dev);

    struct State;

private:
    std::shared_ptr<State> s;
    std::vector<std::thread> threads;
};

// Reads one file's details into a node (type, sizes, owner, dates). False if it's gone.
bool readNode(int folder, const char *name, Node &out, uint64_t *attributes = nullptr);
