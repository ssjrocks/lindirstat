// Saved results as CSV or JSON, and reading them back.
#pragma once
#include "dupes.h"
#include "perms.h"
#include "tree.h"
#include <QIODevice>
#include <memory>

namespace report {
enum class Format { Csv, Json };
Format formatFor(const QString &fileName); // by its ending; CSV unless it's .json

bool saveTree(QIODevice &to, const Tree &tree, Format f);
bool saveDupes(QIODevice &to, const std::vector<DupeGroup> &groups, Format f);
bool savePerms(QIODevice &to, const std::vector<PermEntry> &entries, Format f);

// Null with a reason if the file isn't a saved scan.
std::unique_ptr<Tree> load(QIODevice &from, bool grouping, QString *problem);
} // namespace report
