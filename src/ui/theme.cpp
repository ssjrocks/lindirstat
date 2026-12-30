#include "theme.h"
#include "settings.h"
#include <QApplication>
#include <QFile>
#include <QGuiApplication>
#include <QHash>
#include <QMimeDatabase>
#include <QPainter>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>
#include <QStyleHints>

namespace theme {
static bool isDark = false;
static QHash<QString, QIcon> icons, fileIcons;

bool dark() { return isDark; }

static bool systemDark() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark;
#else
    static const bool d = QGuiApplication::palette().color(QPalette::Window).lightness() < 128;
    return d;
#endif
}

void apply(QApplication &app) {
    const Settings &s = Settings::get();
    static const qreal basePoints = app.font().pointSizeF() > 0 ? app.font().pointSizeF() : 10;
    if (!app.style() || app.style()->name().compare("fusion", Qt::CaseInsensitive))
        app.setStyle(QStyleFactory::create("Fusion"));
    isDark = s.look == Look::Dark || (s.look == Look::System && systemDark());
    QPalette p;
    const auto set = [&](QPalette::ColorRole r, const char *light, const char *night) { p.setColor(r, QColor(isDark ? night : light)); };
    set(QPalette::Window, "#eef1f3", "#1f262c");
    set(QPalette::WindowText, "#1d2830", "#dde5ea");
    set(QPalette::Base, "#ffffff", "#171d22");
    set(QPalette::AlternateBase, "#f5f8f9", "#1c2329");
    set(QPalette::Text, "#1d2830", "#dde5ea");
    set(QPalette::Button, "#e3e8eb", "#2a333a");
    set(QPalette::ButtonText, "#1d2830", "#dde5ea");
    set(QPalette::BrightText, "#ffffff", "#ffffff");
    set(QPalette::ToolTipBase, "#26313a", "#33404a");
    set(QPalette::ToolTipText, "#f2f6f8", "#f2f6f8");
    set(QPalette::Highlight, "#0f7c86", "#1a8c96");
    set(QPalette::HighlightedText, "#ffffff", "#ffffff");
    set(QPalette::Link, "#0a6c8a", "#5cc3d6");
    set(QPalette::PlaceholderText, "#8593a0", "#74838f");
    set(QPalette::Light, "#ffffff", "#3a464f");
    set(QPalette::Midlight, "#f2f5f6", "#323d45");
    set(QPalette::Mid, "#b9c3ca", "#3b464e");
    set(QPalette::Dark, "#9ba8b1", "#11161a");
    set(QPalette::Shadow, "#6f7c86", "#080b0d");
    for (const auto r : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, r, QColor(isDark ? "#66747f" : "#9aa7b0"));
    app.setPalette(p);
    QFont f = app.font();
    f.setPointSizeF(basePoints * s.fontPercent / 100);
    app.setFont(f);
    app.setStyleSheet("QToolTip{border:1px solid " + p.color(QPalette::Mid).name() + ";padding:4px;}"
                      "QToolBar{border:0;border-bottom:1px solid " + p.color(QPalette::Mid).name() + ";spacing:1px;padding:3px;}"
                      "QSplitter::handle{background:" + p.color(QPalette::Window).name() + ";}");
    icons.clear();
}

QList<QColor> levelColors() {
    return {"#0f7c86", "#d0772c", "#5a6fc0", "#4d9a4a", "#b8527f", "#97803a", "#3f93b5", "#8a5bb0"};
}
QList<QRgb> typeColors() {
    // Neighbours in the list differ in hue and in lightness, so they stay apart for colour-blind eyes too.
    return {0xff1fa3a8, 0xffe88b3a, 0xff5b74d6, 0xffa7c94b, 0xffd1558c, 0xfff2cb5a, 0xff6f4fa8, 0xff57c99b, 0xffc2502e, 0xff62b5e8,
            0xff8f7a3c, 0xffe79fc4, 0xff2f7d4f, 0xffb58be6, 0xffa84545, 0xff8fd3d6};
}
QRgb otherType(uint32_t i) {
    static const QRgb c[] = {0xff8b98a3, 0xff9d9486, 0xff7f93a0, 0xff958da3, 0xff879b8d};
    return c[i % 5];
}
QColor folderColor(uint32_t h) {
    // Slate to teal; files stand out against them.
    return QColor::fromHsl(int(185 + h % 40), int(38 + h / 40 % 22), isDark ? int(78 + h / 880 % 26) : int(150 + h / 880 % 28));
}
QRgb freeColor() { return isDark ? 0xff2c363e : 0xffd5dde2; }
QRgb unknownColor() { return isDark ? 0xff5a4a33 : 0xffd9c39a; }
QColor canvas() { return QColor(isDark ? "#12171b" : "#dfe5e9"); }
QColor quiet() { return QColor(isDark ? "#8fa0ac" : "#64737f"); }
QColor warning() { return QColor(isDark ? "#f0a35e" : "#b4540a"); }

QIcon icon(const QString &name) {
    const auto it = icons.constFind(name);
    if (it != icons.constEnd())
        return *it;
    QFile f(":/icons/" + name + ".svg");
    QIcon out;
    if (f.open(QIODevice::ReadOnly)) {
        const QByteArray svg = f.readAll();
        const QPalette p = QGuiApplication::palette();
        for (const auto &[mode, role] : {std::pair{QIcon::Normal, QPalette::Active}, {QIcon::Disabled, QPalette::Disabled}}) {
            QByteArray one = svg;
            one.replace("currentColor", p.color(role, QPalette::ButtonText).name().toLatin1());
            one.replace("accentColor", mode == QIcon::Normal ? (isDark ? "#3fc1c9" : "#0f7c86") : p.color(role, QPalette::ButtonText).name().toLatin1());
            // Drawn at several sizes by the SVG reader, so lines stay sharp on every screen scale.
            for (const int size : {16, 22, 32, 48, 64, 96}) {
                QByteArray sized = one;
                sized.replace("<svg ", "<svg width=\"" + QByteArray::number(size) + "\" height=\"" + QByteArray::number(size) + "\" ");
                out.addPixmap(QPixmap::fromImage(QImage::fromData(sized, "svg")), mode);
            }
        }
    }
    icons.insert(name, out);
    return out;
}

QIcon fileIcon(const QString &ext, bool folder) {
    const QString key = folder ? "/" : ext;
    const auto it = fileIcons.constFind(key);
    if (it != fileIcons.constEnd())
        return *it;
    QIcon i;
    if (folder) {
        i = QIcon::fromTheme("folder");
    } else {
        static const QMimeDatabase db;
        const QMimeType t = db.mimeTypeForFile("x" + ext, QMimeDatabase::MatchExtension);
        i = QIcon::fromTheme(t.iconName(), QIcon::fromTheme(t.genericIconName(), QIcon::fromTheme("text-x-generic")));
    }
    if (i.isNull())
        i = QApplication::style()->standardIcon(folder ? QStyle::SP_DirIcon : QStyle::SP_FileIcon);
    fileIcons.insert(key, i);
    return i;
}
} // namespace theme
