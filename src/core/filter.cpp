#include "filter.h"
#include <QCoreApplication>
#include <ctime>

QRegularExpression patternToRegex(const QString &pattern, bool regex, bool caseSensitive, bool whole) {
    QString p = pattern;
    if (!regex) {
        // * and ? only: brackets are common in real file names, so they stand for themselves.
        QString out;
        for (const QChar c : pattern) {
            if (c == '*')
                out += ".*";
            else if (c == '?')
                out += '.';
            else
                out += QRegularExpression::escape(QString(c));
        }
        p = out;
        if (whole)
            p = "\\A(?:" + p + ")\\z";
    }
    QRegularExpression re(p, QRegularExpression::DotMatchesEverythingOption |
                                 (caseSensitive ? QRegularExpression::NoPatternOption : QRegularExpression::CaseInsensitiveOption));
    return re;
}

std::vector<Filter::Rule> Filter::compile(const QStringList &patterns, bool regex, QString *problem) {
    std::vector<Rule> out;
    for (const QString &line : patterns) {
        QString p = line.trimmed();
        if (p.isEmpty())
            continue;
        while (!regex && p.size() > 1 && p.endsWith('/'))
            p.chop(1);
        Rule r{patternToRegex(p, regex, true, true), p.contains('/')};
        if (!r.re.isValid()) {
            if (problem && problem->isEmpty())
                *problem = QCoreApplication::translate("Filter", "“%1” isn't a valid regular expression: %2").arg(p, r.re.errorString());
            continue;
        }
        r.re.optimize();
        out.push_back(std::move(r));
    }
    return out;
}

Filter::Filter(const FilterSettings &s, int64_t now)
    : folderRules(compile(s.folders, s.regex, nullptr)), fileRules(compile(s.files, s.regex, nullptr)), sizeOp(s.sizeOp), ageOp(s.ageOp), size(s.size),
      limit((now ? now : int64_t(time(nullptr))) - int64_t(s.days) * 86400), hidden(s.hidden) {}

QString Filter::problem(const FilterSettings &s) {
    QString p;
    compile(s.folders, s.regex, &p);
    compile(s.files, s.regex, &p);
    return p;
}

bool Filter::matches(const std::vector<Rule> &rules, const char *path, const char *name) {
    if (rules.empty())
        return false;
    const QString n = QString::fromUtf8(name);
    QString p;
    for (const Rule &r : rules) {
        if (r.wholePath && p.isEmpty())
            p = QString::fromUtf8(path);
        if (r.re.match(r.wholePath ? p : n).hasMatch())
            return true;
    }
    return false;
}

bool Filter::skipFolder(const char *path, const char *name) const {
    return (hidden && name[0] == '.') || matches(folderRules, path, name);
}

bool Filter::skipFile(const char *path, const char *name, int64_t bytes, int64_t time) const {
    if (hidden && name[0] == '.')
        return true;
    if ((sizeOp == Compare::Less && bytes < size) || (sizeOp == Compare::Greater && bytes > size))
        return true;
    // "Less than N days ago" means after the limit.
    if ((ageOp == Compare::Less && time > limit) || (ageOp == Compare::Greater && time < limit))
        return true;
    return matches(fileRules, path, name);
}
