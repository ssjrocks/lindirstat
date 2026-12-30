// Colours, fonts and icons.
#pragma once
#include <QColor>
#include <QIcon>
#include <QList>

class QApplication;

namespace theme {
void apply(QApplication &app); // from the settings
bool dark();
QList<QColor> levelColors();   // default colours of the share bars
QList<QRgb> typeColors();      // for the file types that take the most room
QRgb otherType(uint32_t i);    // for the rest
QColor folderColor(uint32_t hash); // flame graph and sunburst folders
QRgb freeColor();
QRgb unknownColor();
QColor canvas();               // behind the graphs
QColor quiet();                // secondary text
QColor warning();
QIcon icon(const QString &name); // res/icons/<name>.svg in the text colour
QIcon fileIcon(const QString &extension, bool folder);
} // namespace theme
