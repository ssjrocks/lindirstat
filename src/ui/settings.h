// Everything the user can set, kept in one place and saved as an INI file.
#pragma once
#include "core/dupes.h"
#include "core/filter.h"
#include "core/format.h"
#include "core/perms.h"
#include "core/scanner.h"
#include "treemap.h"
#include <QColor>
#include <QObject>
#include <QSettings>
#include <memory>

// A command of the user's own in the Clean up menu.
struct Cleanup {
    QString title, command;
    bool enabled = true;
    bool files = true, folders = true, places = false;
    bool each = false;     // run in every folder below the chosen one as well
    bool ask = true;
    bool terminal = false; // show it in a terminal
    int after = 1;         // 0 nothing, 1 refresh the item, 2 refresh its folder
};

struct CostTier {
    QString name;
    double rate = 0; // per GB (10^9 bytes) and month
};

enum class Look : int { System = 0, Light, Dark };
enum class GraphKind : int { Treemap = 0, Sunburst, Flame };
enum class Arrangement : int { GraphBelow = 0, GraphRight, TypesLeft, TypesBelow, GraphTop };

class Settings : public QObject {
    Q_OBJECT
public:
    static Settings &get();
    static bool portable();
    static QString fileName();
    void load();
    void save();
    bool exportTo(const QString &file);
    bool importFrom(const QString &file);
    void reset();
    QSettings &store() { return *ini; } // window positions, column widths and the like

    // General
    Look look = Look::System;
    int fontPercent = 100;
    int toolbarIcons = 22;
    Units units = Units::Binary;
    bool seconds = false;
    bool checkUpdates = true;
    int nice = 0, ioClass = 0, threads = 0;
    // Tree
    bool groupFiles = true;
    bool fullRow = true, gridLines = false, stripes = false;
    bool percentOfAll = false; // shares of the whole scan instead of the parent folder
    QList<QColor> levels;      // colours of the share bars, by depth
    // Scan
    bool crossMounts = false;
    bool findDupes = false;
    FilterSettings filter;
    DupeOptions dupes;
    int largestCount = 1000;
    // Graph
    treemap::Style map;
    GraphKind graph = GraphKind::Treemap;
    Basis basis = Basis::Disk;
    bool showFree = false, showUnknown = false;
    bool animate = true, graphTips = true;
    QColor highlight;
    // Window
    Arrangement arrangement = Arrangement::GraphBelow;
    bool showTypes = true, showGraph = true, showToolbar = true, showStatus = true;
    // Questions
    bool askTrash = false, askErase = true, askCleanup = true, askTools = true;
    // Permissions
    PermOptions perms;
    // Costs
    QList<CostTier> tiers;
    QString currency;
    QList<Cleanup> cleanups;
    QStringList recent; // places scanned lately, one entry per scan, places separated by '\n'

signals:
    void changed();

private:
    Settings();
    std::unique_ptr<QSettings> ini;
};
