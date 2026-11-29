#ifndef TEST_SOFTWARE_UPDATER_HPP
#define TEST_SOFTWARE_UPDATER_HPP

#include "UpdateJob.hpp"

#include <bb/cascades/GroupDataModel>
#include <bb/system/SystemDialog>
#include <bb/system/SystemProgressDialog>
#include <bb/system/SystemToast>
#include <bb/system/SystemUiResult>
#include <QDateTime>
#include <QSettings>
#include <QTimer>

class SoftwareUpdater : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString installedVersion READ installedVersion CONSTANT)
    Q_PROPERTY(QString buildDate READ buildDate CONSTANT)
    Q_PROPERTY(QObject* historyModel READ historyModel CONSTANT)
    Q_PROPERTY(bool historyAvailable READ historyAvailable CONSTANT)
    Q_PROPERTY(bool checkOnStartup READ checkOnStartup WRITE setCheckOnStartup NOTIFY preferencesChanged)
    Q_PROPERTY(int intervalDays READ intervalDays WRITE setIntervalDays NOTIFY preferencesChanged)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(bool checking READ checking NOTIFY changed)
    Q_PROPERTY(bool preparing READ preparing NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY changed)
    Q_PROPERTY(bool downloading READ downloading NOTIFY changed)
    Q_PROPERTY(bool installing READ installing NOTIFY changed)
    Q_PROPERTY(bool installReady READ installReady NOTIFY changed)
    Q_PROPERTY(int progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY changed)
    Q_PROPERTY(QString releaseVersion READ releaseVersion NOTIFY changed)
    Q_PROPERTY(QString releaseDate READ releaseDate NOTIFY changed)
    Q_PROPERTY(QString releaseSize READ releaseSize NOTIFY changed)
    Q_PROPERTY(QString releaseNotes READ releaseNotes NOTIFY changed)

public:
    explicit SoftwareUpdater(QObject* parent = 0);
    ~SoftwareUpdater();
    void start();

    QString installedVersion() const { return m_version.section('.', 0, 2); }
    QString buildDate() const { return m_buildDate; }
    QObject* historyModel() { return &m_history; }
    bool historyAvailable() const { return m_history.size() > 0; }
    bool checkOnStartup() const;
    int intervalDays() const;
    void setCheckOnStartup(bool enabled);
    void setIntervalDays(int days);
    QString status() const { return m_status; }
    bool checking() const { return m_job && m_job->operation == UpdateJob::Check; }
    bool preparing() const { return m_job && m_job->operation != UpdateJob::Check; }
    bool busy() const { return m_job != 0; }
    bool downloading() const { return m_job && m_job->operation == UpdateJob::Download; }
    bool installing() const { return m_job && m_job->operation == UpdateJob::Install; }
    bool installReady() const;
    int progress() const { return m_progress; }
    bool updateAvailable() const { return !m_release.isEmpty(); }
    QString releaseVersion() const { return m_release.value("version").toString(); }
    QString releaseDate() const { return m_release.value("date").toString(); }
    QString releaseSize() const;
    QString releaseNotes() const { return m_release.value("notes").toString(); }

    Q_INVOKABLE void checkForUpdates();
    Q_INVOKABLE void downloadUpdate();
    Q_INVOKABLE void installUpdate();
    Q_INVOKABLE void validateLocalPackage(const QString& path);

signals:
    void changed();
    void preferencesChanged();
    void progressChanged();
    void feedback(const QString& message);

private slots:
    void checkWhenDue();
    void operationFinished();
    void updateProgress(int percent);
    void downloadDialogFinished(bb::system::SystemUiResult::Type result);
    void installConfirmed(bb::system::SystemUiResult::Type result);
    void quitForInstall();
    void showFeedback(const QString& message);

private:
    void check(bool manual);
    void launch(UpdateJob* job);
    void offerInstall(bool downloaded);
    void startInstall();
    void loadHistory();
    void loadSource();
    QString upToDateMessage() const;

    bb::cascades::GroupDataModel m_history;
    bb::system::SystemToast m_toast;
    bb::system::SystemDialog m_dialog;
    bb::system::SystemProgressDialog* m_downloadDialog;
    QSettings m_settings;
    QTimer m_scheduleTimer;
    QDateTime m_lastAttempt;
    QUrl m_source;
    QString m_assetPattern;
    QString m_applicationName;
    QString m_packageName;
    QString m_version;
    QString m_buildDate;
    QString m_status;
    QString m_pendingBar;
    QString m_pendingVersion;
    QVariantMap m_release;
    UpdateJob* m_job;
    int m_progress;
    bool m_manualCheck;
    bool m_startupPending;
};

#endif
