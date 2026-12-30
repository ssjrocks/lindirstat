#include "settings.h"
#include "theme.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

Settings &Settings::get() {
    static Settings s;
    return s;
}

static QString besideProgram() {
    return QCoreApplication::applicationDirPath() + "/lindirstat.ini";
}
// Settings travel with the program when a lindirstat.ini lies beside it, or its name ends in "-portable".
bool Settings::portable() {
    return QFileInfo(QCoreApplication::applicationFilePath()).completeBaseName().endsWith("-portable") || QFile::exists(besideProgram());
}
QString Settings::fileName() {
    const QString t = qEnvironmentVariable("LINDIRSTAT_SETTINGS");
    if (!t.isEmpty())
        return t;
    return portable() ? besideProgram() : QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/lindirstat/lindirstat.ini";
}

Settings::Settings() {
    load();
}

static QStringList hexes(const QList<QColor> &l) {
    QStringList s;
    for (const QColor &c : l)
        s << c.name();
    return s;
}

void Settings::load() {
    ini = std::make_unique<QSettings>(fileName(), QSettings::IniFormat);
    QSettings &s = *ini;
    const auto num = [&](const char *k, int d, int lo, int hi) { return std::clamp(s.value(k, d).toInt(), lo, hi); };
    const auto yes = [&](const char *k, bool d) { return s.value(k, d).toBool(); };
    look = Look(num("general/look", 0, 0, 2));
    fontPercent = num("general/font", 100, 70, 200);
    toolbarIcons = num("general/toolbarIcons", 22, 16, 48);
    units = Units(num("general/units", 0, 0, 2));
    seconds = yes("general/seconds", false);
    checkUpdates = yes("general/checkUpdates", true);
    nice = num("general/nice", 0, 0, 19);
    ioClass = num("general/ioClass", 0, 0, 3);
    if (ioClass == 1)
        ioClass = 0; // real time: not on offer
    threads = num("general/threads", 0, 0, 64);
    groupFiles = yes("tree/groupFiles", true);
    fullRow = yes("tree/fullRow", true);
    gridLines = yes("tree/gridLines", false);
    stripes = yes("tree/stripes", false);
    percentOfAll = yes("tree/percentOfAll", false);
    levels.clear();
    for (const QString &c : s.value("tree/levels", hexes(theme::levelColors())).toStringList())
        if (QColor(c).isValid())
            levels << QColor(c);
    if (levels.isEmpty())
        levels = theme::levelColors();
    crossMounts = yes("scan/crossMounts", false);
    findDupes = yes("scan/findDupes", false);
    filter.regex = yes("filter/regex", false);
    filter.folders = s.value("filter/folders").toStringList();
    filter.files = s.value("filter/files").toStringList();
    filter.sizeOp = Compare(num("filter/sizeOp", 0, 0, 2));
    filter.size = s.value("filter/size", 0).toLongLong();
    filter.ageOp = Compare(num("filter/ageOp", 0, 0, 2));
    filter.days = num("filter/days", 0, 0, 100000);
    filter.hidden = yes("filter/hidden", false);
    dupes.hash = Hash(num("dupes/hash", 0, 0, 5));
    dupes.smallest = std::max(1ll, s.value("dupes/smallest", 1).toLongLong());
    dupes.sparse = yes("dupes/sparse", false);
    dupes.network = yes("dupes/network", false);
    largestCount = num("scan/largestCount", 1000, 10, 100000);
    map.layout = treemap::Layout(num("map/layout", 0, 0, int(treemap::Layout::Count) - 1));
    map.brightness = num("map/brightness", 82, 10, 100);
    map.height = num("map/height", 42, 0, 100);
    map.falloff = num("map/falloff", 78, 10, 100);
    map.ambient = num("map/ambient", 22, 0, 100);
    map.lightX = num("map/lightX", -45, -100, 100);
    map.lightY = num("map/lightY", -60, -100, 100);
    map.grid = yes("map/grid", false);
    map.gridColor = QColor(s.value("map/gridColor", "#101418").toString()).rgb();
    map.frames = yes("map/frames", false);
    map.frameColor = QColor(s.value("map/frameColor", "#3a4653").toString()).rgb();
    map.frameFrom = num("map/frameFrom", 60, 20, 400);
    graph = GraphKind(num("graph/kind", 0, 0, 2));
    basis = Basis(num("graph/basis", 0, 0, 1));
    showFree = yes("graph/free", false);
    showUnknown = yes("graph/unknown", false);
    animate = yes("graph/animate", true);
    graphTips = yes("graph/tips", true);
    highlight = QColor(s.value("graph/highlight", "#ffffff").toString());
    arrangement = Arrangement(num("window/arrangement", 0, 0, 4));
    showTypes = yes("window/types", true);
    showGraph = yes("window/graph", true);
    showToolbar = yes("window/toolbar", true);
    showStatus = yes("window/status", true);
    askTrash = yes("ask/trash", false);
    askErase = yes("ask/erase", true);
    askCleanup = yes("ask/cleanup", true);
    askTools = yes("ask/tools", true);
    perms.files = yes("perms/files", true);
    perms.onlyDifferent = yes("perms/onlyDifferent", true);
    currency = s.value("costs/currency", "$").toString();
    tiers.clear();
    int n = s.beginReadArray("tiers");
    for (int i = 0; i < n; ++i) {
        s.setArrayIndex(i);
        tiers << CostTier{s.value("name").toString(), std::max(0.0, s.value("rate").toDouble())};
    }
    s.endArray();
    if (tiers.isEmpty()) // examples of the usual order of size, to be replaced with one's own prices
        tiers = {{tr("Fast"), 0.10}, {tr("Standard"), 0.023}, {tr("Rarely used"), 0.0125}, {tr("Archive"), 0.004}};
    cleanups.clear();
    n = s.beginReadArray("cleanups");
    for (int i = 0; i < n; ++i) {
        s.setArrayIndex(i);
        Cleanup c;
        c.title = s.value("title").toString();
        c.command = s.value("command").toString();
        c.enabled = s.value("enabled", true).toBool();
        c.files = s.value("files", true).toBool();
        c.folders = s.value("folders", true).toBool();
        c.places = s.value("places", false).toBool();
        c.each = s.value("each", false).toBool();
        c.ask = s.value("ask", true).toBool();
        c.terminal = s.value("terminal", false).toBool();
        c.after = std::clamp(s.value("after", 1).toInt(), 0, 2);
        cleanups << c;
    }
    s.endArray();
    if (!n && !s.contains("cleanups/size"))
        cleanups = {{tr("Pack into a .tar.zst beside it"), "tar --zstd -C \"$PARENT\" -cf \"$ITEM.tar.zst\" -- \"$NAME\"", true, false, true, false, false, true, true, 2},
                    {tr("Tidy a Git repository (git gc)"), "git gc", true, false, true, false, false, true, true, 1}};
    recent = s.value("recent").toStringList();
    format::units = units;
    format::showSeconds = seconds;
}

void Settings::save() {
    QSettings &s = *ini;
    s.setValue("general/look", int(look));
    s.setValue("general/font", fontPercent);
    s.setValue("general/toolbarIcons", toolbarIcons);
    s.setValue("general/units", int(units));
    s.setValue("general/seconds", seconds);
    s.setValue("general/checkUpdates", checkUpdates);
    s.setValue("general/nice", nice);
    s.setValue("general/ioClass", ioClass);
    s.setValue("general/threads", threads);
    s.setValue("tree/groupFiles", groupFiles);
    s.setValue("tree/fullRow", fullRow);
    s.setValue("tree/gridLines", gridLines);
    s.setValue("tree/stripes", stripes);
    s.setValue("tree/percentOfAll", percentOfAll);
    s.setValue("tree/levels", hexes(levels));
    s.setValue("scan/crossMounts", crossMounts);
    s.setValue("scan/findDupes", findDupes);
    s.setValue("filter/regex", filter.regex);
    s.setValue("filter/folders", filter.folders);
    s.setValue("filter/files", filter.files);
    s.setValue("filter/sizeOp", int(filter.sizeOp));
    s.setValue("filter/size", qlonglong(filter.size));
    s.setValue("filter/ageOp", int(filter.ageOp));
    s.setValue("filter/days", filter.days);
    s.setValue("filter/hidden", filter.hidden);
    s.setValue("dupes/hash", int(dupes.hash));
    s.setValue("dupes/smallest", qlonglong(dupes.smallest));
    s.setValue("dupes/sparse", dupes.sparse);
    s.setValue("dupes/network", dupes.network);
    s.setValue("scan/largestCount", largestCount);
    s.setValue("map/layout", int(map.layout));
    s.setValue("map/brightness", map.brightness);
    s.setValue("map/height", map.height);
    s.setValue("map/falloff", map.falloff);
    s.setValue("map/ambient", map.ambient);
    s.setValue("map/lightX", map.lightX);
    s.setValue("map/lightY", map.lightY);
    s.setValue("map/grid", map.grid);
    s.setValue("map/gridColor", QColor(map.gridColor).name());
    s.setValue("map/frames", map.frames);
    s.setValue("map/frameColor", QColor(map.frameColor).name());
    s.setValue("map/frameFrom", map.frameFrom);
    s.setValue("graph/kind", int(graph));
    s.setValue("graph/basis", int(basis));
    s.setValue("graph/free", showFree);
    s.setValue("graph/unknown", showUnknown);
    s.setValue("graph/animate", animate);
    s.setValue("graph/tips", graphTips);
    s.setValue("graph/highlight", highlight.name());
    s.setValue("window/arrangement", int(arrangement));
    s.setValue("window/types", showTypes);
    s.setValue("window/graph", showGraph);
    s.setValue("window/toolbar", showToolbar);
    s.setValue("window/status", showStatus);
    s.setValue("ask/trash", askTrash);
    s.setValue("ask/erase", askErase);
    s.setValue("ask/cleanup", askCleanup);
    s.setValue("ask/tools", askTools);
    s.setValue("perms/files", perms.files);
    s.setValue("perms/onlyDifferent", perms.onlyDifferent);
    s.setValue("costs/currency", currency);
    s.remove("tiers");
    s.beginWriteArray("tiers", int(tiers.size()));
    for (int i = 0; i < tiers.size(); ++i) {
        s.setArrayIndex(i);
        s.setValue("name", tiers[i].name);
        s.setValue("rate", tiers[i].rate);
    }
    s.endArray();
    s.remove("cleanups");
    s.beginWriteArray("cleanups", int(cleanups.size()));
    for (int i = 0; i < cleanups.size(); ++i) {
        const Cleanup &c = cleanups[i];
        s.setArrayIndex(i);
        s.setValue("title", c.title);
        s.setValue("command", c.command);
        s.setValue("enabled", c.enabled);
        s.setValue("files", c.files);
        s.setValue("folders", c.folders);
        s.setValue("places", c.places);
        s.setValue("each", c.each);
        s.setValue("ask", c.ask);
        s.setValue("terminal", c.terminal);
        s.setValue("after", c.after);
    }
    s.endArray();
    s.setValue("recent", recent);
    s.sync();
    format::units = units;
    format::showSeconds = seconds;
}

bool Settings::exportTo(const QString &file) {
    save();
    QFile::remove(file);
    return QFile::copy(fileName(), file);
}
bool Settings::importFrom(const QString &file) {
    const QSettings in(file, QSettings::IniFormat);
    if (in.status() != QSettings::NoError || !in.contains("general/look"))
        return false;
    ini->clear();
    for (const QString &k : in.allKeys())
        ini->setValue(k, in.value(k));
    ini->sync();
    load();
    emit changed();
    return true;
}
void Settings::reset() {
    ini->clear();
    ini->sync();
    load();
    emit changed();
}
