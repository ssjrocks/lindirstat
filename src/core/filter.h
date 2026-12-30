// What a scan leaves out: folders and files by path or name, files by size or age.
#pragma once
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <vector>

enum class Compare : int8_t { Off = 0, Less = 1, Greater = 2 };

struct FilterSettings {
    bool regex = false;     // patterns are regular expressions instead of wildcards
    QStringList folders;    // left out with everything in them; matched against the whole path, or the name if no '/'
    QStringList files;      // the same for files
    Compare sizeOp = Compare::Off;
    int64_t size = 0;       // leave out files smaller / larger than this
    Compare ageOp = Compare::Off;
    int days = 0;           // leave out files changed less / more than this many days ago
    bool hidden = false;    // leave out names starting with a dot
};

class Filter {
public:
    Filter() = default;
    explicit Filter(const FilterSettings &s, int64_t now = 0);
    // Empty when every pattern is valid.
    static QString problem(const FilterSettings &s);

    bool wantsPaths() const { return !folderRules.empty() || !fileRules.empty() || hidden; }
    bool skipFolder(const char *path, const char *name) const;
    bool skipFile(const char *path, const char *name, int64_t size, int64_t time) const;
    bool active() const { return wantsPaths() || sizeOp != Compare::Off || ageOp != Compare::Off; }

private:
    struct Rule {
        QRegularExpression re;
        bool wholePath = false;
    };
    static std::vector<Rule> compile(const QStringList &patterns, bool regex, QString *problem);
    static bool matches(const std::vector<Rule> &rules, const char *path, const char *name);

    std::vector<Rule> folderRules, fileRules;
    Compare sizeOp = Compare::Off, ageOp = Compare::Off;
    int64_t size = 0, limit = 0;
    bool hidden = false;
};

// One pattern as a regular expression, for filters, search and the watcher alike.
QRegularExpression patternToRegex(const QString &pattern, bool regex, bool caseSensitive, bool whole);
