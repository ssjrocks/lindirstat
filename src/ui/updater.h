// Looks for a newer release on GitHub and installs it.
#pragma once
#include <QObject>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;

class Updater : public QObject {
    Q_OBJECT
public:
    explicit Updater(QObject *parent);
    void check(bool asked); // asked: also say when there is nothing new
    void install();
    void cancel();
    bool canInstall() const { return !asset.isEmpty(); }
    QString notes, page, version;
    static bool newer(const QString &a, const QString &b);
    static QString assetEnd(); // of the file this copy can update itself with; empty if it can't

signals:
    void available(const QString &version);
    void nothing(const QString &why);
    void progress(double part);
    void failed(const QString &why);
    void installed();

private:
    void got(bool asked);
    void finish(const QString &file);
    QNetworkAccessManager *net;
    QNetworkReply *reply = nullptr;
    QString name, digest;
    QUrl asset;
};
