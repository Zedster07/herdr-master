#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>
#include <QVariantList>

// Staging locks (PROTOCOL.md 13): <state>/locks.json, written by master or
// an agent, read-only here. Each lock is shown in a banner until it ends;
// an ended one is shown greyed (for a while) and otherwise ignored.
class Locks : public QObject {
    Q_OBJECT
    // [{id, owner, what, until (ms since epoch), created, expired}], live
    // ones first, soonest end first.
    Q_PROPERTY(QVariantList locks READ locks NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
public:
    explicit Locks(const QString &file, QObject *parent = nullptr);
    QVariantList locks() const { return m_locks; }
    QString error() const { return m_error; }
    void reload();
    // How long an ended lock stays (greyed) in the banner.
    static constexpr qint64 kShowEnded = 2 * 3600 * 1000;
signals:
    void changed();
private:
    void watch();
    QString m_file;
    QFileSystemWatcher m_watcher;
    QTimer m_settle;
    QTimer m_expiry;  // re-sorts when a lock ends
    QVariantList m_locks;
    QString m_error;
};
