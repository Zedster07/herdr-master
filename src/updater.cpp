#include "updater.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <sys/stat.h>

namespace {
bool statFile(const QString &path, quint64 *dev, quint64 *ino, qint64 *mtime) {
    struct stat st;
    if (::stat(QFile::encodeName(path).constData(), &st) != 0)
        return false;
    *dev = st.st_dev;
    *ino = st.st_ino;
    *mtime = qint64(st.st_mtim.tv_sec) * 1000 + st.st_mtim.tv_nsec / 1000000;
    return true;
}
}

Updater::Updater(const QString &userBinary, const QString &buildInfo, const QString &running, QObject *parent)
    : QObject(parent), m_userBinary(userBinary), m_buildInfo(buildInfo), m_running(running) {
    statFile(running, &m_runDev, &m_runIno, &m_runTime);
    // build.json is written last by bin/install-user; a poll is the safety net.
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &Updater::check);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &Updater::check);
    m_poll.setInterval(60000);
    connect(&m_poll, &QTimer::timeout, this, &Updater::check);
    m_poll.start();
    check();
}

void Updater::check() {
    const QString dir = QFileInfo(m_buildInfo).absolutePath();
    if (QFileInfo(dir).isDir() && !m_watcher.directories().contains(dir))
        m_watcher.addPath(dir);
    quint64 dev = 0, ino = 0;
    qint64 mtime = 0;
    // Newer than what runs, and not the very file that runs.
    bool newer = m_runTime > 0 && statFile(m_userBinary, &dev, &ino, &mtime)
                 && !(dev == m_runDev && ino == m_runIno) && mtime > m_runTime
                 && QFileInfo(m_userBinary).isExecutable();
    if (newer) {
        // A copy of the very build that runs isn't an update. Compared once
        // per installed file.
        const QString seen = QString("%1:%2:%3").arg(dev).arg(ino).arg(mtime);
        if (seen != m_seen) {
            m_seen = seen;
            QFile a(m_userBinary), b(m_running);
            // Running from that very path: it was replaced, so it's new.
            const bool samePath = QFileInfo(m_userBinary).absoluteFilePath() == QFileInfo(m_running).absoluteFilePath();
            m_seenSame = !samePath && a.size() == b.size() && a.open(QIODevice::ReadOnly) && b.open(QIODevice::ReadOnly)
                         && a.readAll() == b.readAll();
        }
        newer = !m_seenSame;
    }
    QString version;
    QFile f(m_buildInfo);
    if (newer && f.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
        version = o["version"].toString();
        if (!o["commit"].toString().isEmpty())
            version += (version.isEmpty() ? "" : " ") + QString("(%1)").arg(o["commit"].toString());
    }
    if (newer == m_available && version == m_version && m_seen == m_stampShown)
        return;
    m_stampShown = m_seen;
    m_available = newer;
    m_version = version;
    emit changed();
}

void Updater::relaunch() {
    if (!m_available || m_relaunching)
        return;
    m_relaunching = true;
    emit changed();
    // A build that doesn't even start must not replace a working window.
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
        if (ok && QProcess::startDetached(m_userBinary, {"--relaunched"})) {
            emit quitRequested();
            return;
        }
        m_relaunching = false;
        emit changed();
        emit notice(tr("The new build in %1 wasn't started (%2); this one keeps running.")
                        .arg(m_userBinary, ok ? tr("it couldn't be launched") : why));
    };
    connect(probe, &QProcess::finished, this, [probe, end](int code, QProcess::ExitStatus status) {
        if (status == QProcess::NormalExit && code == 0)
            end(true, {});
        else
            end(false, status == QProcess::NormalExit ? tr("its self-test exited %1: %2").arg(code).arg(QString::fromUtf8(probe->readAllStandardError()).trimmed().right(300))
                                                       : tr("its self-test crashed or hung"));
    });
    connect(probe, &QProcess::errorOccurred, this, [probe, end](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            end(false, probe->errorString());
    });
    limit->start(20000);
    probe->setProcessEnvironment([] {
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("QT_QPA_PLATFORM", "offscreen");  // no window for the check
        return env;
    }());
    probe->start(m_userBinary, {"--self-test"});
}
