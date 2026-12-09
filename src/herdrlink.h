#pragma once

#include <QHash>
#include <QJsonArray>
#include <QLocalSocket>
#include <QObject>
#include <QProcess>
#include <QTimer>

// Live agent status from herdr (PROTOCOL.md section 3): takes a snapshot with
// `herdr pane list` + `herdr agent list` + `herdr workspace list`, subscribes on the socket to status
// changes for every pane, and starts over whenever panes come or go or the
// socket drops. Follows ~/herdr-master/herdr-watch.py.
class HerdrLink : public QObject {
    Q_OBJECT

public:
    HerdrLink(const QString &socketPath, const QString &program, QObject *parent = nullptr);
    ~HerdrLink() override;

    void start();
    // Takes a fresh snapshot now, e.g. after the app changed the topology.
    void refresh();
    // Looks at `herdr agent list` and takes a fresh snapshot if the agent
    // names differ: `herdr agent start` names a pane after its
    // pane.agent_detected, and no event says so (v0.5.3).
    void checkNames();
    bool available() const { return m_available; }
    QString error() const { return m_error; }
    // True only when no server answers at all (no socket, or nothing
    // listening on it), not for other trouble talking to a running one.
    bool serverDown() const { return m_serverDown; }
    // Tries to connect now (after starting a server), not in 5 s.
    void connectNow() { if (!m_available) reconnect(0); }
    // agent name -> idle|working|blocked|done|unknown
    QHash<QString, QString> agents() const;
    // The last snapshot: `pane list` panes and `workspace list` workspaces
    // (in herdr's order), and pane_id -> agent name.
    QJsonArray panes() const { return m_panes; }
    QJsonArray workspaces() const { return m_workspaces; }
    QHash<QString, QString> paneNames() const { return m_paneName; }

signals:
    void changed();

private:
    void reconnect(int delay);
    void snapshot();
    void subscribe();
    void readSocket();
    void fail(const QString &error);

    QString m_socketPath;
    QString m_program;
    QLocalSocket m_socket;
    QTimer m_reconnect;
    QTimer m_reconcile;      // every 30 s, a safety net
    QTimer m_lateNames;      // shortly after the topology changed
    int m_lateChecks = 0;
    bool m_checking = false;
    QByteArray m_buffer;
    bool m_available = false;
    bool m_serverDown = false;
    bool m_restarting = false;
    QString m_error;
    QHash<QString, QString> m_paneStatus; // pane_id -> status
    QHash<QString, QString> m_paneName;   // pane_id -> agent name
    QProcess m_process;
    int m_step = 0;
    QByteArray m_paneList;
    QByteArray m_agentList;
    QJsonArray m_panes;
    QJsonArray m_workspaces;
};
