// A scan with administrator rights. The window never runs as root: it starts this program a second time through
// pkexec, as a helper that only reads folders and passes what it finds back through a pipe.
#pragma once
#include "fsops.h"
#include "scanner.h"
#include <QProcess>

namespace helper {
// The helper's side: reads the request from stdin, writes batches to stdout. Returns the exit code.
int run();
// Deletes what stdin lists, with the same safeguards as fsops::erase, and prints the result as JSON.
int erase();
QByteArray eraseRequest(const std::vector<fsops::Target> &items, bool contentOnly);
fsops::Result eraseAnswer(const QByteArray &json);
// What pkexec has to start: this program, or the whole AppImage it runs from (root can't look into a user's mounted image).
QString program();
} // namespace helper

class AdminScan : public ScanSource {
public:
    // program: this executable, started through pkexec (or directly, for the tests)
    AdminScan(Tree &tree, const ScanOptions &options, const QString &program, bool elevate = true);
    ~AdminScan() override;
    void start(const std::vector<Node *> &folders);

    size_t take(std::vector<Batch> &out, size_t max, int ms) override;
    bool done() override;
    void pause(bool on) override;
    void cancel() override;
    QString problem() override { return trouble; }
    uint64_t excluded() override { return left; }

private:
    bool parse(std::vector<Batch> &out, size_t max);
    Tree &tree;
    ScanOptions options;
    QString program, trouble;
    bool elevate, ended = false;
    uint64_t left = 0;
    QProcess process;
    QByteArray buffer;
    qsizetype at = 0;
    std::vector<Node *> folders; // by the number both sides count up
};
