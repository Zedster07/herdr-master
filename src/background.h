#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QStringList>

// Background shells of a live Claude agent (PROTOCOL.md section 8): shells its
// Bash tool started that outlive the turn. Read from the process tree, with
// the screen's "N shells" footer as a fallback.
namespace Background {

// One short description per background shell under `pid`: children (or
// deeper descendants) whose command line sources a Claude shell snapshot.
// `procRoot` is /proc, or a stand-in for the tests.
QStringList shells(qint64 pid, const QString &procRoot = "/proc");

// The command a shell runs, from its `bash -c "source … && eval '<cmd>' …"`
// command line, without a leading `cd <dir> &&` and shortened.
QString describe(const QString &cmdline);

// "· 3 shells" / "1 shell still running" on the screen, or -1.
int footerCount(const QString &screen);

// Claude's "Background work is running" question when exiting.
bool exitDialogShown(const QString &screen);

} // namespace Background

// Keeps each live agent's background shells current: looks again shortly
// after herdr reports a change, and every 15 s while any agent has some.
class BackgroundWatch : public QObject {
    Q_OBJECT

public:
    BackgroundWatch(const QString &program, const QString &procRoot = "/proc", QObject *parent = nullptr);
    // agent name -> pane id of every live agent.
    void setAgents(const QHash<QString, QString> &panes);
    QStringList shells(const QString &agent) const { return m_shells.value(agent); }
    QHash<QString, int> counts() const;
    // Whether the last look at this agent got an answer.
    bool known(const QString &agent) const { return m_known.contains(agent); }
    void scanNow();
    void setDelays(int soon, int repeat);

signals:
    void changed();

private:
    QString m_program;
    QString m_procRoot;
    QHash<QString, QString> m_panes;
    QHash<QString, QStringList> m_shells;
    QSet<QString> m_known;
    QTimer m_soon;
    QTimer m_repeat;
    int m_generation = 0;
};
