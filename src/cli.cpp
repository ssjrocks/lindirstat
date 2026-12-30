#include "cli.h"
#include "core/dupes.h"
#include "core/format.h"
#include "core/perms.h"
#include "core/report.h"
#include "core/scanner.h"
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSaveFile>
#include <cstdio>
#include <cstring>

// Exit codes: 0 done, 1 it failed, 2 a report was written but parts of the scan are missing.
namespace cli {
static const char *const switches[] = {"--save-to", "--save-dupes-to", "--save-perms-to", "--help", "-h", "--version", "-v", "--scan-helper"};

bool wanted(int argc, char **argv) {
    for (int i = 1; i < argc; ++i)
        for (const char *s : switches)
            if (!strcmp(argv[i], s) || (s[1] == '-' && !strncmp(argv[i], s, strlen(s)) && argv[i][strlen(s)] == '='))
                return true;
    return false;
}

static void define(QCommandLineParser &p) {
    p.setApplicationDescription(QCoreApplication::translate("cli", "Shows what takes the room on your disks.\n\n"
                                                                   "Without a --save option the window opens and scans the given places."));
    p.addPositionalArgument("place", QCoreApplication::translate("cli", "Folders or mount points to scan."), "[place...]");
    p.addOptions({
        {"load-from", QCoreApplication::translate("cli", "Open a saved scan instead of scanning."), "file"},
        {"save-to", QCoreApplication::translate("cli", "Write the scan to a .csv or .json file and exit; - writes CSV to the terminal."), "file"},
        {"save-dupes-to", QCoreApplication::translate("cli", "Write files with the same content and exit."), "file"},
        {"save-perms-to", QCoreApplication::translate("cli", "Write owners and permissions and exit."), "file"},
        {"all-perms", QCoreApplication::translate("cli", "With --save-perms-to: every item, not only those that differ from their folder.")},
        {"other-disks", QCoreApplication::translate("cli", "Also scan other file systems mounted inside the places.")},
        {"exclude", QCoreApplication::translate("cli", "Leave out folders and files that match (* and ? allowed). Can be given several times."), "pattern"},
        {"threads", QCoreApplication::translate("cli", "Number of folders to read at the same time."), "n"},
    });
    p.addHelpOption();
    p.addVersionOption();
}

QString help() {
    QCommandLineParser p;
    define(p);
    return p.helpText();
}

static void say(const QString &s) {
    fprintf(stderr, "lindirstat: %s\n", qUtf8Printable(s));
}

static bool write(const QString &name, const std::function<bool(QIODevice &, report::Format)> &save) {
    if (name == "-") {
        QFile out;
        return out.open(stdout, QIODevice::WriteOnly) && save(out, report::Format::Csv) && out.flush();
    }
    QSaveFile f(name); // an older report stays intact if this one can't be finished
    if (!f.open(QIODevice::WriteOnly) || !save(f, report::formatFor(name)) || !f.commit()) {
        say(QCoreApplication::translate("cli", "can't write %1: %2").arg(name, f.errorString()));
        return false;
    }
    return true;
}

int run(const QStringList &args) {
    QCommandLineParser p;
    define(p);
    p.process(args); // (answers --help and --version, and exits on unknown options)
    std::unique_ptr<Tree> tree;
    uint32_t failed = 0;
    if (p.isSet("load-from")) {
        QFile f(p.value("load-from"));
        QString why;
        if (!f.open(QIODevice::ReadOnly))
            why = f.errorString();
        else
            tree = report::load(f, false, &why);
        if (!tree) {
            say(p.value("load-from") + ": " + why);
            return 1;
        }
    } else {
        std::vector<QByteArray> places;
        for (const QString &a : p.positionalArguments()) {
            const QFileInfo i(a);
            if (!i.isDir()) {
                say(QCoreApplication::translate("cli", "%1 is not a folder.").arg(a));
                return 1;
            }
            places.push_back(QFile::encodeName(QDir::cleanPath(i.absoluteFilePath())));
        }
        if (places.empty()) {
            say(QCoreApplication::translate("cli", "say which folder to scan."));
            return 1;
        }
        tree = std::make_unique<Tree>();
        ScanOptions o;
        o.group = false;
        o.crossMounts = p.isSet("other-disks");
        o.threads = p.value("threads").toInt();
        o.filter.folders = o.filter.files = p.values("exclude");
        tree->setGroupingForScan(false);
        Scanner s(*tree, o);
        s.start(tree->setPlaces(places));
        std::vector<Batch> batches;
        while (!s.done()) {
            batches.clear();
            s.take(batches, 1000, 100);
            for (Batch &b : batches) {
                if (b.error)
                    say(QString::fromUtf8(Tree::path(b.dir)) + ": " + format::error(b.error));
                tree->attach(b);
            }
        }
        tree->finish(false);
    }
    failed = tree->root()->dir->errors;

    if (p.isSet("save-to") && !write(p.value("save-to"), [&](QIODevice &d, report::Format f) { return report::saveTree(d, *tree, f); }))
        return 1;
    if (p.isSet("save-dupes-to")) {
        DupeFinder d(*tree, tree->root(), {});
        d.start();
        d.wait();
        failed += uint32_t(d.progress().unreadable);
        std::vector<DupeGroup> groups = d.take();
        std::sort(groups.begin(), groups.end(), [](const DupeGroup &a, const DupeGroup &b) {
            const auto wa = a.size * int64_t(a.files.size() - 1), wb = b.size * int64_t(b.files.size() - 1);
            return wa != wb ? wa > wb : a.hash < b.hash;
        });
        if (!write(p.value("save-dupes-to"), [&](QIODevice &o, report::Format f) { return report::saveDupes(o, groups, f); }))
            return 1;
    }
    if (p.isSet("save-perms-to")) {
        PermReader r(tree->root(), {true, !p.isSet("all-perms")});
        r.start();
        r.wait();
        const auto entries = r.take();
        if (!write(p.value("save-perms-to"), [&](QIODevice &o, report::Format f) { return report::savePerms(o, entries, f); }))
            return 1;
    }
    if (failed)
        say(QCoreApplication::translate("cli", "incomplete: %1 folders or files couldn't be read.").arg(failed));
    return failed ? 2 : 0;
}
} // namespace cli
