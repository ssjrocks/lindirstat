// Working without a window: scan, write a report, exit.
#pragma once
#include <QStringList>

namespace cli {
// True if the arguments ask for something that needs no window.
bool wanted(int argc, char **argv);
int run(const QStringList &args);
QString help();
} // namespace cli
