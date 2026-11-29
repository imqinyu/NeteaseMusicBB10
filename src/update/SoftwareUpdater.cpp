#include "SoftwareUpdater.hpp"

#include <bb/ApplicationInfo>
#include <bb/PackageInfo>
#include <bb/cascades/Application>
#include <bb/cascades/ItemGrouping>
#include <bb/system/SystemUiButton>
#include <bb/system/SystemUiPosition>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QtGui/QImageReader>
#include <QLocale>
#include <QRegExp>
#include <QSet>
#include <QTextCodec>
#include <curl/curl.h>

namespace {

const int maxHistorySize = 128 * 1024;
const int maxHistoryImageSize = 10 * 1024 * 1024;

void appendHistoryText(QVariantList& blocks, QStringList& lines, const QString& kind)
{
    const QString text = lines.join("\n").trimmed();
    lines.clear();
    if (text.isEmpty())
        return;
    QVariantMap block;
    block["kind"] = kind;
    block["text"] = text;
    blocks << block;
}

QVariantList parseHistory(const QByteArray& bytes, const QDir& assets)
{
    QTextCodec::ConverterState decoder;
    const QString document = QTextCodec::codecForName("UTF-8")->toUnicode(bytes.constData(), bytes.size(), &decoder);
    if (decoder.invalidChars || decoder.remainingChars || document.contains(QChar(0)))
        return QVariantList();

    const QStringList lines = document.split('\n');
    const QRegExp unsupported("(^([#>]|[|]|([-*_] *){3,}$))|[<>|]|(!?\\[[^\\]]*\\][(:\\[])|(\\x0060{3}|~~~)");
    QRegExp historyHeading("### ([^\\s]+)(?: \\(([0-9]{4}-[0-9]{2}-[0-9]{2})\\))?");
    QRegExp image("!\\[([^\\[\\]]*)\\]\\((update-images/(?:[A-Za-z0-9_-]+/)*[A-Za-z0-9_.-]+\\.(?:png|jpe?g))\\)",
                  Qt::CaseInsensitive);
    QString month;
    QVariantList entries;
    QSet<QString> versions;
    int versionCount = 0;
    for (int i = 0; i < lines.size();) {
        const QString line = lines.at(i++).trimmed();
        if (line.isEmpty() || line == QString(QChar(0xFEFF)))
            continue;
        if (line.startsWith("## ")) {
            if (!month.isEmpty() && versionCount == 0)
                return QVariantList();
            const QString nextMonth = line.mid(3);
            if (!QRegExp("[0-9]{4}-[0-9]{2}").exactMatch(nextMonth)
                || !QDate::fromString(nextMonth + "-01", Qt::ISODate).isValid()
                || (!month.isEmpty() && month <= nextMonth))
                return QVariantList();
            month = nextMonth;
            versionCount = 0;
            continue;
        }
        if (month.isEmpty() || !historyHeading.exactMatch(line))
            return QVariantList();
        const QString version = historyHeading.cap(1);
        const QString date = historyHeading.cap(2);
        if (UpdateJob::versionFromTag(version).isEmpty() || versions.contains(version))
            return QVariantList();
        if (!date.isEmpty() && (!QDate::fromString(date, Qt::ISODate).isValid() || date.left(7) != month))
            return QVariantList();
        versions.insert(version);
        ++versionCount;

        QStringList body;
        while (i < lines.size() && !lines.at(i).trimmed().startsWith('#')) {
            const QString rawLine = lines.at(i++);
            const QString text = rawLine.trimmed();
            if (rawLine.startsWith('\t') || rawLine.startsWith("    "))
                return QVariantList();
            body << text;
        }
        while (!body.isEmpty() && body.first().isEmpty())
            body.removeFirst();
        while (!body.isEmpty() && body.last().isEmpty())
            body.removeLast();
        if (body.isEmpty())
            return QVariantList();
        const QString summary = body.takeFirst();
        if (summary.contains(unsupported))
            return QVariantList();

        QVariantList blocks;
        QStringList text = QStringList() << summary;
        appendHistoryText(blocks, text, "summary");
        foreach (const QString& line, body) {
            if (image.exactMatch(line)) {
                const QString path = image.cap(2);
                const QFileInfo file(assets.filePath(path));
                if (!file.isFile() || file.size() > maxHistoryImageSize)
                    return QVariantList();
                QImageReader reader(file.filePath());
                const QSize size = reader.size();
                if (size.width() < 1 || size.height() < 1 || size.width() > 4096 || size.height() > 4096)
                    return QVariantList();
                appendHistoryText(blocks, text, "text");
                QVariantMap block;
                block["kind"] = "image";
                block["source"] = "asset:///" + path;
                block["alt"] = image.cap(1);
                block["width"] = size.width();
                block["height"] = size.height();
                blocks << block;
            } else if (line.contains(unsupported)) {
                return QVariantList();
            } else {
                text << line;
            }
        }
        appendHistoryText(blocks, text, "text");

        QVariantMap entry;
        entry["month"] = month;
        entry["order"] = -entries.size();
        entry["version"] = version;
        entry["date"] = date;
        entry["summary"] = summary;
        entry["blocks"] = blocks;
        entries << entry;
    }
    return versionCount ? entries : QVariantList();
}

} // namespace

SoftwareUpdater::SoftwareUpdater(QObject* parent)
    : QObject(parent), m_history(QStringList() << "month" << "order"),
      m_dialog(trUtf8("确定")), m_downloadDialog(0),
      m_settings("SoftwareUpdater", "Preferences"), m_job(0),
      m_progress(0), m_manualCheck(false), m_startupPending(false)
{
    curl_global_init(CURL_GLOBAL_DEFAULT);
    const bb::PackageInfo package;
    m_packageName = package.name();
    m_version = package.version();
    m_applicationName = bb::ApplicationInfo().title();
    m_buildDate = QLocale::c().toDate(QString::fromLatin1(__DATE__).simplified(), "MMM d yyyy").toString(Qt::ISODate);

    loadHistory();
    loadSource();
    m_status = m_source.isEmpty() ? trUtf8("尚未配置更新源") : trUtf8("尚未检查更新");
    const QVariantMap cache = m_settings.value("releaseCache").toMap();
    if (!m_source.isEmpty() && cache.value("source").toUrl() == m_source
        && cache.value("installed").toString() == m_version
        && cache.value("pattern").toString() == m_assetPattern)
        m_release = cache.value("release").toMap();
    if (updateAvailable())
        m_status = trUtf8("更新可用");

    m_toast.setPosition(bb::system::SystemUiPosition::BottomCenter);
    m_dialog.setTitle(trUtf8("安装更新"));
    connect(this, SIGNAL(feedback(QString)), this, SLOT(showFeedback(QString)));
    connect(&m_dialog, SIGNAL(finished(bb::system::SystemUiResult::Type)),
            this, SLOT(installConfirmed(bb::system::SystemUiResult::Type)));
    m_scheduleTimer.setInterval(60000);
    connect(&m_scheduleTimer, SIGNAL(timeout()), this, SLOT(checkWhenDue()));
    connect(bb::cascades::Application::instance(), SIGNAL(fullscreen()), this, SLOT(checkWhenDue()));
}

void SoftwareUpdater::showFeedback(const QString& message)
{
    m_toast.setBody(message);
    m_toast.show();
}

SoftwareUpdater::~SoftwareUpdater()
{
    if (m_job) {
        m_job->cancel();
        m_job->wait();
        delete m_job;
    }
}

void SoftwareUpdater::start()
{
    m_startupPending = checkOnStartup();
    m_scheduleTimer.start();
    QTimer::singleShot(0, this, SLOT(checkWhenDue()));
}

void SoftwareUpdater::loadHistory()
{
    m_history.setGrouping(bb::cascades::ItemGrouping::ByFullValue);
    m_history.setSortedAscending(false);
    const QDir assets("app/native/assets");
    QFile history(assets.filePath("updatehis.md"));
    if (history.open(QIODevice::ReadOnly) && history.size() <= maxHistorySize)
        m_history.insertList(parseHistory(history.readAll(), assets));
}

void SoftwareUpdater::loadSource()
{
    QSettings source("app/native/assets/update-source.ini", QSettings::IniFormat);
    const QString repository = source.value("GitHub/Repository").toString().trimmed();
    if (QRegExp("[A-Za-z0-9-]+/[A-Za-z0-9_.-]+").exactMatch(repository))
        m_source = QUrl("https://api.github.com/repos/" + repository + "/releases/latest");
    const char* key = UpdateJob::architecture() == "x86" ? "GitHub/SimulatorAsset" : "GitHub/DeviceAsset";
    m_assetPattern = source.value(key).toString().trimmed();
#ifdef UPDATE_LOCAL_TEST
    const QUrl testUrl(source.value("Test/ReleaseUrl").toString());
    if (testUrl.isValid() && testUrl.scheme() == "http" && !testUrl.host().isEmpty())
        m_source = testUrl;
#endif
}

bool SoftwareUpdater::checkOnStartup() const
{
    return m_settings.value("checkOnStartup", false).toBool();
}

int SoftwareUpdater::intervalDays() const
{
    const int days = m_settings.value("intervalDays", 0).toInt();
    return days == 1 || days == 3 || days == 7 ? days : 0;
}

void SoftwareUpdater::setCheckOnStartup(bool enabled)
{
    if (enabled == checkOnStartup())
        return;
    m_settings.setValue("checkOnStartup", enabled);
    if (!enabled)
        m_startupPending = false;
    emit preferencesChanged();
}

void SoftwareUpdater::setIntervalDays(int days)
{
    if ((days != 0 && days != 1 && days != 3 && days != 7) || days == intervalDays())
        return;
    m_settings.setValue("intervalDays", days);
    emit preferencesChanged();
    QTimer::singleShot(0, this, SLOT(checkWhenDue()));
}

void SoftwareUpdater::checkWhenDue()
{
    if (busy() || m_source.isEmpty() || !bb::cascades::Application::instance()->isFullscreen())
        return;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const int days = intervalDays();
    const QDateTime last = m_settings.value("checked/" + m_source.toString()).toDateTime();
    const bool due = days > 0 && (!last.isValid() || last > now || last.addDays(days) <= now);
    const bool retryAllowed = !m_lastAttempt.isValid() || m_lastAttempt > now || m_lastAttempt.secsTo(now) >= 900;
    if (m_startupPending || (due && retryAllowed))
        check(false);
}

void SoftwareUpdater::checkForUpdates()
{
    check(true);
}

void SoftwareUpdater::check(bool manual)
{
    if (busy())
        return;
    if (m_source.isEmpty() || UpdateJob::versionFromTag(m_version).isEmpty()) {
        m_status = m_source.isEmpty() ? trUtf8("尚未配置更新源") : trUtf8("无法读取当前应用的版本");
        emit changed();
        if (manual)
            emit feedback(m_status);
        return;
    }

    m_startupPending = false;
    m_manualCheck = manual;
    m_lastAttempt = QDateTime::currentDateTimeUtc();
    m_status = trUtf8("正在检查更新…");
    if (manual)
        emit feedback(m_status);
    launch(new UpdateJob(UpdateJob::Check, m_source, m_packageName, m_version, m_assetPattern));
}

void SoftwareUpdater::downloadUpdate()
{
    if (busy() || !updateAvailable())
        return;
    m_pendingBar.clear();
    UpdateJob* job = new UpdateJob(UpdateJob::Download, m_source, m_packageName, m_version, m_assetPattern);
    job->release = m_release;
    launch(job);

    m_downloadDialog = new bb::system::SystemProgressDialog(trUtf8("后台继续"), this);
    m_downloadDialog->cancelButton()->setLabel(trUtf8("取消"));
    m_downloadDialog->setTitle(trUtf8("正在下载软件更新"));
    m_downloadDialog->setActivityIndicatorVisible(true);
    connect(m_downloadDialog, SIGNAL(finished(bb::system::SystemUiResult::Type)),
            this, SLOT(downloadDialogFinished(bb::system::SystemUiResult::Type)));
    m_downloadDialog->show();
}

void SoftwareUpdater::downloadDialogFinished(bb::system::SystemUiResult::Type result)
{
    bb::system::SystemProgressDialog* dialog = qobject_cast<bb::system::SystemProgressDialog*>(sender());
    if (!dialog || dialog != m_downloadDialog)
        return;
    m_downloadDialog = 0;
    dialog->deleteLater();
    if (downloading() && result == bb::system::SystemUiResult::CancelButtonSelection)
        m_job->cancel();
}

void SoftwareUpdater::validateLocalPackage(const QString& path)
{
    if (busy() || path.isEmpty())
        return;
    UpdateJob* job = new UpdateJob(UpdateJob::LocalPackage, m_source, m_packageName, m_version, QString());
    job->localPath = path;
    launch(job);
}

bool SoftwareUpdater::installReady() const
{
    return !m_pendingBar.isEmpty() && QFile::exists(m_pendingBar);
}

void SoftwareUpdater::installUpdate()
{
    if (busy())
        return;
    if (!installReady()) {
        emit feedback(trUtf8("没有可安装的 BAR"));
        return;
    }
    startInstall();
}

void SoftwareUpdater::startInstall()
{
    if (busy() || m_pendingBar.isEmpty())
        return;
    m_status = trUtf8("正在安装更新…");
    UpdateJob* job = new UpdateJob(UpdateJob::Install, m_source, m_packageName, m_version, QString());
    job->installPath = m_pendingBar;
    launch(job);
}

void SoftwareUpdater::offerInstall(bool downloaded)
{
    m_dialog.setBody(downloaded
        ? trUtf8("BAR 已校验并保存到下载目录。\n\n%1\n\n立即安装？安装时应用会关闭。")
              .arg(QFileInfo(m_pendingBar).fileName())
        : trUtf8("BAR 校验通过（包名匹配）。\n\n%1\n\n立即安装？安装时应用会关闭。")
              .arg(QFileInfo(m_pendingBar).fileName()));
    m_dialog.confirmButton()->setLabel(trUtf8("安装"));
    m_dialog.cancelButton()->setLabel(trUtf8("稍后"));
    m_dialog.show();
}

void SoftwareUpdater::installConfirmed(bb::system::SystemUiResult::Type result)
{
    if (result != bb::system::SystemUiResult::ConfirmButtonSelection || busy())
        return;
    startInstall();
}

void SoftwareUpdater::quitForInstall()
{
    bb::cascades::Application::instance()->quit();
}

void SoftwareUpdater::launch(UpdateJob* job)
{
    m_job = job;
    updateProgress(0);
    connect(job, SIGNAL(finished()), this, SLOT(operationFinished()), Qt::QueuedConnection);
    connect(job, SIGNAL(progressChanged(int)), this, SLOT(updateProgress(int)), Qt::QueuedConnection);
    emit changed();
    job->start();
}

QString SoftwareUpdater::upToDateMessage() const
{
    return m_applicationName.isEmpty() ? trUtf8("您已安装最新版本")
                                      : trUtf8("您已安装最新版本的 %1").arg(m_applicationName);
}

void SoftwareUpdater::operationFinished()
{
    UpdateJob* job = m_job;
    m_job = 0;
    const bool backgroundDownload = m_downloadDialog == 0;
    if (m_downloadDialog) {
        bb::system::SystemProgressDialog* dialog = m_downloadDialog;
        m_downloadDialog = 0;
        dialog->cancel();
        dialog->deleteLater();
    }
    const QString error = job->error;
    if (job->operation == UpdateJob::Check) {
        if (error.isEmpty()) {
            m_release = job->release;
            if (m_pendingVersion != m_release.value("version").toString()) {
                m_pendingBar.clear();
                m_pendingVersion.clear();
            }
            m_status = updateAvailable() ? trUtf8("更新可用") : upToDateMessage();
            m_settings.setValue("checked/" + m_source.toString(), QDateTime::currentDateTimeUtc());
            QVariantMap cache;
            cache["source"] = m_source;
            cache["installed"] = m_version;
            cache["pattern"] = m_assetPattern;
            cache["release"] = m_release;
            m_settings.setValue("releaseCache", cache);
        } else {
            m_status = error;
        }
        if (m_manualCheck)
            emit feedback(m_status);
        else if (error.isEmpty() && updateAvailable())
            emit feedback(trUtf8("软件更新可用 转到“关于>检查更新”来查看"));
    } else if (job->operation == UpdateJob::Download && job->savedPath.isEmpty() && job->cancelled()) {
        emit feedback(trUtf8("下载已取消"));
    } else if (job->operation == UpdateJob::Install) {
        if (!error.isEmpty()) {
            m_status = error;
            emit feedback(error);
        } else if (job->installedSelf) {
            m_status = trUtf8("安装请求已提交，应用即将关闭");
            emit feedback(m_status);
            // 安装器要等本进程退出才会开始覆盖，尽早放手。
            QTimer::singleShot(500, this, SLOT(quitForInstall()));
        } else {
            m_status = trUtf8("安装完成");
            emit feedback(m_status);
        }
    } else if (!error.isEmpty()) {
        emit feedback(error);
    } else {
        const bool downloaded = job->operation == UpdateJob::Download;
        m_pendingBar = downloaded ? job->savedPath : job->localPath;
        m_pendingVersion = downloaded ? job->release.value("version").toString() : QString();
        m_status = downloaded ? trUtf8("更新已下载并校验") : trUtf8("本地 BAR 校验通过");
        if (downloaded && backgroundDownload)
            emit feedback(trUtf8("更新包已保存到下载目录，可随时安装"));
        else
            offerInstall(downloaded);
    }
    job->deleteLater();
    emit changed();
}

QString SoftwareUpdater::releaseSize() const
{
    const qint64 bytes = m_release.value("size").toLongLong();
    const QLocale locale;
    if (bytes >= 1024 * 1024)
        return trUtf8("%1 MB").arg(locale.toString(bytes / double(1024 * 1024), 'f', 1));
    return bytes ? trUtf8("%1 KB").arg(locale.toString(bytes / 1024.0, 'f', 1)) : QString();
}

void SoftwareUpdater::updateProgress(int percent)
{
    if (percent != m_progress) {
        m_progress = percent;
        if (m_downloadDialog) {
            m_downloadDialog->setProgress(percent);
            m_downloadDialog->setStatusDetails(QLocale().toString(percent) + "%");
            m_downloadDialog->update();
        }
        emit progressChanged();
    }
}
