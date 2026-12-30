#pragma once
#include "settings.h"
#include <QDialog>

class QTabWidget;
class QVBoxLayout;

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    explicit SettingsDialog(QWidget *parent, int page = 0);

signals:
    void applied();

private:
    void apply();
    void general();
    void folderTree();
    void graphs();
    void leavingOut();
    void duplicates();
    void commands();
    void questions();
    QVBoxLayout *page(const QString &title);

    QTabWidget *tabs;
    std::vector<std::function<void(Settings &)>> writers; // move the fields' values into the settings
    std::function<QString()> check;                       // a problem that keeps the window open
    QList<Cleanup> cleanups;
};

namespace integration {
// Entries in the file managers' menus: Files (Nautilus), Dolphin and Nemo.
bool installed();
bool set(bool on, QString *problem);
} // namespace integration
