// Smaller windows: choosing what to scan, properties, and lists of problems.
#pragma once
#include "core/volumes.h"
#include "session.h"
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRadioButton>
#include <QTreeWidget>

class PlacesDialog : public QDialog {
    Q_OBJECT
public:
    explicit PlacesDialog(QWidget *parent);
    ~PlacesDialog() override;
    QStringList places() const;
    bool asAdmin() const { return admin->isChecked(); }

private:
    void readVolumes();
    void addFolders(const QStringList &folders);
    void check();
    void store();
    bool eventFilter(QObject *o, QEvent *e) override;
    QRadioButton *all, *some, *own;
    QTreeWidget *disks;
    QListWidget *folders;
    QCheckBox *dupes, *cross, *admin;
    QDialogButtonBox *buttons;
    struct Reading;
    std::shared_ptr<Reading> reading;
};

class PropertiesDialog : public QDialog {
    Q_OBJECT
public:
    PropertiesDialog(Session *session, const std::vector<Node *> &nodes, QWidget *parent);
    ~PropertiesDialog() override;

private:
    std::shared_ptr<std::atomic<bool>> stop;
};

// A question or message with a list too long for a message box. Returns true for the main button.
bool askWithList(QWidget *parent, const QString &title, const QString &text, const QStringList &list, const QString &yes, bool *never = nullptr, const QString &no = {});
void showProblems(QWidget *parent, const QString &text, const QStringList &problems);
void showAbout(QWidget *parent);
