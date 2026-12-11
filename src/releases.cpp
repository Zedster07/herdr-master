#include "releases.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <memory>
#include <utility>

namespace {

const qint64 kMaxAsset = 300LL << 20;  // no package is anywhere near this

QStringList versionParts(QString v, bool *ok) {
    if (v.startsWith('v'))
        v.remove(0, 1);
    static const QRegularExpression form(R"(^\d+\.\d+\.\d+$)");
    *ok = form.match(v).hasMatch();
    return v.split('.');
}

QString shellQuote(const QString &s) {
    QString quoted = s;
    quoted.replace('\'', "'\\''");
    return "'" + quoted + "'";
}

}  // namespace

int Releases::compareVersions(const QString &a, const QString &b, bool *ok) {
    bool okA = false, okB = false;
    const QStringList pa = versionParts(a, &okA), pb = versionParts(b, &okB);
    if (ok)
        *ok = okA && okB;
    if (!okA || !okB)
        return 0;
    for (int k = 0; k < 3; ++k) {
        const qlonglong x = pa.at(k).toLongLong(), y = pb.at(k).toLongLong();
        if (x != y)
            return x < y ? -1 : 1;
    }
    return 0;
}

Releases::Releases(const Config &config, QObject *parent) : QObject(parent), m_config(config) {
    // Every redirect is looked at (downloads may only go on to GitHub's hosts).
    m_net.setRedirectPolicy(QNetworkRequest::UserVerifiedRedirectPolicy);
    load();
    // The quiet daily check: looked at every hour, asks when the last
    // answer is a day old.
    m_daily.setInterval(3600 * 1000);
    connect(&m_daily, &QTimer::timeout, this, &Releases::quietCheck);
    if (enabled()) {
        m_daily.start();
        QTimer::singleShot(m_config.firstCheckDelayMs, this, &Releases::quietCheck);
    }
    m_installerPoll.setInterval(2000);
    connect(&m_installerPoll, &QTimer::timeout, this, &Releases::watchInstaller);
}

QString Releases::elsewhere() const {
    if (m_config.running.isEmpty() || QFileInfo(m_config.running).canonicalFilePath() == QFileInfo(m_config.installed).canonicalFilePath())
        return {};
    return tr("This copy runs from %1, but the installer updates the package in %2. Restart opens %2; "
              "the launcher may still open %1 until you remove that build (bin/install-user --uninstall).")
        .arg(m_config.running, m_config.installed);
}

void Releases::quietCheck() {
    if (QDateTime::currentMSecsSinceEpoch() - m_checkedAt < m_config.dailyMs || m_checking)
        return;
    startCheck(true);
}

void Releases::check() {
    startCheck(false);
}

void Releases::startCheck(bool quiet) {
    if (!enabled()) {
        m_state = "error";
        m_message = tr("Looking for updates is off in this copy of the app.");
        emit changed();
        return;
    }
    // Asked by the user: shown at once, and answered as asked even when a
    // quiet check is already on its way.
    if (!quiet) {
        m_quiet = false;
        m_state = "checking";
        m_message = tr("Looking for updates…");
        emit changed();
    }
    if (m_checking)
        return;
    m_quiet = quiet;
    QNetworkRequest request{QUrl(m_config.apiUrl)};
    // GitHub wants a User-Agent: the app's name and version, nothing else.
    request.setHeader(QNetworkRequest::UserAgentHeader, "herdr-master/" + m_config.current);
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setTransferTimeout(15000);
    m_checking = m_net.get(request);
    // A renamed repo answers with a redirect: followed on the same host only.
    connect(m_checking, &QNetworkReply::redirected, m_checking, [this, reply = m_checking](const QUrl &to) {
        if (to.host() == QUrl(m_config.apiUrl).host())
            emit reply->redirectAllowed();
        else
            reply->abort();
    });
    connect(m_checking, &QNetworkReply::finished, this, [this, reply = m_checking] { finishCheck(reply); });
}

void Releases::finishCheck(QNetworkReply *reply) {
    reply->deleteLater();
    m_checking = nullptr;
    const bool quiet = std::exchange(m_quiet, false);
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    auto fail = [this, quiet](const QString &why) {
        // Nobody asked: what the last good check found stays, with why
        // this one failed.
        if (quiet && !m_goodMessage.isEmpty() && (m_state == "available" || m_state == "current" || m_state == "ahead")) {
            m_message = m_goodMessage + " " + tr("The last daily check failed: %1").arg(why);
        } else {
            m_state = "error";
            m_message = why;
        }
        emit changed();
    };
    if (status == 0)  // no HTTP answer at all
        return fail(tr("Couldn't reach GitHub (%1). Are you offline?").arg(reply->errorString()));
    if ((status == 403 || status == 429) && reply->rawHeader("x-ratelimit-remaining") == "0") {
        const qint64 reset = reply->rawHeader("x-ratelimit-reset").toLongLong();
        return fail(reset > 0 ? tr("GitHub's limit for checks without an account was reached. Try again after %1.")
                                    .arg(QLocale().toString(QDateTime::fromSecsSinceEpoch(reset).time(), QLocale::ShortFormat))
                              : tr("GitHub's limit for checks without an account was reached. Try again in an hour."));
    }
    if (status == 404)
        return fail(tr("No release of Herdr Master has been published yet."));
    if (status != 200)
        return fail(tr("GitHub answered %1 %2.").arg(status).arg(reply->attribute(QNetworkRequest::HttpReasonPhraseAttribute).toString()));
    QJsonParseError parseError;
    const QJsonObject o = QJsonDocument::fromJson(body, &parseError).object();
    const QString tag = o["tag_name"].toString();
    bool ok = false;
    const int cmp = compareVersions(m_config.current, tag, &ok);
    if (parseError.error != QJsonParseError::NoError || !ok)
        return fail(tr("GitHub's answer didn't name a version Herdr Master understands (%1).")
                        .arg(parseError.error != QJsonParseError::NoError ? parseError.errorString() : tag.left(40)));
    m_latest = tag.startsWith('v') ? tag.mid(1) : tag;
    m_notes = o["body"].toString().trimmed();
    m_assets.clear();
    for (const QJsonValue &a : o["assets"].toArray()) {
        const QJsonObject asset = a.toObject();
        m_assets << QVariantMap{{"name", asset["name"].toString()},
                                {"url", asset["browser_download_url"].toString()},
                                {"size", asset["size"].toInteger()}};
    }
    m_checkedAt = QDateTime::currentMSecsSinceEpoch();
    if (cmp < 0) {
        m_state = "available";
        m_message = tr("Update available: %1 (this is %2).").arg(m_latest, m_config.current);
    } else if (cmp == 0) {
        m_state = "current";
        m_message = tr("Up to date (%1).").arg(m_config.current);
    } else {
        m_state = "ahead";
        m_message = tr("Up to date (this build, %1, is newer than the release, %2).").arg(m_config.current, m_latest);
    }
    m_goodMessage = m_message;
    save();
    emit changed();
}

void Releases::save() {
    if (m_config.stateDir.isEmpty())
        return;
    QSaveFile f(m_config.stateDir + "/update-check.json");
    const QByteArray data = QJsonDocument(QJsonObject{{"v", 1},
                                                      {"checkedAt", m_checkedAt},
                                                      {"latest", m_latest},
                                                      {"notes", m_notes},
                                                      {"assets", QJsonArray::fromVariantList(m_assets)}})
                                .toJson();
    if (!QDir().mkpath(m_config.stateDir) || !f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit())
        emit notice(tr("Couldn't save the update check in %1: %2").arg(f.fileName(), f.errorString()));
}

void Releases::load() {
    if (m_config.stateDir.isEmpty())
        return;
    QFile f(m_config.stateDir + "/update-check.json");
    if (!f.open(QIODevice::ReadOnly))
        return;
    QJsonParseError parseError;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll(), &parseError).object();
    bool ok = false;
    // Compared again with this build: an update installed since is no
    // longer "available".
    const int cmp = compareVersions(m_config.current, o["latest"].toString(), &ok);
    if (parseError.error != QJsonParseError::NoError || !ok) {
        // Looked at again by the next check, which rewrites it.
        m_message = tr("The last update check (%1) couldn't be read; the next check replaces it.").arg(f.fileName());
        qWarning("%s", qPrintable(m_message));
        return;
    }
    // A time in the future (a clock that was wrong) would stop the daily check.
    m_checkedAt = std::min(o["checkedAt"].toInteger(), QDateTime::currentMSecsSinceEpoch());
    m_latest = o["latest"].toString();
    m_notes = o["notes"].toString();
    m_assets = o["assets"].toArray().toVariantList();
    const QString when = QLocale().toString(QDateTime::fromMSecsSinceEpoch(m_checkedAt), QLocale::ShortFormat);
    if (cmp < 0) {
        m_state = "available";
        m_message = tr("Update available: %1 (this is %2). Checked %3.").arg(m_latest, m_config.current, when);
    } else {
        m_state = cmp == 0 ? "current" : "ahead";
        m_message = cmp == 0 ? tr("Up to date (%1). Checked %2.").arg(m_config.current, when)
                             : tr("Up to date (this build, %1, is newer than the release, %2). Checked %3.").arg(m_config.current, m_latest, when);
    }
    m_goodMessage = m_message;
}

void Releases::setUpdate(const QString &state, const QString &message) {
    m_updateState = state;
    m_updateMessage = message;
    emit changed();
}

QString Releases::update() {
    if (m_updateState == "downloading" || m_updateState == "installing")
        return tr("An update is already running.");
    if (!available())
        return tr("There's no update to install: look for updates first.");
    // The release's own files, and only from the repo's release downloads.
    QVariantMap installer, package, checksum;
    for (const QVariant &v : std::as_const(m_assets)) {
        const QVariantMap a = v.toMap();
        const QString name = a["name"].toString();
        if (name == "install.sh")
            installer = a;
        else if (name.startsWith("herdr-master-") && name.endsWith(".pkg.tar.zst"))
            package = a;
    }
    if (!package.isEmpty())
        for (const QVariant &v : std::as_const(m_assets))
            if (v.toMap()["name"].toString() == package["name"].toString() + ".sha256")
                checksum = v.toMap();
    if (installer.isEmpty() || package.isEmpty() || checksum.isEmpty()) {
        setUpdate("failed", tr("Release %1 doesn't have the installer, the package and its checksum, so it can't be installed from here.").arg(m_latest));
        return m_updateMessage;
    }
    static const QRegularExpression safeName(R"(^[A-Za-z0-9._+-]+$)");
    for (const QVariantMap &a : {installer, package, checksum}) {
        if (!a["url"].toString().startsWith(m_config.downloadPrefix) || !safeName.match(a["name"].toString()).hasMatch()) {
            setUpdate("failed", tr("Release %1 points to a file outside the project's releases (%2); nothing was downloaded.")
                                    .arg(m_latest, a["url"].toString().left(120)));
            return m_updateMessage;
        }
        if (a["size"].toLongLong() > kMaxAsset) {
            setUpdate("failed", tr("%1 in release %2 is far bigger than expected; nothing was downloaded.").arg(a["name"].toString(), m_latest));
            return m_updateMessage;
        }
    }
    m_updateDir = m_config.cacheDir + "/update-" + m_latest + "-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
    if (!QDir().mkpath(m_updateDir)) {
        setUpdate("failed", tr("Can't create %1.").arg(m_updateDir));
        return m_updateMessage;
    }
    QFile::setPermissions(m_updateDir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    m_queue = {installer, package, checksum};
    setUpdate("downloading", tr("Downloading %1…").arg(m_latest));
    downloadNext();
    return {};
}

void Releases::downloadNext() {
    if (m_queue.isEmpty()) {
        startInstaller();
        return;
    }
    const QVariantMap asset = m_queue.takeFirst();
    const QString path = m_updateDir + "/" + asset["name"].toString();
    QNetworkRequest request{QUrl(asset["url"].toString())};
    request.setHeader(QNetworkRequest::UserAgentHeader, "herdr-master/" + m_config.current);
    request.setTransferTimeout(60000);
    QNetworkReply *reply = m_net.get(request);
    // Redirects (GitHub sends downloads on to its file host) stay on GitHub.
    connect(reply, &QNetworkReply::redirected, reply, [this, reply](const QUrl &to) {
        const QString host = to.host();
        if (host == QUrl(m_config.downloadPrefix).host() || host == "github.com" || host.endsWith(".githubusercontent.com"))
            emit reply->redirectAllowed();
        else
            reply->abort();
    });
    auto file = std::make_shared<QFile>(path);
    if (!file->open(QIODevice::WriteOnly)) {
        reply->abort();
        reply->deleteLater();
        setUpdate("failed", tr("Can't write %1: %2").arg(path, file->errorString()));
        return;
    }
    auto failed = std::make_shared<QString>();
    connect(reply, &QNetworkReply::readyRead, this, [reply, file, failed] {
        const QByteArray chunk = reply->readAll();
        if (!failed->isEmpty())
            return;
        if (file->size() + chunk.size() > kMaxAsset)
            *failed = tr("the download is far bigger than expected");
        else if (file->write(chunk) != chunk.size())
            *failed = file->errorString();
        if (!failed->isEmpty())
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, file, failed, asset] {
        reply->deleteLater();
        if (failed->isEmpty()) {
            const QByteArray rest = reply->readAll();
            if (file->write(rest) != rest.size())
                *failed = file->errorString();
        }
        if (!file->flush() && failed->isEmpty())
            *failed = file->errorString();
        file->close();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (failed->isEmpty() && (reply->error() != QNetworkReply::NoError || status != 200))
            *failed = reply->error() == QNetworkReply::OperationCanceledError ? tr("it was sent somewhere other than GitHub")
                      : reply->error() != QNetworkReply::NoError ? reply->errorString() : tr("GitHub answered %1").arg(status);
        // GitHub gives each file's size: a short file is an incomplete download.
        const qint64 expected = asset["size"].toLongLong();
        if (failed->isEmpty() && expected > 0 && QFileInfo(file->fileName()).size() != expected)
            *failed = tr("it arrived incomplete (%1 of %2 bytes)").arg(QFileInfo(file->fileName()).size()).arg(expected);
        if (!failed->isEmpty()) {
            setUpdate("failed", tr("Downloading %1 failed: %2. Nothing was installed.").arg(asset["name"].toString(), *failed));
            return;
        }
        downloadNext();
    });
}

void Releases::startInstaller() {
    // Checked here too, so a damaged download never reaches the terminal
    // (the installer checks it again).
    QString package;
    for (const QFileInfo &f : QDir(m_updateDir).entryInfoList({"herdr-master-*.pkg.tar.zst"}, QDir::Files))
        package = f.absoluteFilePath();
    QFile pkg(package), sum(package + ".sha256");
    if (!pkg.open(QIODevice::ReadOnly) || !sum.open(QIODevice::ReadOnly)) {
        setUpdate("failed", tr("The downloaded files can't be read in %1.").arg(m_updateDir));
        return;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(&pkg);
    const QByteArray expected = sum.readAll().trimmed().split(' ').value(0).toLower();
    if (hash.result().toHex() != expected) {
        setUpdate("failed", tr("The downloaded package doesn't match its checksum: it was damaged on the way. Nothing was installed; try again."));
        return;
    }
    // The terminal runs this: the installer, then it leaves its exit code
    // for the app and waits for Enter so its output can be read.
    const QString script = m_updateDir + "/run-update.sh";
    const QString exitFile = m_updateDir + "/exit-code";
    const QByteArray text = QStringLiteral(
                                "#!/bin/bash\n"
                                "# Written by Herdr Master: runs release %1's own installer.\n"
                                "cd %2 || exit 1\n"
                                // Written whole (rename), also when the window is closed or Ctrl+C.
                                "done_with() { echo \"$1\" > %3.part && mv -f %3.part %3; }\n"
                                "trap 'done_with 130; exit 130' INT TERM HUP\n"
                                ": > started\n"
                                "echo 'Herdr Master %1: running the official installer. It asks for your password (sudo) itself.'\n"
                                "echo\n"
                                "bash ./install.sh\n"
                                "code=$?\n"
                                "trap - INT TERM HUP\n"
                                "done_with \"$code\"\n"
                                "echo\n"
                                "if [ \"$code\" -eq 0 ]; then echo 'Done. Herdr Master offers to restart.'; "
                                "else echo \"The installer stopped (exit $code). Nothing else was changed by Herdr Master.\"; fi\n"
                                "read -rp 'Press Enter to close this window. ' _\n")
                                .arg(m_latest, shellQuote(m_updateDir), shellQuote(exitFile))
                                .toUtf8();
    QSaveFile out(script);
    if (!out.open(QIODevice::WriteOnly) || out.write(text) != text.size() || !out.commit()) {
        setUpdate("failed", tr("Can't write %1: %2").arg(script, out.errorString()));
        return;
    }
    QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    if (!QProcess::startDetached(m_config.terminal, {"bash", script})) {
        setUpdate("failed", tr("Couldn't open a terminal (%1). Run it yourself: bash %2").arg(m_config.terminal, script));
        return;
    }
    m_installerStarted = QDateTime::currentMSecsSinceEpoch();
    m_installerPoll.start();
    setUpdate("installing", tr("The installer runs in a terminal window: follow it there (it asks for your password)."));
}

void Releases::watchInstaller() {
    const qint64 waited = QDateTime::currentMSecsSinceEpoch() - m_installerStarted;
    QFile f(m_updateDir + "/exit-code");
    if (!f.open(QIODevice::ReadOnly)) {
        if (!QFile::exists(m_updateDir + "/started") && waited > 60 * 1000) {
            m_installerPoll.stop();
            setUpdate("failed", tr("No terminal window ran the installer within a minute (%1). Run it yourself: bash %2")
                                    .arg(m_config.terminal, m_updateDir + "/run-update.sh"));
        } else if (waited > 2 * 3600 * 1000) {
            // Two hours without an answer: the window was closed mid-way.
            m_installerPoll.stop();
            setUpdate("failed", tr("The installer didn't finish (its window may have been closed). Run Update again."));
        }
        return;
    }
    m_installerPoll.stop();
    bool ok = false;
    const int code = f.readAll().trimmed().toInt(&ok);
    if (ok && code == 0)
        confirmInstalled();
    else if (ok && code == 130)
        setUpdate("failed", tr("The installer was stopped before it finished. Nothing was restarted; run Update again."));
    else
        setUpdate("failed", tr("The installer stopped (exit %1). See its terminal window; nothing was restarted.").arg(ok ? QString::number(code) : "?"));
}

// The installer said it worked: the installed app must now be the new version.
void Releases::confirmInstalled() {
    auto *probe = new QProcess(this);
    QTimer::singleShot(10000, probe, &QProcess::kill);
    connect(probe, &QProcess::finished, this, [this, probe] {
        probe->deleteLater();
        const QString version = QString::fromUtf8(probe->readAllStandardOutput()).trimmed().section(' ', -1);
        if (version == m_latest) {
            setUpdate("installed", tr("Herdr Master %1 is installed. Restart to use it; drafts and the outbox are kept.").arg(m_latest));
            emit notice(m_updateMessage);
        } else {
            setUpdate("failed", tr("The installer finished, but %1 is version %2, not %3. Nothing was restarted.")
                                    .arg(m_config.installed, version.isEmpty() ? tr("unknown") : version, m_latest));
        }
    });
    connect(probe, &QProcess::errorOccurred, this, [this, probe](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        probe->deleteLater();
        setUpdate("failed", tr("The installer finished, but %1 can't be started (%2). Nothing was restarted.").arg(m_config.installed, probe->errorString()));
    });
    probe->start(m_config.installed, {"--version"});
}

void Releases::cancelUpdate() {
    if (m_updateState != "installing")
        return;
    m_installerPoll.stop();
    setUpdate("", {});
}

void Releases::restart() {
    if (m_restarting || m_updateState != "installed")
        return;
    m_restarting = true;
    emit changed();
    // The installed build must load before this window goes.
    auto *probe = new QProcess(this);
    auto *limit = new QTimer(probe);
    limit->setSingleShot(true);
    connect(limit, &QTimer::timeout, probe, &QProcess::kill);
    auto done = std::make_shared<bool>(false);
    auto end = [this, probe, done](bool ok, const QString &why) {
        if (*done)
            return;
        *done = true;
        probe->deleteLater();
        if (ok && QProcess::startDetached(m_config.installed, {"--relaunched"})) {
            emit quitRequested();
            return;
        }
        m_restarting = false;
        emit changed();
        emit notice(tr("The updated app wasn't started (%1); this one keeps running.").arg(ok ? tr("it couldn't be launched") : why));
    };
    connect(probe, &QProcess::finished, this, [end](int code, QProcess::ExitStatus status) {
        end(status == QProcess::NormalExit && code == 0,
            status == QProcess::NormalExit ? tr("its self-test exited %1").arg(code) : tr("its self-test crashed or hung"));
    });
    connect(probe, &QProcess::errorOccurred, this, [probe, end](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            end(false, probe->errorString());
    });
    limit->start(20000);
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("QT_QPA_PLATFORM", "offscreen");
    probe->setProcessEnvironment(env);
    probe->start(m_config.installed, {"--self-test"});
}
