#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>

// A newer user-level build (bin/install-user puts it in ~/.local/bin and
// writes ~/.local/share/herdr-master/build.json): offers to relaunch into it.
class Updater : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool available READ available NOTIFY changed)
    Q_PROPERTY(QString version READ version NOTIFY changed)
    Q_PROPERTY(bool relaunching READ relaunching NOTIFY changed)
    // Which installed file is on offer (for "Later": until another one is).
    Q_PROPERTY(QString stamp READ stamp NOTIFY changed)
public:
    // running: the executable of this process (its file as it was at start).
    Updater(const QString &userBinary, const QString &buildInfo, const QString &running, QObject *parent = nullptr);
    bool available() const { return m_available; }
    QString version() const { return m_version; }
    bool relaunching() const { return m_relaunching; }
    QString stamp() const { return m_available ? m_seen : QString(); }
    QString userBinary() const { return m_userBinary; }
    void check();
    // Checks the new build loads its window (--self-test), then starts it (it waits for
    // this one's lock) and asks the app to quit. false + a notice if not.
    Q_INVOKABLE void relaunch();
signals:
    void changed();
    void notice(const QString &message);
    void quitRequested();
private:
    QString m_userBinary;
    QString m_buildInfo;
    quint64 m_runDev = 0, m_runIno = 0;
    qint64 m_runTime = 0;
    bool m_available = false;
    bool m_relaunching = false;
    QString m_version;
    QFileSystemWatcher m_watcher;
    QTimer m_poll;
    // The last user binary looked at, and whether it's the same build as
    // the one running (installed from the very build/ file that runs).
    QString m_seen;
    QString m_stampShown;
    bool m_seenSame = false;
    QString m_running;
};
