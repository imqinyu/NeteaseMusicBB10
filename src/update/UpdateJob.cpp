#include "UpdateJob.hpp"

#include <bb/data/JsonDataAccess>
#include <QDate>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegExp>
#include <QTemporaryFile>
#include <curl/curl.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>

namespace {

const qint64 maxPackageSize = 150 * 1024 * 1024;
const int maxReleaseSize = 1024 * 1024;
const int maxInstallLogSize = 32 * 1024;
// barinstall.sh 自己的上限是 3600 秒；再多留一点，避免先于脚本放弃。
const qint64 maxInstallWaitMs = 65 * 60 * 1000;

struct Transfer
{
    Transfer(QFile* destination, qint64 limit, UpdateJob* job)
        : file(destination), maxBytes(limit), update(job), size(0), status(0), percent(-1)
    {
        SHA256_Init(&hash);
    }

    QFile* file;
    qint64 maxBytes;
    UpdateJob* update;
    qint64 size;
    long status;
    int percent;
    SHA256_CTX hash;
    QByteArray body;
    QUrl redirect;
};

CURLcode useTls12(CURL*, void* context, void*)
{
    // The SDK's curl predates the TLS 1.2 CURL_SSLVERSION option.
    SSL_CTX* ssl = static_cast<SSL_CTX*>(context);
    return SSL_CTX_set_ssl_version(ssl, TLSv1_2_client_method()) == 1
        ? CURLE_OK : CURLE_SSL_CONNECT_ERROR;
}

size_t readHeader(char* data, size_t size, size_t count, void* context)
{
    Transfer* transfer = static_cast<Transfer*>(context);
    const size_t length = size * count;
    const QByteArray line(data, int(length));
    if (line.startsWith("HTTP/"))
        transfer->status = line.split(' ').value(1).toLong();
    return length;
}

size_t readBody(char* data, size_t size, size_t count, void* context)
{
    Transfer* transfer = static_cast<Transfer*>(context);
    const size_t length = size * count;
    if (transfer->status != 200)
        return length;
    if (transfer->size + qint64(length) > transfer->maxBytes)
        return 0;
    transfer->size += length;
    if (!transfer->file) {
        transfer->body.append(data, int(length));
        return length;
    }
    if (transfer->file->write(data, length) != qint64(length))
        return 0;
    SHA256_Update(&transfer->hash, data, length);
    const int percent = int(transfer->size * 100 / transfer->maxBytes);
    if (percent != transfer->percent) {
        transfer->percent = percent;
        transfer->update->reportProgress(percent);
    }
    return length;
}

int transferProgress(void* context, double, double, double, double)
{
    return static_cast<UpdateJob*>(context)->cancelled() ? 1 : 0;
}

CURLcode get(const QUrl& url, Transfer* transfer, long timeout)
{
    CURL* curl = curl_easy_init();
    if (!curl)
        return CURLE_FAILED_INIT;

    const QByteArray encoded = url.toEncoded();
    const QByteArray ca = QDir::current().absoluteFilePath("app/native/assets/update-cacert.pem").toUtf8();
    curl_easy_setopt(curl, CURLOPT_URL, encoded.constData());
    curl_easy_setopt(curl, CURLOPT_PROXY, "");
    long protocols = CURLPROTO_HTTPS;
#ifdef UPDATE_LOCAL_TEST
    if (url.scheme() == "http")
        protocols = CURLPROTO_HTTP;
#endif
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, protocols);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "BB10-SoftwareUpdater/1.0");
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 20L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_PROGRESSFUNCTION, transferProgress);
    curl_easy_setopt(curl, CURLOPT_PROGRESSDATA, transfer->update);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_SSL_CTX_FUNCTION, useTls12);
    if (QFile::exists(QString::fromUtf8(ca)))
        curl_easy_setopt(curl, CURLOPT_CAINFO, ca.constData());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, readBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, transfer);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, readHeader);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, transfer);

    const bool releaseMetadata = transfer->file == 0;
    curl_slist* headers = 0;
    if (releaseMetadata) {
        headers = curl_slist_append(headers, "Accept: application/vnd.github+json");
        headers = curl_slist_append(headers, "X-GitHub-Api-Version: 2022-11-28");
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    }
    const CURLcode result = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &transfer->status);
    char* redirect = 0;
    if (curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &redirect) == CURLE_OK && redirect)
        transfer->redirect = url.resolved(QUrl::fromEncoded(redirect));
    else
        transfer->redirect = QUrl();
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return result;
}

QByteArray readManifest(const QString& path)
{
    // BerryBuddy's installer also reads the exact manifest member using system unzip.
    QProcess unzip;
    unzip.start("/usr/bin/unzip", QStringList() << "-p" << path << "META-INF/MANIFEST.MF");
    if (!unzip.waitForStarted(3000))
        return QByteArray();

    QByteArray manifest;
    QElapsedTimer deadline;
    deadline.start();
    while (unzip.state() != QProcess::NotRunning && deadline.elapsed() < 3000) {
        if (!unzip.waitForReadyRead(qMax(0, 3000 - int(deadline.elapsed())))
            && unzip.state() != QProcess::NotRunning)
            break;
        manifest += unzip.readAllStandardOutput();
        if (manifest.size() > 512 * 1024)
            break;
    }
    if (unzip.state() != QProcess::NotRunning) {
        unzip.kill();
        unzip.waitForFinished(1000);
        return QByteArray();
    }
    manifest += unzip.readAllStandardOutput();
    if (unzip.exitStatus() != QProcess::NormalExit || unzip.exitCode() != 0
        || manifest.size() > 512 * 1024)
        return QByteArray();
    return manifest;
}

QByteArray manifestValue(const QByteArray& manifest, const QByteArray& key)
{
    const QList<QByteArray> lines = manifest.split('\n');
    const QByteArray prefix = key + ": ";
    for (int i = 0; i < lines.size(); ++i) {
        if (lines.at(i).startsWith("Archive-Asset-Name:"))
            break;
        if (lines.at(i).startsWith(prefix))
            return lines.at(i).mid(prefix.size()).trimmed();
    }
    return QByteArray();
}

bool copyFile(const QString& source, QFile* destination, UpdateJob* job)
{
    QFile input(source);
    if (!input.open(QIODevice::ReadOnly))
        return false;
    const qint64 expectedSize = input.size();
    if (expectedSize <= 0)
        return false;

    qint64 copied = 0;
    while (!input.atEnd() && !job->cancelled()) {
        const QByteArray chunk = input.read(65536);
        if (chunk.isEmpty() || destination->write(chunk) != chunk.size())
            return false;
        copied += chunk.size();
        if (copied > expectedSize)
            return false;
    }
    return !job->cancelled() && copied == expectedSize && destination->flush();
}

// barinstall.sh 通过 PPS 安装器安装；它的输出就是这个进程唯一的结果来源。
struct InstallMonitor
{
    explicit InstallMonitor(UpdateJob* job)
        : update(job), submitted(false), percent(-1)
    {
    }

    void feed(const QByteArray& chunk)
    {
        pending += QString::fromUtf8(chunk);
        int end;
        while ((end = pending.indexOf('\n')) >= 0) {
            consume(pending.left(end));
            pending.remove(0, end + 1);
        }
    }

    void flush()
    {
        if (!pending.trimmed().isEmpty())
            consume(pending);
        pending.clear();
    }

    void consume(const QString& raw)
    {
        const QString line = raw.trimmed();
        if (line.isEmpty())
            return;
        log += line + '\n';
        if (log.size() > maxInstallLogSize)
            log = log.right(maxInstallLogSize);

        if (line.startsWith("progress::")) {
            const int value = line.mid(10).toInt();
            if (value >= 0 && value <= 100 && value != percent) {
                percent = value;
                update->reportProgress(value);
            }
        } else if (line.startsWith("result::failure")) {
            failure = line;
        } else if (line.startsWith("Install request submitted")) {
            submitted = true;
        } else if (line.startsWith("barinstall:") || line == "FAILED") {
            failure = line;
        }
    }

    UpdateJob* update;
    QString pending;
    QString log;
    QString failure;
    bool submitted;
    int percent;
};

QString lastLogLine(const QString& log)
{
    const QStringList lines = log.trimmed().split('\n');
    return lines.isEmpty() ? QString() : lines.last().trimmed();
}

// 应用自带的脚本在只读的 app/native 里；落到沙箱 data/ 下再交给 sh。
QString deployInstallScript()
{
    QFile packaged("app/native/assets/barinstall.sh");
    if (!packaged.open(QIODevice::ReadOnly))
        return QString();
    const QByteArray script = packaged.readAll();
    packaged.close();
    if (script.isEmpty() || script.size() > 256 * 1024)
        return QString();

    const QString path = QDir::current().absoluteFilePath("data/barinstall.sh");
    QFile deployed(path);
    if (!deployed.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return QString();
    const bool written = deployed.write(script) == script.size();
    deployed.close();
    if (!written)
        return QString();
    deployed.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                            | QFile::ReadGroup | QFile::ReadOther);
    return path;
}

} // namespace

UpdateJob::UpdateJob(Operation type, const QUrl& source, const QString& packageName,
                     const QString& installedVersion, const QString& assetPattern)
    : operation(type), installedSelf(false), m_source(source), m_packageName(packageName),
      m_installedVersion(installedVersion), m_assetPattern(assetPattern), m_cancelled(0)
{
}

QString UpdateJob::versionFromTag(const QString& tag)
{
    const QRegExp format("v?([0-9]{1,3}(\\.[0-9]{1,3}){0,2}(\\.[0-9]{1,5})?)", Qt::CaseInsensitive);
    QRegExp version(format);
    if (!version.exactMatch(tag))
        return QString();
    const QString value = version.cap(1);
    return value.section('.', 3, 3).toInt() <= 65535 ? value : QString();
}

int UpdateJob::compareVersions(const QString& a, const QString& b, int parts)
{
    const QStringList left = a.split('.');
    const QStringList right = b.split('.');
    for (int i = 0; i < parts; ++i) {
        const int first = left.value(i).toInt();
        const int second = right.value(i).toInt();
        if (first != second)
            return first > second ? 1 : -1;
    }
    return 0;
}

QString UpdateJob::architecture()
{
#ifdef __arm__
    return "armle-v7";
#else
    return "x86";
#endif
}

bool UpdateJob::allowedUrl(const QUrl& url) const
{
    if (!url.isValid() || !url.userInfo().isEmpty())
        return false;
#ifdef UPDATE_LOCAL_TEST
    if (m_source.scheme() == "http")
        return url.scheme() == "http" && url.host() == m_source.host()
            && url.port(80) == m_source.port(80);
#endif
    if (url.scheme() != "https" || url.port(443) != 443)
        return false;
    const QString host = url.host();
    return host == "api.github.com" || host == "github.com"
        || host == "release-assets.githubusercontent.com"
        || host == "objects.githubusercontent.com";
}

void UpdateJob::run()
{
    if (operation == Check)
        check();
    else if (operation == Install)
        install();
    else
        preparePackage();
}

void UpdateJob::check()
{
    Transfer transfer(0, maxReleaseSize, this);
    QUrl url = m_source;
    for (int redirects = 0; redirects <= 4 && allowedUrl(url); ++redirects) {
        const CURLcode result = get(url, &transfer, 25);
        if (result == CURLE_OK && transfer.status == 200)
            break;
        if (result == CURLE_OK && !transfer.redirect.isEmpty()) {
            url = transfer.redirect;
            continue;
        }
        if (result == CURLE_COULDNT_RESOLVE_HOST || result == CURLE_COULDNT_CONNECT
            || result == CURLE_OPERATION_TIMEDOUT)
            error = trUtf8("无法连接更新服务器，请检查网络后重试");
        else if (transfer.status == 403 || transfer.status == 429)
            error = trUtf8("更新源暂时限制访问，请稍后再试");
        else if (transfer.status == 404)
            error = trUtf8("更新源没有公开的正式版本");
        else if (transfer.status > 0 && transfer.status != 200)
            error = trUtf8("检查更新失败（HTTP %1）").arg(transfer.status);
        else
            error = trUtf8("检查更新失败：%1").arg(QString::fromLatin1(curl_easy_strerror(result)));
        return;
    }

    bb::data::JsonDataAccess json;
    const QVariantMap data = json.loadFromBuffer(transfer.body).toMap();
    const QString tag = data.value("tag_name").toString();
    const QString version = versionFromTag(tag);
    const QString date = data.value("published_at").toString().left(10);
    if (json.hasError() || version.isEmpty() || !QDate::fromString(date, Qt::ISODate).isValid()
        || data.value("draft").toBool() || data.value("prerelease").toBool()) {
        error = trUtf8("无法识别发布信息");
        return;
    }
    if (compareVersions(version, m_installedVersion, version.count('.') == 3 ? 4 : 3) <= 0)
        return;

    QString pattern = m_assetPattern;
    pattern.replace("{tag}", tag).replace("{version}", version);
    const bool simulator = architecture() == "x86";
    const QRegExp simName("(^|[-_.])(simulator|sim|x86)([-_.]|$)", Qt::CaseInsensitive);
    const QVariantList assets = data.value("assets").toList();
    QVariantMap selected;
    foreach (const QVariant& item, assets) {
        const QVariantMap asset = item.toMap();
        const QString name = asset.value("name").toString();
        if (!name.endsWith(".bar", Qt::CaseInsensitive))
            continue;
        if (pattern.isEmpty() ? (name.contains(simName) != simulator) : (name != pattern))
            continue;
        if (!selected.isEmpty()) {
            error = trUtf8("此版本有多个可选 BAR，请在更新源配置中指定附件名");
            return;
        }
        selected = asset;
    }
    if (selected.isEmpty()) {
        error = trUtf8("此版本没有适用于当前设备的 BAR 安装包");
        return;
    }

    const QUrl download(selected.value("browser_download_url").toString());
    const qint64 size = selected.value("size").toLongLong();
    const QString digest = selected.value("digest").toString().toLower();
    if (!allowedUrl(download) || size <= 0 || size > maxPackageSize
        || (!digest.isEmpty() && !QRegExp("sha256:[0-9a-f]{64}").exactMatch(digest))) {
        error = trUtf8("BAR 下载信息无效");
        return;
    }
    release["version"] = version;
    release["date"] = date;
    release["url"] = download.toString();
    release["size"] = size;
    release["sha256"] = digest.mid(7);
    QString notes = data.value("body").toString();
    const QString title = data.value("name").toString().trimmed();
    if (!title.isEmpty())
        notes = notes.isEmpty() ? title : title + "\n\n" + notes;
    release["notes"] = notes.left(24000);
}

void UpdateJob::preparePackage()
{
    if (m_packageName.isEmpty()) {
        error = trUtf8("无法读取当前应用的包名");
        return;
    }
    if (operation == LocalPackage) {
        validatePackage(localPath);
        return;
    }

    const QDir folder(QDir::current().absoluteFilePath("data/update"));
    QDir().mkpath(folder.absolutePath());
    QTemporaryFile staged(folder.filePath("update-XXXXXX.bar"));
    if (!staged.open()) {
        error = trUtf8("无法保存更新包");
        return;
    }

    const qint64 expectedSize = release.value("size").toLongLong();
    if (expectedSize <= 0 || expectedSize > maxPackageSize) {
        error = trUtf8("BAR 大小无效");
        return;
    }
    Transfer transfer(&staged, expectedSize, this);
    QUrl url(release.value("url").toString());
    bool downloaded = false;
    for (int redirects = 0; redirects <= 4 && allowedUrl(url); ++redirects) {
        const CURLcode result = get(url, &transfer, 240);
        if (result == CURLE_OK && !transfer.redirect.isEmpty()) {
            url = transfer.redirect;
            continue;
        }
        downloaded = result == CURLE_OK && transfer.status == 200;
        break;
    }
    if (!downloaded) {
        error = transfer.status >= 400 ? trUtf8("下载更新失败（HTTP %1）").arg(transfer.status)
                                       : trUtf8("下载更新失败，请重试");
        return;
    }
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256_Final(hash, &transfer.hash);
    const QByteArray actual = QByteArray(reinterpret_cast<const char*>(hash), sizeof(hash)).toHex();
    const QByteArray expected = release.value("sha256").toByteArray();
    if (transfer.size != expectedSize || (!expected.isEmpty() && expected != actual) || !staged.flush()) {
        error = trUtf8("更新包校验失败");
        return;
    }

    staged.close();
    if (!validatePackage(staged.fileName()))
        return;

    const QDir downloads(QDir::current().absoluteFilePath("shared/downloads"));
    QTemporaryFile exported(downloads.filePath(m_packageName + "-" +
                            release.value("version").toString() + "-XXXXXX.bar"));
    if (!exported.open() || !copyFile(staged.fileName(), &exported, this)) {
        error = trUtf8("无法将已校验的 BAR 保存到下载目录");
        return;
    }
    if (cancelled())
        return;
    savedPath = exported.fileName();
    exported.setAutoRemove(false);
}

bool UpdateJob::validatePackage(const QString& path)
{
    const QByteArray manifest = readManifest(path);
    const QByteArray package = manifestValue(manifest, "Package-Name");
    if (package.isEmpty()) {
        error = trUtf8("无法读取 BAR 包清单");
        return false;
    }
    if (package != m_packageName.toUtf8()) {
        error = trUtf8("包名不匹配");
        return false;
    }
    if (operation == LocalPackage)
        return true;

    const QString tagVersion = release.value("version").toString();
    const QString packageVersion = versionFromTag(QString::fromLatin1(manifestValue(manifest, "Package-Version")));
    if (manifestValue(manifest, "Package-Architecture") != architecture().toLatin1()
        || packageVersion.isEmpty() || compareVersions(packageVersion, m_installedVersion) <= 0
        || compareVersions(packageVersion, tagVersion, tagVersion.count('.') == 3 ? 4 : 3) != 0) {
        error = trUtf8("更新包版本或架构不匹配");
        return false;
    }
    return true;
}

void UpdateJob::install()
{
    if (architecture() == "x86") {
        error = trUtf8("模拟器不支持安装 BAR，请在设备上使用");
        return;
    }

    const QString bar = QFileInfo(installPath).absoluteFilePath();
    if (installPath.isEmpty() || !QFile::exists(bar)) {
        error = trUtf8("找不到要安装的 BAR 文件");
        return;
    }

    // 包名相同就是给自己装更新：安装器会结束调用它的进程，所以只能提交请求后放手。
    const QString package = QString::fromLatin1(manifestValue(readManifest(bar), "Package-Name"));
    if (package.isEmpty() || m_packageName.isEmpty()) {
        error = trUtf8("无法读取 BAR 包清单");
        return;
    }
    const bool self = package == m_packageName;

    const QString script = deployInstallScript();
    if (script.isEmpty()) {
        error = trUtf8("无法部署安装脚本");
        return;
    }

    QStringList arguments;
    arguments << script;
    // 脚本只认第一个参数上的 --no-wait；写在 BAR 路径后面会被忽略，
    // 然后脚本等结果、安装器等应用退出，二者互相卡住。
    if (self)
        arguments << "--no-wait";
    arguments << bar;

    QProcess process;
    process.setProcessChannelMode(QProcess::MergedChannels);
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    // 脚本要用 sed 和 unzip；应用启动时的 PATH 不保证包含它们。
    environment.insert("PATH", "/base/bin:/base/usr/bin:/usr/bin:/bin:/base/sbin:/usr/sbin:/sbin");
    process.setProcessEnvironment(environment);
    process.start("/bin/sh", arguments);
    if (!process.waitForStarted(5000)) {
        error = trUtf8("无法启动安装脚本");
        return;
    }

    InstallMonitor monitor(this);
    QElapsedTimer timer;
    timer.start();
    while (process.state() != QProcess::NotRunning) {
        if (cancelled()) {
            process.kill();
            process.waitForFinished(1000);
            error = trUtf8("已取消安装");
            return;
        }
        if (timer.elapsed() > maxInstallWaitMs) {
            process.kill();
            process.waitForFinished(1000);
            error = trUtf8("等待安装结果超时");
            return;
        }
        if (process.waitForReadyRead(500))
            monitor.feed(process.readAllStandardOutput());
    }
    monitor.feed(process.readAllStandardOutput());
    monitor.flush();
    installLog = monitor.log;

    if (!monitor.failure.isEmpty()) {
        error = trUtf8("安装失败：%1").arg(monitor.failure);
        return;
    }
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        const QString detail = lastLogLine(installLog);
        error = detail.isEmpty() ? trUtf8("安装脚本异常退出")
                                 : trUtf8("安装失败：%1").arg(detail);
        return;
    }
    if (self && !monitor.submitted) {
        error = trUtf8("安装器没有接受安装请求");
        return;
    }
    installedSelf = self;
    reportProgress(100);
}
