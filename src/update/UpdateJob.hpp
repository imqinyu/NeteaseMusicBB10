#ifndef TEST_UPDATE_JOB_HPP
#define TEST_UPDATE_JOB_HPP

#include <QAtomicInt>
#include <QThread>
#include <QUrl>
#include <QVariantMap>

class UpdateJob : public QThread
{
    Q_OBJECT

public:
    enum Operation { Check, Download, LocalPackage, Install };

    UpdateJob(Operation operation, const QUrl& source, const QString& packageName,
              const QString& installedVersion, const QString& assetPattern);

    static int compareVersions(const QString& a, const QString& b, int parts = 4);
    static QString versionFromTag(const QString& tag);
    static QString architecture();
    void cancel() { m_cancelled.fetchAndStoreOrdered(1); }
    bool cancelled() { return m_cancelled.fetchAndAddOrdered(0) != 0; }
    void reportProgress(int percent) { emit progressChanged(percent); }

    Operation operation;
    QVariantMap release;
    QString localPath;
    QString installPath;
    QString error;
    QString savedPath;
    QString installLog;
    bool installedSelf;

signals:
    void progressChanged(int percent);

protected:
    void run();

private:
    void check();
    void preparePackage();
    void install();
    bool allowedUrl(const QUrl& url) const;
    bool validatePackage(const QString& path);

    QUrl m_source;
    QString m_packageName;
    QString m_installedVersion;
    QString m_assetPattern;
    QAtomicInt m_cancelled;
};

#endif
