#include <QBuffer>
#include <QClipboard>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QLocalServer>
#include <QDirIterator>
#include "models.h"
#include <QTextDocument>
#include <QTextList>
#include <QRegularExpression>
#include <QLocalSocket>
#include <QMimeData>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QElapsedTimer>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "decisions.h"
#include "activelinks.h"
#include "weekly.h"
#include "releases.h"
#include <QTcpServer>
#include <QCryptographicHash>
#include <memory>
#include "cardmodel.h"
#include "sectionmodel.h"
#include "links.h"
#include "opener.h"
#include "labels.h"
#include "masterreply.h"
#include "masterkeeper.h"
#include "notifier.h"
#include "locks.h"
#include "updater.h"
#include "agentscreens.h"
#include "costs.h"
#include "away.h"
#include "phone.h"
#include "phoneapi.h"
#include "phoneauth.h"
#include "tailscalecheck.h"
#include "techwatch.h"
#include "researchrun.h"
#include <sys/stat.h>
#include <utime.h>
#include <QClipboard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QNetworkInterface>
#include <QTextFragment>
#include "outbox.h"
#include "startup.h"
#include "protocol.h"
#include "sessions.h"
#include "workspaces.h"
#include "background.h"
#include "theme.h"
#include "translator.h"

static qint64 g_phoneNow = 0;  // the phone API's clock in tests

static void write(const QString &path, const QByteArray &contents) {
    QDir().mkpath(QFileInfo(path).path());
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(contents);
}

static QList<QJsonObject> lines(const QString &path) {
    QList<QJsonObject> result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return result;
    while (!file.atEnd()) {
        const QByteArray line = file.readLine().trimmed();
        if (!line.isEmpty())
            result << QJsonDocument::fromJson(line).object();
    }
    return result;
}

// A stand-in for herdr: logs each call; fails while <dir>/fail exists.
static QString fakeHerdr(const QString &dir) {
    const QString path = dir + "/herdr";
    write(path, QString("#!/bin/sh\n"
                        "if [ -e '%1/fail' ]; then echo '{\"error\":{\"code\":\"agent_blocked\",\"message\":\"blocked\"}}'; exit 1; fi\n"
                        "printf '%s|%s|%s|%s\\n' \"$1\" \"$2\" \"$3\" \"$4\" >> '%1/calls'\n").arg(dir).toUtf8());
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return path;
}


// A scripted herdr for closing and resuming: state lives in files in `dir`
// (status, noclaude, stubborn, panes, startfail); every call is logged.
static QString fakeSessionHerdr(const QString &dir) {
    const QString path = dir + "/herdr";
    write(path, QString(R"PY(#!/usr/bin/env python3
import json, os, sys
D = "%1"
a = sys.argv[1:]
open(D + "/calls", "a").write("|".join(a) + "\n")
def has(f): return os.path.exists(os.path.join(D, f))
def read(f, d): return open(os.path.join(D, f)).read().strip() if has(f) else d
def ok(r): print(json.dumps({"result": r})); sys.exit(0)
def err(c, m): print(json.dumps({"error": {"code": c, "message": m}})); sys.exit(1)
cmd = " ".join(a[:2])
if cmd == "agent get":
    if has("getdown"): err("server_unavailable", "herdr server not running")
    if has("gone"): err("agent_not_found", "agent target %s not found" % a[2])
    ok({"agent": {"agent": "claude", "name": a[2], "pane_id": "w9:p1", "workspace_id": "w9", "cwd": "/fallback",
                  "agent_status": read("status", "idle")}})
if cmd == "pane process-info":
    procs = [{"name": "bun", "pid": 7}]
    if not has("noclaude"): procs.insert(0, {"name": "claude", "pid": 4242})
    ok({"process_info": {"foreground_processes": procs, "pane_id": a[3]}})
if cmd == "agent prompt":
    if a[3] == "/exit" and not has("stubborn") and not has("bgdialog"): open(D + "/gone", "w").close()
    ok({})
if cmd == "pane read":
    print("Background work is running\n  1. Exit and stop tasks\n  2. Stay" if has("bgdialog") else "> ")
    sys.exit(0)
if cmd == "pane send-keys":
    if a[3] == "1" and has("bgdialog"):
        os.remove(D + "/bgdialog"); open(D + "/gone", "w").close()
    ok({})
if cmd == "pane list":
    ok({"panes": [{"pane_id": "w9:p%d" % (i + 1), "workspace_id": "w9"} for i in range(int(read("panes", "1")))]
                 + [{"pane_id": "w1:p1", "workspace_id": "w1"}]})
if cmd == "workspace create":
    ok({"workspace": {"workspace_id": "w8"}, "root_pane": {"pane_id": "w8:p1"}, "tab": {"tab_id": "w8:t1"}})
if cmd == "agent start":
    if has("startfail"): err("agent_not_ready", "blocked during startup")
    if has("gone"): os.remove(D + "/gone")
    ok({"agent": {"name": a[2]}})
ok({})
)PY").arg(dir).toUtf8());
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    QDir(dir).mkpath("sessions");
    write(dir + "/sessions/4242.json", R"({"pid":4242,"sessionId":"sid-1","cwd":"/work/x"})");
    return path;
}

static QStringList callLines(const QString &dir) {
    QFile file(dir + "/calls");
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(file.readAll()).split('\n', Qt::SkipEmptyParts);
}


// A scripted herdr for idle workspaces. topology.json holds workspaces,
// panes and agents; a pane's shell cwd is in cwd-<pane>, and busy-<pane>
// means something other than the shell runs there. Every call is logged.
static QString fakeTopologyHerdr(const QString &dir) {
    const QString path = dir + "/herdr";
    write(path, QString(R"PY(#!/usr/bin/env python3
import json, os, re, sys
D = "%1"
a = sys.argv[1:]
open(D + "/calls", "a").write("|".join(a) + "\n")
def f(name): return os.path.join(D, name.replace(":", "_"))
def has(n): return os.path.exists(f(n))
def load(): return json.load(open(f("topology.json")))
def save(t): json.dump(t, open(f("topology.json"), "w"))
def ok(r): print(json.dumps({"result": r})); sys.exit(0)
def err(c, m): print(json.dumps({"error": {"code": c, "message": m}})); sys.exit(1)
def pane(t, p): return next(x for x in t["panes"] if x["pane_id"] == p)
def cwd(t, p): return open(f("cwd-" + p)).read() if has("cwd-" + p) else pane(t, p)["cwd"]
cmd = " ".join(a[:2])
t = load()
if cmd == "pane list": ok({"panes": t["panes"]})
if cmd == "agent list": ok({"agents": t.get("agents", [])})
if cmd == "workspace list": ok({"workspaces": t["workspaces"]})
if cmd == "pane process-info":
    p = a[3]
    procs = [{"name": "bash", "pid": 100, "cwd": cwd(t, p)}]
    if has("busy-" + p): procs = [{"name": "claude", "pid": 4242, "cwd": cwd(t, p)}]
    ok({"process_info": {"foreground_processes": procs, "shell_pid": 100, "pane_id": p}})
if cmd == "pane run":
    m = re.match(r"cd '(.*)'$", a[3])
    if m: open(f("cwd-" + a[2]), "w").write(m.group(1).replace("'\\''", "'"))
    ok({})
if cmd == "pane split":
    ws = pane(t, a[2])["workspace_id"]
    new = ws + ":p9"
    folder = a[a.index("--cwd") + 1]
    t["panes"].append({"pane_id": new, "workspace_id": ws, "cwd": folder, "agent": None})
    save(t)
    ok({"pane": {"pane_id": new}})
if cmd == "pane close":
    t["panes"] = [x for x in t["panes"] if x["pane_id"] != a[2]]
    save(t)
    ok({})
if cmd == "pane send-keys":
    if a[3] == "ctrl+c" and has("busy-" + a[2]): os.remove(f("busy-" + a[2]))
    ok({})
if cmd == "agent start":
    p = a[a.index("--pane") + 1]
    if has("startfail"):
        open(f("busy-" + p), "w").close()
        err("agent_not_ready", "claude is waiting at its trust prompt")
    pane(t, p)["agent"] = "claude"
    t.setdefault("agents", []).append({"name": a[2], "pane_id": p, "agent_status": "idle"})
    save(t)
    ok({"agent": {"name": a[2]}})
ok({})
)PY").arg(dir).toUtf8());
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return path;
}

static QJsonObject topology(const QString &dir) {
    QFile file(dir + "/topology.json");
    file.open(QIODevice::ReadOnly);
    return QJsonDocument::fromJson(file.readAll()).object();
}

static void feed(Workspaces &w, const QString &dir) {
    const QJsonObject t = topology(dir);
    QHash<QString, QString> names;
    for (const auto &a : t["agents"].toArray())
        names.insert(a.toObject()["pane_id"].toString(), a.toObject()["name"].toString());
    w.setTopology(t["workspaces"].toArray(), t["panes"].toArray(), names, true);
}

// A transcript: optional first prompt, then the given ai-titles, padded.
static void transcript(const QString &path, const QStringList &titles, const QString &prompt = "hello there",
                       int paddingLines = 0, const QDateTime &modified = {}) {
    QByteArray data;
    data += R"({"type":"user","isMeta":true,"message":{"role":"user","content":"<local-command-caveat>x"}})" "\n";
    if (!prompt.isEmpty())
        data += QJsonDocument(QJsonObject{{"type", "user"}, {"message", QJsonObject{{"role", "user"}, {"content",
                    QJsonArray{QJsonObject{{"type", "text"}, {"text", prompt}}}}}}}).toJson(QJsonDocument::Compact) + "\n";
    for (const QString &title : titles) {
        data += QJsonDocument(QJsonObject{{"type", "ai-title"}, {"aiTitle", title}}).toJson(QJsonDocument::Compact) + "\n";
        for (int i = 0; i < paddingLines; ++i)
            data += R"({"type":"assistant","message":{"content":"padding padding padding padding padding padding padding padding"}})" "\n";
    }
    QDir().mkpath(QFileInfo(path).path());
    write(path, data);
    if (modified.isValid()) {
        QFile file(path);
        file.open(QIODevice::ReadWrite);
        file.setFileTime(modified, QFileDevice::FileModificationTime);
    }
}

static QByteArray card(const QString &agent, const QString &state, const QString &updated,
                       const QString &questions = "[]") {
    return QString(R"({"v":1,"agent":"%1","label":"%1","topic":"t","updated_at":"%3","seq":1,
        "headline":"h","briefing":"- b","state":"%2","questions":%4,"actions":[],"history":[]})")
        .arg(agent, state, updated, questions).toUtf8();
}

// Notifications go here in the tests: what was shown, closed, and a switch
// for Do Not Disturb.
class FakeSink : public NotifySink {
public:
    struct Shown { uint id; QString summary, body; QStringList actions; };
    QList<Shown> shown;
    QList<uint> closedIds;
    bool dnd = false;
    uint next = 100;
    int failNext = 0;
    void notify(const QString &summary, const QString &body, const QStringList &actions,
                std::function<void(uint, const QString &)> done) override {
        if (failNext > 0) {
            --failNext;
            done(0, "no server");
            return;
        }
        shown.append({++next, summary, body, actions});
        done(next, {});
    }
    void close(uint id) override { closedIds << id; }
    void doNotDisturb(std::function<void(bool)> done) override { done(dnd); }
    void click(uint id, const QString &action) { emit actionInvoked(id, action); }
};

// A tech watch request file (v0.14), as techwatch.py writes it.
static QByteArray techRequest(const QString &id, const QString &agent, const QString &status,
                              const QString &title = "Move to Vitest", const QString &extra = {}) {
    return QString(R"({"v":1,"id":"%1","agent":"%2","role":"%2-role","role_title":"Role of %2","emoji":"🧪",
        "title":"%4","kind":"upgrade","technology":"Vitest 4","current":"Jest 29","scope":"web",
        "why":"Faster runs.\nLine two.","benefit":"CI in half the time","evidence":%6,
        "maturity":"stable","risk":"low","effort":"S","status":"%3","created_at":"2026-12-07T10:00:00Z",
        "decided_at":null,"user_note":"","history":[]%5})").arg(id, agent, status, title, extra)
        // (Outside the raw string: moc reads a // in one as a comment.)
        .arg("[\"https://vitest.dev\",\"/etc/hostname\",\"docs/x.md\",\"file:///etc\"]").toUtf8();
}

// The outbox lines that carry a message (not the delivery marks).
static QList<QJsonObject> sentLines(const QString &path) {
    QList<QJsonObject> out;
    for (const auto &l : lines(path))
        if (l.contains("message"))
            out << l;
    return out;
}

// A stand-in techwatch.py: logs its arguments (one per line, then "--"),
// then does what <dir>/tw-mode says: ok (rewrites the status in the
// request file), quiet (exits 0, changes nothing), fail (exits 1).
static QString fakeTechwatch(const QString &dir, const QString &requests) {
    const QString path = dir + "/techwatch.py";
    write(path, QString(R"PY(import json, os, sys
D, R = "%1", "%2"
a = sys.argv[1:]
open(D + "/tw-args", "a").write("\n".join(a) + "\n--\n")
mode = open(D + "/tw-mode").read().strip() if os.path.exists(D + "/tw-mode") else "ok"
if mode == "race":
    # Decided elsewhere a moment before; techwatch.py refuses (as since 2026-12-07).
    p = os.path.join(R, a[1] + ".json"); r = json.load(open(p)); r["status"] = "approved"
    json.dump(r, open(p + ".tmp", "w")); os.replace(p + ".tmp", p)
    sys.exit(a[1] + " is already approved; pass --force to change it")
if mode == "fail":
    print("Traceback ...\nKeyError: 'T-0009'", file=sys.stderr); sys.exit(1)
if mode == "ok":
    p = os.path.join(R, a[1] + ".json"); r = json.load(open(p))
    r["status"] = {"approve": "approved", "decline": "declined", "needs-info": "needs-info"}[a[2]]
    r["user_note"] = a[3][len("--note="):]
    json.dump(r, open(p + ".tmp", "w")); os.replace(p + ".tmp", p)
print(a[1], r["status"] if mode == "ok" else "")
)PY").arg(dir, requests).toUtf8());
    return path;
}

// A stand-in scout.py (v0.19 phone tests): logs its arguments, then sets the
// status in the opportunity file SCOUT_STATE points at.
static QString fakeScout(const QString &dir) {
    const QString path = dir + "/scout.py";
    write(path, QString(R"PY(import json, os, sys
D = "%1"
a = sys.argv[1:]
open(D + "/sc-args", "a").write("\n".join(a) + "\n--\n")
if a[0] != "decide":
    sys.exit(0)
p = os.path.join(os.environ["SCOUT_STATE"], "opps", a[1] + ".json"); r = json.load(open(p))
r["status"] = {"dismiss": "dismissed"}.get(a[2], a[2])
r["user_note"] = a[3][len("--note="):]
json.dump(r, open(p + ".tmp", "w")); os.replace(p + ".tmp", p)
print(a[1], r["status"])
)PY").arg(dir).toUtf8());
    return path;
}


// A fake GitHub for the update checks (v0.21): answers each path with a
// fixed response, and counts what was asked.
struct FakeReleaseFeed {
    QTcpServer server;
    QHash<QString, QByteArray> responses;  // path -> full HTTP response
    QStringList asked;
    FakeReleaseFeed() {
        server.listen(QHostAddress::LocalHost);
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            QTcpSocket *s = server.nextPendingConnection();
            auto buffer = std::make_shared<QByteArray>();
            QObject::connect(s, &QTcpSocket::readyRead, s, [this, s, buffer] {
                buffer->append(s->readAll());
                if (!buffer->contains("\r\n\r\n"))
                    return;
                const QString path = QString::fromUtf8(buffer->split(' ').value(1));
                asked << path + " " + QString::fromUtf8(*buffer).section("\r\n", 1).toLower().section("user-agent: ", 1).section("\r\n", 0, 0);
                s->write(responses.value(path, "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"));
                s->disconnectFromHost();
            });
        });
    }
    QString url(const QString &path) const { return QString("http://127.0.0.1:%1%2").arg(server.serverPort()).arg(path); }
    static QByteArray ok(const QByteArray &body, const QByteArray &extra = {}) {
        return "HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n" + extra + "Connection: close\r\n\r\n" + body;
    }
    // A release as GitHub's API gives it, with its three files.
    // size 0: not given (GitHub always gives it; tests set it where it matters).
    QByteArray release(const QString &tag, const QString &notes, const QString &assetBase, qint64 size = 0) const {
        const QString pkg = "herdr-master-" + tag.mid(1) + "-1-x86_64.pkg.tar.zst";
        QJsonArray assets;
        for (const QString &name : {QString("install.sh"), pkg, pkg + ".sha256"})
            assets.append(QJsonObject{{"name", name}, {"browser_download_url", assetBase + name}, {"size", size}});
        return ok(QJsonDocument(QJsonObject{{"tag_name", tag}, {"body", notes}, {"assets", assets}}).toJson());
    }
};

// A stand-in for the HQ service: canned HTTP on a loopback port.
// Records every request. No QHttpServer (optional in this build).
class FakeHq : public QObject {
public:
    struct Request {
        QByteArray method, path, auth, contentType, body;
    };
    QList<Request> requests;
    int connections = 0;
    // status code and body for a request; the default answers HQ's own shapes.
    std::function<QPair<int, QByteArray>(const Request &)> handler = [](const Request &r) {
        if (r.path == "/plugin/v1/status")
            return qMakePair(200, QByteArray(R"({"ok":true,"badge":{"online":true,"version":"1","review_waiting":2,)"
                                             R"("answers_waiting":1,"confirmed_today":0,"feeds_failing":[],"feeds_warnings":[]}})"));
        return qMakePair(200, QByteArray(R"({"ok":true,"sessions_ended":0})"));
    };

    FakeHq() {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = m_server.nextPendingConnection()) {
                ++connections;
                connect(s, &QTcpSocket::readyRead, this, [this, s] { read(s); });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            }
        });
    }
    bool listen(quint16 port = 0) { return m_server.listen(QHostAddress::LocalHost, port); }
    void stop() { m_server.close(); }
    quint16 port() const { return m_server.serverPort(); }
    QString url() const { return QString("http://127.0.0.1:%1").arg(port()); }
    QList<Request> posts() const {
        QList<Request> out;
        for (const auto &r : requests)
            if (r.method == "POST")
                out << r;
        return out;
    }

private:
    void read(QTcpSocket *s) {
        QByteArray &buffer = m_buffers[s];
        buffer += s->readAll();
        const int end = buffer.indexOf("\r\n\r\n");
        if (end < 0)
            return;
        const QList<QByteArray> head = buffer.left(end).split('\n');
        Request r;
        const QList<QByteArray> first = head.first().trimmed().split(' ');
        r.method = first.value(0);
        r.path = first.value(1);
        int length = 0;
        for (const auto &line : head.mid(1)) {
            const int colon = line.indexOf(':');
            const QByteArray key = line.left(colon).trimmed().toLower();
            const QByteArray value = line.mid(colon + 1).trimmed();
            if (key == "content-length")
                length = value.toInt();
            else if (key == "authorization")
                r.auth = value;
            else if (key == "content-type")
                r.contentType = value;
        }
        if (buffer.size() < end + 4 + length)
            return;
        r.body = buffer.mid(end + 4, length);
        m_buffers.remove(s);
        requests << r;
        const auto [status, body] = handler(r);
        s->write("HTTP/1.1 " + QByteArray::number(status) + " X\r\nContent-Type: application/json\r\nContent-Length: "
                 + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
        s->disconnectFromHost();
    }
    QTcpServer m_server;
    QHash<QTcpSocket *, QByteArray> m_buffers;
};

static const char *kHqSecret = "s3cr3t-tok3n-ZZ9";
static QStringList g_logLines;
static QtMessageHandler g_previousHandler = nullptr;
static void captureLog(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    g_logLines << message;
    if (g_previousHandler)
        g_previousHandler(type, context, message);
}

// A token file the way the main session writes it (mode 600).
static QString hqTokenFile(const QString &dir, const QByteArray &content = QByteArray("Authorization: Bearer ") + kHqSecret + "\n",
                           QFile::Permissions mode = QFile::ReadOwner | QFile::WriteOwner) {
    const QString path = dir + "/hook-auth.d/herdr-app";
    write(path, content);
    QFile::setPermissions(path, mode);
    return path;
}

class HerdrMasterTests : public QObject {
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> m_home;

private slots:
    // The tests start from the user's home folder in places (a new agent's
    // folder, the installer's terminal): a run with a HOME that doesn't
    // exist (a CI box, a fake user) gets a scratch one.
    void initTestCase()
    {
        if (!QFileInfo(QDir::homePath()).isDir()) {
            m_home.reset(new QTemporaryDir);
            QVERIFY(m_home->isValid());
            qputenv("HOME", m_home->path().toUtf8());
        }
    }

    // v0.22: which model an agent starts with. The C++ and the shipped
    // agent-model.py must give the same answers.
    void modelsFollowTheRoleAndNeverFable()
    {
        QTemporaryDir dir;
        const QString team = dir.filePath("team.json");
        write(team, R"({"v":1,"model_policy":{"default":"fable","never_auto":[]},"roles":[
            {"id":"a","title":"A","agent":"web","model":"sonnet"},
            {"id":"b","title":"B","agent":"scout","model":"Haiku"},
            {"id":"c","title":"C","agent":"greedy","model":"fable"},
            {"id":"d","title":"D","agent":"typo","model":"sonet"},
            {"id":"e","title":"E","agent":"plain"}]})");
        const QList<QPair<QString, QString>> expected = {
            {"web", "sonnet"}, {"scout", "haiku"}, {"greedy", "opus"}, {"typo", "opus"},
            {"plain", "opus"}, {"nobody", "opus"}};
        const QString script = QStringLiteral(SRCDIR "/../kit/master/agent-model.py");
        auto python = [&](const QStringList &args, int *code = nullptr) {
            QProcess p;
            p.start("python3", QStringList{script, "--team", team} + args);
            p.waitForFinished(15000);
            if (code)
                *code = p.exitCode();
            return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
        };
        for (const auto &[agent, model] : expected) {
            QCOMPARE(Models::forAgent(team, agent), model);
            QCOMPARE(python({agent}), model);
            QCOMPARE(Models::forAgent(team, agent, true), QString("opus"));
            QCOMPARE(python({agent, "--risky"}), QString("opus"));
        }
        QCOMPARE(Models::forAgent({}, "web"), QString("opus"));
        QCOMPARE(Models::forAgent(dir.filePath("none.json"), "web"), QString("opus"));
        write(dir.filePath("broken.json"), "{");
        QCOMPARE(Models::forAgent(dir.filePath("broken.json"), "web"), QString("opus"));
        // Fable only when the user says so.
        QCOMPARE(python({"web", "--user-picked", "fable"}), QString("fable"));
        int code = 0;
        QCOMPARE(python({"web", "--user-picked", "gpt"}, &code), QString());
        QCOMPARE(code, 2);
        QVERIFY(Models::userMayPick("fable"));
        QVERIFY(!Models::userMayPick("gpt"));
        // The shipped template: every role has a model, none of them Fable.
        QFile f(QStringLiteral(SRCDIR "/../kit/master/team-template/team.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonArray roles = QJsonDocument::fromJson(f.readAll()).object()["roles"].toArray();
        QVERIFY(!roles.isEmpty());
        for (const auto &r : roles)
            QVERIFY(QStringList({"opus", "sonnet", "haiku"}).contains(r.toObject()["model"].toString()));
    }

    // No way to start an agent gives --continue or Fable by itself, and the
    // app has only one place that builds `agent start`.
    void noStartPathContinuesOrPicksFable()
    {
        QTemporaryDir dir;
        const QString team = dir.filePath("team.json");
        write(team, R"({"model_policy":{"default":"fable"},"roles":[{"id":"a","title":"A","agent":"a","model":"fable"}]})");
        for (const QString &session : {QString(), QString("sid")})
            for (const QString &prompt : {QString(), QString("hello")}) {
                const QStringList args = Models::startArgs(team, "a", "claude", "w1:p1", session, prompt);
                QVERIFY(!args.contains("--continue") && !args.contains("-c") && !args.contains("fable"));
                QCOMPARE(args.value(args.indexOf("--model") + 1), QString("opus"));
                QCOMPARE(args.contains("--resume"), !session.isEmpty());
            }
        QDirIterator it(QStringLiteral(SRCDIR "/../src"), {"*.cpp", "*.h", "*.qml"}, QDir::Files);
        int builders = 0;
        while (it.hasNext()) {
            QFile f(it.next());
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QString text = QString::fromUtf8(f.readAll());
            QVERIFY2(!text.contains("\"--continue\""), qPrintable(f.fileName()));
            QVERIFY2(!text.contains("\"/model"), qPrintable(f.fileName()));
            builders += text.count(QRegularExpression("\"agent\",\\s*\"start\""));
        }
        QCOMPARE(builders, 1);
    }

    // The user's Claude Code settings (their default model) are left alone by
    // starting fresh and by asking master for agents, Fable included.
    void startingAgentsLeavesClaudeSettingsAlone()
    {
        QTemporaryDir dir;
        const QByteArray settings = "{\n  \"model\": \"opus[1m]\",\n  \"theme\": \"dark\"\n}\n";
        write(dir.filePath("settings-claude.json"), settings);
        write(dir.filePath("closed.json"), R"([{"agent":"alpha","label":"alpha","kind":"claude","cwd":"/work/x",
            "session_id":"sid-1","closed_at":"2026-01-02T10:00:00+01:00"}])");
        BackendConfig config{dir.path(), "test-pane", fakeSessionHerdr(dir.path()), dir.filePath("no.sock"),
                             "wl-paste", dir.filePath("sessions")};
        config.claudeSettings = dir.filePath("settings-claude.json");
        Backend backend(config);
        backend.start();
        QSignalSpy resumed(backend.sessions(), &Sessions::startedFresh);
        QVERIFY(backend.startFreshSession("sid-1"));
        QTRY_COMPARE(resumed.size(), 1);
        QVERIFY(callLines(dir.path()).contains("agent|start|alpha|--kind|claude|--pane|w8:p1|--timeout|120000|--|--model|opus"));
        // The old conversation is still there to resume.
        QCOMPARE(backend.sessions()->entries().size(), 1);

        QVERIFY(!backend.requestNewAgent("x", "", "gpt"));
        QVERIFY(backend.requestNewAgent("x", "", "fable"));
        QVERIFY(backend.requestNewAgent("y", ""));
        QStringList asked;
        for (const auto &line : lines(dir.filePath("outbox.jsonl")))
            if (line["message"].toString().contains("new agent"))
                asked << line["message"].toString();
        QCOMPARE(asked, QStringList({"[dashboard] general: new agent: x in ~ [model: fable, picked by the user]",
                                     "[dashboard] general: new agent: y in ~"}));
        QFile f(dir.filePath("settings-claude.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), settings);
    }

    // New task (fresh session): refused with the reason while the agent works
    // or holds a lock.
    void freshSessionIsRefusedWhileBusy()
    {
        QTemporaryDir dir;
        auto topology = [&](const QString &status) {
            write(dir.filePath("topology.json"), QJsonDocument(QJsonObject{
                {"workspaces", QJsonArray{QJsonObject{{"workspace_id", "w1"}, {"label", "web"}}}},
                {"panes", QJsonArray{QJsonObject{{"pane_id", "w1:p1"}, {"workspace_id", "w1"}, {"cwd", "/"}, {"agent", "claude"}, {"agent_status", status}}}},
                {"agents", QJsonArray{QJsonObject{{"name", "web"}, {"pane_id", "w1:p1"}, {"agent_status", status}}}}}).toJson());
        };
        topology("working");
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("herdr.sock")));
        BackendConfig config{dir.path(), "test-pane", fakeTopologyHerdr(dir.path()), dir.filePath("herdr.sock")};
        config.claudeSessions = dir.filePath("claude-sessions");
        config.claudeProjects = dir.filePath("projects");
        {
            Backend backend(config);
            QVERIFY(backend.freshSessionBlocker("web").contains("herdr"));
            backend.start();
            QTRY_VERIFY(backend.herdrAvailable());
            QTRY_VERIFY(backend.freshSessionBlocker("web").contains("working"));
            QVERIFY(!backend.requestFreshSession("web", "next thing"));
            QVERIFY(!backend.freshSessionBlocker("master").isEmpty());
        }
        topology("idle");
        write(dir.filePath("locks.json"), QString(R"([{"id":"s","owner":"web","what":"staging deploy","until":"%1"}])")
                                              .arg(QDateTime::currentDateTime().addSecs(600).toString(Qt::ISODate)).toUtf8());
        {
            Backend backend(config);
            backend.start();
            QTRY_VERIFY(backend.herdrAvailable());
            QTRY_VERIFY(backend.freshSessionBlocker("web").contains("staging deploy"));
            QVERIFY(!backend.requestFreshSession("web", "next thing"));
            QFile::remove(dir.filePath("locks.json"));
            backend.locks()->reload();
            QTRY_COMPARE(backend.freshSessionBlocker("web"), QString());
            QVERIFY(backend.requestFreshSession("web", "next\nthing"));
        }
        const auto out = lines(dir.filePath("outbox.jsonl"));
        QCOMPARE(out.size(), 1);
        QCOMPARE(out[0]["message"].toString(),
                 QString("[dashboard] card=web action=fresh_session model=opus picked=role task=\"next thing\""));
    }

    // v0.20: the statusLine edit keeps everything else in settings.json,
    // byte for byte, and undoing it gives the same file back.
    void weeklyStatusLineEdit()
    {
        const QByteArray settings =
            "{\n  \"permissions\": {\n    \"allow\": [\"Bash(ls)\"]\n  },\n  \"model\": \"opus\",\n"
            "  \"odd\": \"} \\\"statusLine\\\": {\",\n  \"n\": [1, {\"a\": null}]\n}\n";
        const QByteArray value = Weekly::statusLineValue("/home/u/.local/bin/herdr-master", "/home/u/state", {});
        QVERIFY(value.contains("--statusline"));
        QByteArray previous = "junk";
        QString why;
        const QByteArray on = Weekly::installStatusLine(settings, value, &previous, &why);
        QVERIFY2(!on.isEmpty(), qPrintable(why));
        QVERIFY(previous.isEmpty());
        const QJsonObject o = QJsonDocument::fromJson(on).object();
        QCOMPARE(o["statusLine"].toObject()["type"].toString(), QString("command"));
        QCOMPARE(o["statusLine"].toObject()["command"].toString(),
                 QString("'/home/u/.local/bin/herdr-master' --statusline '/home/u/state'"));
        QCOMPARE(o["odd"].toString(), QString("} \"statusLine\": {"));
        bool gone = true;
        QCOMPARE(Weekly::uninstallStatusLine(on, value, {}, &why, &gone), settings);
        QVERIFY(!gone);

        // A status line of the user's own: kept (padding too), put back exactly.
        const QByteArray mine =
            "{\n  \"statusLine\": {\n    \"type\": \"command\",\n    \"command\": \"~/bin/line.sh\",\n    \"padding\": 2\n  },\n"
            "  \"theme\": \"dark\"\n}\n";
        QByteArray prev;
        QVERIFY(!Weekly::installStatusLine(mine, "null", &prev, &why).isEmpty());
        const QByteArray chained = Weekly::statusLineValue("/b/herdr-master", "/s", prev);
        QCOMPARE(QJsonDocument::fromJson(chained).object()["padding"].toInt(), 2);
        const QByteArray on2 = Weekly::installStatusLine(mine, chained, &prev, &why);
        QVERIFY(!on2.isEmpty());
        QCOMPARE(QJsonDocument::fromJson(prev).object()["command"].toString(), QString("~/bin/line.sh"));
        QCOMPARE(QJsonDocument::fromJson(on2).object()["theme"].toString(), QString("dark"));
        QCOMPARE(Weekly::uninstallStatusLine(on2, chained, prev, &why, &gone), mine);

        // Empty file, empty object: the key alone; off leaves "{}".
        for (const QByteArray &empty : {QByteArray(), QByteArray("{}"), QByteArray("  {\n}\n")}) {
            const QByteArray first = Weekly::installStatusLine(empty, value, &prev, &why);
            QVERIFY2(!first.isEmpty(), qPrintable(why));
            QCOMPARE(QJsonDocument::fromJson(first).object().keys(), QStringList{"statusLine"});
            const QByteArray off = Weekly::uninstallStatusLine(first, value, {}, &why, &gone);
            QVERIFY(QJsonDocument::fromJson(off).isObject());
            QVERIFY(QJsonDocument::fromJson(off).object().isEmpty());
        }
        // Ours as the last member (moved there by someone): removed cleanly.
        const QByteArray last = "{\"a\": 1, \"statusLine\": " + value + "}";
        QCOMPARE(QJsonDocument::fromJson(Weekly::uninstallStatusLine(last, value, {}, &why, &gone)).object(),
                 QJsonObject({{"a", 1}}));

        // Claude Code saved it in its own layout: still ours, undone.
        QJsonObject pretty = QJsonDocument::fromJson(on).object();
        const QByteArray reformatted = QJsonDocument(pretty).toJson(QJsonDocument::Indented);
        QJsonObject without = pretty;
        without.remove("statusLine");
        QCOMPARE(QJsonDocument::fromJson(Weekly::uninstallStatusLine(reformatted, value, {}, &why, &gone)).object(), without);
        // Changed since: left alone, and said why.
        const QByteArray changed = Weekly::installStatusLine(settings, "{\"type\":\"command\",\"command\":\"x\"}", &prev, &why);
        QVERIFY(Weekly::uninstallStatusLine(changed, value, {}, &why, &gone).isEmpty());
        QVERIFY(!gone);
        QVERIFY(why.contains("changed"));
        // Already gone: nothing to do.
        QVERIFY(Weekly::uninstallStatusLine(settings, value, {}, &why, &gone).isEmpty());
        QVERIFY(gone);
        // Not something to edit: refused.
        why.clear();
        QVERIFY(Weekly::installStatusLine("{\"a\": ", value, &prev, &why).isEmpty());
        QVERIFY(!why.isEmpty());
        why.clear();
        QVERIFY(Weekly::installStatusLine("[1, 2]", value, &prev, &why).isEmpty());
        QVERIFY(!why.isEmpty());
        why.clear();
        QVERIFY(Weekly::installStatusLine("{\"statusLine\": 1, \"statusLine\": 2}", value, &prev, &why).isEmpty());
        QVERIFY(why.contains("twice"));
        // A quote in a path is quoted for the shell.
        QCOMPARE(QJsonDocument::fromJson(Weekly::statusLineValue("/o'b/h", "/s", {})).object()["command"].toString(),
                 QString("'/o'\\''b/h' --statusline '/s'"));
    }

    // v0.20: the recorder keeps new readings, skips repeats for ten minutes,
    // runs the user's own status line, and says when it can't write.
    void weeklyRecorder()
    {
        QTemporaryDir tmp;
        const QString state = tmp.path();
        auto json = [](double pct, qint64 reset) {
            return QJsonDocument(QJsonObject{{"session_id", "s"},
                                             {"rate_limits", QJsonObject{{"seven_day", QJsonObject{{"used_percentage", pct}, {"resets_at", reset}}}}}})
                .toJson(QJsonDocument::Compact);
        };
        auto lines = [&] {
            QFile f(state + "/weekly/readings.jsonl");
            if (!f.open(QIODevice::ReadOnly))
                return QList<QByteArray>();
            return f.readAll().trimmed().split('\n');
        };
        QCOMPARE(Weekly::record(json(10, 5000), state, 1000), QByteArray());
        QCOMPARE(lines().size(), 1);
        Weekly::record(json(10, 5000), state, 1100);  // same: skipped
        QCOMPARE(lines().size(), 1);
        Weekly::record(json(10.5, 5000), state, 1200);  // new figure
        Weekly::record(json(10.5, 5000), state, 1200 + 600);  // ten minutes on
        Weekly::record(json(10.5, 9000), state, 1900);  // a new window
        QCOMPARE(lines().size(), 4);
        QCOMPARE(QJsonDocument::fromJson(lines().last()).object()["reset"].toInteger(), 9000);
        // Idle sessions redraw with older figures: lower ones, or last
        // window's, aren't kept.
        Weekly::record(json(9, 9000), state, 2000);
        Weekly::record(json(30, 5000), state, 2001);
        QCOMPARE(lines().size(), 4);
        // Without rate limits (API key, first turn): nothing recorded.
        Weekly::record("{\"session_id\":\"s\"}", state, 3000);
        Weekly::record("not json", state, 3001);
        QCOMPARE(lines().size(), 4);

        // The user's own status line gets the same input; its output is printed.
        const QString script = state + "/line.sh";
        QFile s(script);
        QVERIFY(s.open(QIODevice::WriteOnly));
        s.write("#!/bin/sh\nprintf 'mine:'; cat | wc -c\n");
        s.close();
        s.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QFile st(state + "/weekly/statusline.json");
        QVERIFY(st.open(QIODevice::WriteOnly));
        st.write(QJsonDocument(QJsonObject{{"installed", "x"},
                                           {"previous", QString("{\"type\":\"command\",\"command\":\"%1\"}").arg(script)}})
                     .toJson());
        st.close();
        const QByteArray input = json(11, 9000);
        QCOMPARE(Weekly::record(input, state, 4000).trimmed(), "mine:" + QByteArray::number(input.size()));

        // Can't write: the error is kept for the app, then cleared by a good run.
        QFile::remove(state + "/weekly/readings.jsonl");
        QVERIFY(QDir().mkpath(state + "/weekly/readings.jsonl"));
        Weekly::record(json(12, 9000), state, 5000);
        QFile e(state + "/weekly/recorder-error.txt");
        QVERIFY(e.open(QIODevice::ReadOnly));
        QVERIFY(e.readAll().contains("can't write"));
        e.close();
        QDir(state + "/weekly/readings.jsonl").removeRecursively();
        Weekly::record(json(12, 9000), state, 5100);
        QVERIFY(!QFile::exists(state + "/weekly/recorder-error.txt"));
    }

    // v0.20: calibration pairs readings that rose >= 2 points within a
    // window and takes a high percentile of local-use-per-point.
    void weeklyCalibrate()
    {
        const qint64 now = 100 * 86400;
        // This PC uses 1.0 per hour, all the time.
        auto local = [](qint64 a, qint64 b) { return (b - a) / 3600.0; };
        QList<Weekly::Reading> r;
        // Too few pairs: no estimate, but they're counted.
        r << Weekly::Reading{now - 10 * 3600, 10, 1} << Weekly::Reading{now - 8 * 3600, 12, 1};
        Weekly::Calibration c = Weekly::calibrate(r, local, now);
        QCOMPARE(c.pairs, 1);
        QCOMPARE(c.perPercent, 0.0);
        QCOMPARE(c.low, 1.0);  // 2 hours of use over 2 points

        // Six pairs where this PC alone drove the rise (1.0 per point) and
        // four where another laptop doubled or quadrupled it.
        r.clear();
        qint64 t = now - 20 * 86400;
        double pct = 0;
        for (int k = 0; k < 10; ++k) {
            r << Weekly::Reading{t, pct, 7};
            const double rise = k < 6 ? 4 : (k < 8 ? 8 : 16);
            t += 4 * 3600;
            pct += rise;
        }
        r << Weekly::Reading{t, pct, 7};
        std::reverse(r.begin(), r.end());  // any order
        c = Weekly::calibrate(r, local, now);
        QCOMPARE(c.pairs, 10);
        QCOMPARE(c.perPercent, 1.0);
        QCOMPARE(c.low, 0.25);
        QCOMPARE(c.high, 1.0);
        QCOMPARE(c.nearTop, 6);

        // Not paired: across a reset, after the figure fell, over 12 hours
        // apart, or older than four weeks.
        const qint64 A = 1000000, B = 2000000;  // two weekly windows
        auto pairs = [&](QList<Weekly::Reading> list) { return Weekly::calibrate(list, local, now).pairs; };
        QCOMPARE(pairs({{now - 30 * 86400, 0, A}, {now - 30 * 86400 + 3600, 5, A}}), 0);  // older than four weeks
        QCOMPARE(pairs({{now - 9000, 50, A}, {now - 8000, 60, B}}), 0);                    // across a reset
        QCOMPARE(pairs({{now - 9000, 10, A}, {now - 8000, 1, A}, {now - 7000, 2, A}}), 0);  // fell, then too little
        QCOMPARE(pairs({{now - 14 * 3600, 3, A}, {now - 3600, 9, A}}), 0);                  // over 12 hours apart
        QCOMPARE(pairs({{now - 9000, 10, A}, {now - 8000, 11.5, A}}), 0);                   // under 2 points
        QCOMPARE(pairs({{now - 9000, 10, A}, {now - 8000, 12, A}}), 1);                     // just enough
        QCOMPARE(pairs({{now + 60, 10, A}, {now + 120, 12, A}}), 0);                        // in the future
        // Stale figures from idle sessions, interleaved with fresh ones,
        // make no pairs of their own (as seen live: 49, 58, 68, 67, 58…).
        {
            QList<Weekly::Reading> mixed;
            for (int k = 0; k < 6; ++k)
                mixed << Weekly::Reading{now - 9000 + k, double(k % 2 ? 58 : 68), A} << Weekly::Reading{now - 9000 + k, 49, A};
            QCOMPARE(pairs(mixed), 0);
            mixed << Weekly::Reading{now - 3600, 70, A} << Weekly::Reading{now - 3500, 69, A}  // 69: stale
                  << Weekly::Reading{now - 3000, 60, A - 7 * 86400};                          // last window's
            QCOMPARE(pairs(mixed), 1);  // 68 → 70
        }
        // The anchor slides while the figure stands still: a long idle
        // stretch before a rise doesn't count against the pair.
        r.clear();
        r << Weekly::Reading{now - 20 * 3600, 5, 1} << Weekly::Reading{now - 3 * 3600, 5, 1}
          << Weekly::Reading{now - 1 * 3600, 7, 1};
        c = Weekly::calibrate(r, local, now);
        QCOMPARE(c.pairs, 1);
        QCOMPARE(c.low, 1.0);
    }

    // v0.20: the switch end to end, with fake settings, transcripts and
    // readings: on, "calibrating…", then today's share; off restores.
    // Look for updates (v0.21) against a fake release feed: every outcome.
    Releases::Config releaseConfig(const FakeReleaseFeed &feed, const QString &current, const QString &state)
    {
        Releases::Config c;
        c.current = current;
        c.apiUrl = feed.url("/repos/x/y/releases/latest");
        c.downloadPrefix = feed.url("/download/");
        c.stateDir = state;
        c.cacheDir = state + "/cache";
        c.firstCheckDelayMs = 3600 * 1000;  // no quiet check unless a test wants one
        return c;
    }

    void releasesCompareVersions()
    {
        bool ok = false;
        QCOMPARE(Releases::compareVersions("0.20.1", "v0.21.0", &ok), -1);
        QVERIFY(ok);
        QCOMPARE(Releases::compareVersions("0.21.0", "0.21.0"), 0);
        QCOMPARE(Releases::compareVersions("0.21.0", "0.20.10"), 1);
        QCOMPARE(Releases::compareVersions("0.9.0", "0.10.0"), -1);  // numbers, not text
        Releases::compareVersions("0.21", "0.21.0", &ok);
        QVERIFY(!ok);
        Releases::compareVersions("0.21.0-beta", "0.21.0", &ok);
        QVERIFY(!ok);
    }

    void releasesCheckOutcomes()
    {
        QTemporaryDir dir;
        FakeReleaseFeed feed;
        const QString api = "/repos/x/y/releases/latest";

        // Update available, with its notes.
        feed.responses[api] = feed.release("v0.22.0", "Faster cards.\nFixes the phone page.", feed.url("/download/"));
        {
            Releases r(releaseConfig(feed, "0.21.0", dir.path()));
            QCOMPARE(r.state(), QString());
            r.check();
            QCOMPARE(r.state(), QString("checking"));
            QTRY_COMPARE(r.state(), QString("available"));
            QVERIFY(r.available());
            QCOMPARE(r.latest(), QString("0.22.0"));
            QCOMPARE(r.notes(), QString("Faster cards.\nFixes the phone page."));
            QVERIFY2(r.message().contains("Update available: 0.22.0"), qPrintable(r.message()));
            QVERIFY(r.checkedAt() > 0);
            // Nothing about the user: the app's name and version only.
            QCOMPARE(feed.asked.last(), api + " herdr-master/0.21.0");
        }
        // Remembered across a restart, and compared with the build that runs then.
        {
            Releases same(releaseConfig(feed, "0.21.0", dir.path()));
            QCOMPARE(same.state(), QString("available"));
            QCOMPARE(same.notes(), QString("Faster cards.\nFixes the phone page."));
            Releases updated(releaseConfig(feed, "0.22.0", dir.path()));
            QCOMPARE(updated.state(), QString("current"));
            QVERIFY(!updated.available());
        }
        // Up to date.
        feed.responses[api] = feed.release("v0.21.0", "Same.", feed.url("/download/"));
        {
            Releases r(releaseConfig(feed, "0.21.0", dir.path()));
            r.check();
            QTRY_COMPARE(r.state(), QString("current"));
            QVERIFY(!r.available());
            QVERIFY2(r.message().startsWith("Up to date"), qPrintable(r.message()));
            QCOMPARE(r.update(), QString("There's no update to install: look for updates first."));
        }
        // This build is newer than the release: never a downgrade.
        feed.responses[api] = feed.release("v0.20.1", "Old.", feed.url("/download/"));
        {
            Releases r(releaseConfig(feed, "0.21.0", dir.path()));
            r.check();
            QTRY_COMPARE(r.state(), QString("ahead"));
            QVERIFY(!r.available());
            QVERIFY2(r.message().contains("Up to date (this build, 0.21.0, is newer than the release, 0.20.1)"), qPrintable(r.message()));
            QVERIFY(!r.update().isEmpty());
            QCOMPARE(r.updateState(), QString());
        }
        // A renamed repo: GitHub redirects, on its own host.
        feed.responses["/repos/x/old/releases/latest"] = "HTTP/1.1 301 Moved\r\nLocation: " + feed.url(api).toUtf8() + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        {
            Releases::Config moved = releaseConfig(feed, "0.21.0", dir.path());
            moved.apiUrl = feed.url("/repos/x/old/releases/latest");
            Releases r(moved);
            r.check();
            QTRY_COMPARE(r.state(), QString("ahead"));
        }
        // Rate-limited, said plainly.
        feed.responses[api] = "HTTP/1.1 403 rate limit exceeded\r\nx-ratelimit-remaining: 0\r\nx-ratelimit-reset: 1999999999\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}";
        {
            Releases r(releaseConfig(feed, "0.21.0", dir.path()));
            r.check();
            QTRY_COMPARE(r.state(), QString("error"));
            QVERIFY2(r.message().contains("limit for checks without an account"), qPrintable(r.message()));
        }
        // No release yet.
        feed.responses.remove(api);
        {
            Releases r(releaseConfig(feed, "0.21.0", dir.path()));
            r.check();
            QTRY_COMPARE(r.state(), QString("error"));
            QVERIFY2(r.message().contains("No release"), qPrintable(r.message()));
        }
        // A tag it doesn't understand.
        feed.responses[api] = feed.release("vnext", "", feed.url("/download/"));
        {
            Releases r(releaseConfig(feed, "0.21.0", dir.path()));
            r.check();
            QTRY_COMPARE(r.state(), QString("error"));
            QVERIFY2(r.message().contains("didn't name a version"), qPrintable(r.message()));
        }
    }

    void releasesOffline()
    {
        QTemporaryDir dir;
        FakeReleaseFeed feed;
        feed.responses["/repos/x/y/releases/latest"] = feed.release("v0.22.0", "New.", feed.url("/download/"));
        {
            Releases r(releaseConfig(feed, "0.21.0", dir.path()));
            r.check();
            QTRY_COMPARE(r.state(), QString("available"));
        }
        const quint16 port = feed.server.serverPort();
        feed.server.close();  // nothing answers any more
        Releases::Config c = releaseConfig(feed, "0.21.0", dir.path());
        c.apiUrl = QString("http://127.0.0.1:%1/repos/x/y/releases/latest").arg(port);
        {
            // Asked by the user: the error, plainly.
            Releases r(c);
            r.check();
            QTRY_COMPARE(r.state(), QString("error"));
            QVERIFY2(r.message().contains("Couldn't reach GitHub"), qPrintable(r.message()));
            QVERIFY2(r.message().contains("offline"), qPrintable(r.message()));
        }
        {
            // The quiet daily check failing keeps the update found before.
            c.firstCheckDelayMs = 0;
            c.dailyMs = 0;
            Releases r(c);
            QCOMPARE(r.state(), QString("available"));
            QVERIFY(r.available());  // a quiet check shows nothing while it asks
            QTRY_VERIFY(r.message().contains("The last daily check failed"));
            QCOMPARE(r.state(), QString("available"));
            QVERIFY(r.available());
            // Failing again doesn't add to the message.
            const QString once = r.message();
            QMetaObject::invokeMethod(&r, "quietCheck");  // as the hourly timer does
            QTest::qWait(500);
            QCOMPARE(r.message(), once);
            QCOMPARE(r.message().count("The last daily check failed"), 1);
        }
        {
            // A clock that was wrong (a time in the future) doesn't stop the daily check.
            QFile f(dir.path() + "/update-check.json");
            QVERIFY(f.open(QIODevice::ReadOnly));
            QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
            f.close();
            o["checkedAt"] = QDateTime::currentMSecsSinceEpoch() + 365LL * 24 * 3600 * 1000;
            write(dir.path() + "/update-check.json", QJsonDocument(o).toJson());
            Releases r(c);
            QVERIFY(r.checkedAt() <= QDateTime::currentMSecsSinceEpoch());
            write(dir.path() + "/update-check.json", "{broken");
            Releases broken(c);
            QVERIFY2(broken.message().contains("couldn't be read"), qPrintable(broken.message()));
            QCOMPARE(broken.state(), QString());
        }
        {
            // Checks off (as in the self-test): says so, asks nothing.
            Releases::Config off = c;
            off.apiUrl.clear();
            Releases r(off);
            QVERIFY(!r.enabled());
            r.check();
            QCOMPARE(r.state(), QString("error"));
        }
    }

    void releasesUpdateRunsTheInstallerInATerminal()
    {
        QTemporaryDir dir;
        FakeReleaseFeed feed;
        const QString api = "/repos/x/y/releases/latest";
        const QByteArray pkgBytes = "not really a package";
        const QString pkg = "herdr-master-0.22.0-1-x86_64.pkg.tar.zst";
        const QByteArray sum = QCryptographicHash::hash(pkgBytes, QCryptographicHash::Sha256).toHex() + "  " + pkg.toUtf8() + "\n";
        feed.responses[api] = feed.release("v0.22.0", "New.", feed.url("/download/"));
        feed.responses["/download/" + pkg] = FakeReleaseFeed::ok(pkgBytes);
        feed.responses["/download/" + pkg + ".sha256"] = FakeReleaseFeed::ok(sum);
        // The fake installer records that it ran, and where.
        feed.responses["/download/install.sh"] = FakeReleaseFeed::ok("pwd > ran-here\nexit 0\n");
        // The fake terminal runs the command it's given, with no keyboard.
        const QString terminal = dir.path() + "/terminal";
        {
            QFile t(terminal);
            QVERIFY(t.open(QIODevice::WriteOnly));
            t.write("#!/bin/bash\necho \"$@\" > \"$(dirname \"$0\")/terminal-args\"\n\"$@\" </dev/null >/dev/null 2>&1\n");
            t.close();
            QVERIFY(t.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        }
        Releases::Config c = releaseConfig(feed, "0.21.0", dir.path());
        c.terminal = terminal;
        // The package's binary (a fake: it records how it was started).
        c.installed = dir.path() + "/installed";
        c.running = dir.path() + "/running";
        write(c.installed, QString("#!/bin/sh\n[ \"$1\" = --version ] && { cat '%1/installed-version'; exit 0; }\n"
                                   "echo \"$1\" >> '%1/installed-calls'\n").arg(dir.path()).toUtf8());
        write(dir.path() + "/installed-version", "herdr-master 0.22.0\n");
        QFile::setPermissions(c.installed, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(c.running, "");
        {
            Releases::Config same = c;
            same.running = same.installed;
            QCOMPARE(Releases(same).elsewhere(), QString());
        }
        {
            Releases r(c);
            QCOMPARE(r.update(), QString("There's no update to install: look for updates first."));
            r.check();
            QTRY_COMPARE(r.state(), QString("available"));
            QCOMPARE(r.update(), QString());
            QCOMPARE(r.updateState(), QString("downloading"));
            QCOMPARE(r.update(), QString("An update is already running."));
            QTRY_COMPARE_WITH_TIMEOUT(r.updateState(), QString("installed"), 10000);
            QVERIFY2(r.updateMessage().contains("0.22.0 is installed"), qPrintable(r.updateMessage()));
            const QStringList dirs = QDir(dir.path() + "/cache").entryList({"update-0.22.0-*"}, QDir::Dirs);
            QCOMPARE(dirs.size(), 1);
            const QString updateDir = dir.path() + "/cache/" + dirs.first();
            QVERIFY(QFile::exists(updateDir + "/ran-here"));
            QCOMPARE(QFileInfo(updateDir).permissions() & (QFile::ReadOther | QFile::ReadGroup), QFile::Permissions());
            QFile args(dir.path() + "/terminal-args");
            QVERIFY(args.open(QIODevice::ReadOnly));
            QCOMPARE(args.readAll().trimmed(), ("bash " + updateDir + "/run-update.sh").toUtf8());
            // Restart: the installed build's self-test, then it starts and this one quits.
            QSignalSpy quit(&r, &Releases::quitRequested);
            r.restart();
            QVERIFY(r.restarting());
            QTRY_COMPARE(quit.size(), 1);
            QFile calls(dir.path() + "/installed-calls");
            QTRY_VERIFY(calls.exists() && QFileInfo(calls).size() > 20);
            QVERIFY(calls.open(QIODevice::ReadOnly));
            QCOMPARE(QString::fromUtf8(calls.readAll()).trimmed(), QString("--self-test\n--relaunched"));
            // A user build elsewhere is named: the package won't replace it.
            QVERIFY(r.elsewhere().contains(dir.path() + "/running"));
        }
        // The installer failing is said, and nothing is offered to restart.
        feed.responses["/download/install.sh"] = FakeReleaseFeed::ok("exit 3\n");
        {
            Releases r(c);
            r.check();
            QTRY_COMPARE(r.state(), QString("available"));
            QCOMPARE(r.update(), QString());
            QTRY_COMPARE_WITH_TIMEOUT(r.updateState(), QString("failed"), 10000);
            QVERIFY2(r.updateMessage().contains("exit 3"), qPrintable(r.updateMessage()));
            r.restart();
            QVERIFY(!r.restarting());
        }
        // The installer says it worked, but the installed app isn't the new version.
        feed.responses["/download/install.sh"] = FakeReleaseFeed::ok("exit 0\n");
        write(dir.path() + "/installed-version", "herdr-master 0.21.0\n");
        {
            Releases r(c);
            r.check();
            QTRY_COMPARE(r.state(), QString("available"));
            QCOMPARE(r.update(), QString());
            QTRY_COMPARE_WITH_TIMEOUT(r.updateState(), QString("failed"), 10000);
            QVERIFY2(r.updateMessage().contains("is version 0.21.0, not 0.22.0"), qPrintable(r.updateMessage()));
        }
        // The window closed or Ctrl+C: said as such.
        feed.responses["/download/install.sh"] = FakeReleaseFeed::ok("kill -INT $PPID; sleep 1\n");
        {
            Releases r(c);
            r.check();
            QTRY_COMPARE(r.state(), QString("available"));
            QCOMPARE(r.update(), QString());
            QTRY_COMPARE_WITH_TIMEOUT(r.updateState(), QString("failed"), 10000);
            QVERIFY2(r.updateMessage().contains("stopped before it finished"), qPrintable(r.updateMessage()));
        }
        // No terminal opened: Stop waiting gives Update back.
        {
            Releases::Config none = c;
            none.terminal = "/bin/true";
            Releases r(none);
            r.check();
            QTRY_COMPARE(r.state(), QString("available"));
            QCOMPARE(r.update(), QString());
            QTRY_COMPARE(r.updateState(), QString("installing"));
            r.cancelUpdate();
            QCOMPARE(r.updateState(), QString());
            QCOMPARE(r.update(), QString());
        }
        // A file shorter than GitHub says is incomplete.
        feed.responses[api] = feed.release("v0.22.0", "New.", feed.url("/download/"), 999);
        {
            Releases r(c);
            r.check();
            QTRY_COMPARE(r.state(), QString("available"));
            QCOMPARE(r.update(), QString());
            QTRY_COMPARE(r.updateState(), QString("failed"));
            QVERIFY2(r.updateMessage().contains("incomplete"), qPrintable(r.updateMessage()));
        }
        feed.responses[api] = feed.release("v0.22.0", "New.", feed.url("/download/"));
        // A damaged download never reaches the terminal.
        QFile::remove(dir.path() + "/terminal-args");
        feed.responses["/download/" + pkg] = FakeReleaseFeed::ok("damaged");
        {
            Releases r(c);
            r.check();
            QTRY_COMPARE(r.state(), QString("available"));
            QCOMPARE(r.update(), QString());
            QTRY_COMPARE(r.updateState(), QString("failed"));
            QVERIFY2(r.updateMessage().contains("doesn't match its checksum"), qPrintable(r.updateMessage()));
            QVERIFY(!QFile::exists(dir.path() + "/terminal-args"));
        }
        // A missing file is a failed download, not an install.
        feed.responses.remove("/download/" + pkg + ".sha256");
        {
            Releases r(c);
            r.check();
            QTRY_COMPARE(r.state(), QString("available"));
            QCOMPARE(r.update(), QString());
            QTRY_COMPARE(r.updateState(), QString("failed"));
            QVERIFY2(r.updateMessage().contains("Downloading " + pkg + ".sha256 failed"), qPrintable(r.updateMessage()));
            QVERIFY(!QFile::exists(dir.path() + "/terminal-args"));
        }
        // Files from anywhere but the project's releases are refused.
        feed.responses[api] = feed.release("v0.22.0", "New.", feed.url("/elsewhere/"));
        {
            Releases r(c);
            r.check();
            QTRY_COMPARE(r.state(), QString("available"));
            QVERIFY(!r.update().isEmpty());
            QCOMPARE(r.updateState(), QString("failed"));
            QVERIFY2(r.updateMessage().contains("outside the project's releases"), qPrintable(r.updateMessage()));
        }
    }

    // The shareable package's privacy check (kit/privacy-scan, run by
    // kit/build-dist): compiled noise that looks like an address passes;
    // real addresses, home paths and private words anywhere don't.
    void privacyScanTellsNoiseFromAddresses()
    {
        const QString script = QDir(QStringLiteral(SRCDIR "/..")).filePath("kit/privacy-scan");
        QVERIFY(QFile::exists(script));
        QTemporaryDir dir;
        write(dir.filePath("private.json"), R"({"words": ["zorblax", "\\bquim\\b"]})");
        auto scan = [&](const QString &privateFile = {}) {
            QProcess p;
            p.start("bash", {script, privateFile.isEmpty() ? dir.filePath("private.json") : privateFile,
                             dir.filePath("pkg"), dir.filePath("src")});
            p.waitForFinished(30000);
            return std::make_pair(p.exitCode(), QString::fromUtf8(p.readAllStandardError()));
        };
        auto reset = [&] {
            QDir(dir.filePath("pkg")).removeRecursively();
            QDir(dir.filePath("src")).removeRecursively();
            for (int i = 0; i < 11; ++i)
                write(dir.filePath(QString("src/View%1.qml").arg(i)), "Item { }\n");
            write(dir.filePath("src/main.cpp"), "int main() { return 0; }\n");
            write(dir.filePath("pkg/usr/share/applications/herdr-master.desktop"), "Exec=herdr-master\nComment=See /home/you\n");
            // A compiled file (made up: a real one, like /usr/bin/true, carries real
            // addresses), with the kind of run that stopped the 0.21.0 build.
            write(dir.filePath("pkg/usr/bin/herdr-master"), QByteArray("\x7f" "ELF\x02\x01\x01", 7) + QByteArray(64, '\0')
                  + QByteArray("\x01\x02Q", 3) + "@c6.EOO" + QByteArray(64, '\0'));
        };
        // Built here, so kit/publish's own scan of the committed files doesn't stop on them.
        const QByteArray address = QByteArray("someone") + "@gm" + "ail.com";
        const QByteArray home = QByteArray("/ho") + "me/alice";
        auto plant = [&](const QString &file, const QByteArray &data) {
            QFile f(dir.filePath(file));
            QVERIFY(f.open(QIODevice::Append));
            f.write(data);
        };

        reset();
        auto [code, err] = scan();
        QVERIFY2(code == 0, qPrintable(err));

        // An address in a resource (compiled into the binary) fails, whatever its case.
        plant("src/View3.qml", "Text { text: \"" + address.toUpper() + "\" }\n");
        std::tie(code, err) = scan();
        QCOMPARE(code, 1);
        QVERIFY2(err.contains("source: View3.qml:" + address.toUpper()), qPrintable(err));
        // In the C++.
        reset();
        plant("src/main.cpp", "// mail " + address + "\n");
        std::tie(code, err) = scan();
        QCOMPARE(code, 1);
        // In the binary's strings.
        reset();
        plant("pkg/usr/bin/herdr-master", QByteArray(1, '\0') + "contact " + address + QByteArray(1, '\0'));
        std::tie(code, err) = scan();
        QCOMPARE(code, 1);
        QVERIFY2(err.contains(address), qPrintable(err));
        // Upper case, or run on into more letters: still caught.
        reset();
        plant("pkg/usr/bin/herdr-master", QByteArray(1, '\0') + "Bob" + "@Example.COMX" + QByteArray(1, '\0'));
        std::tie(code, err) = scan();
        QCOMPARE(code, 1);
        // A data file with a NUL (UTF-16, say) gets the full check, single letter and all.
        reset();
        write(dir.filePath("pkg/usr/share/herdr-master/data.bin"), QByteArray("x\0Q", 3) + "@c6.EOO" + QByteArray(1, '\0'));
        std::tie(code, err) = scan();
        QCOMPARE(code, 1);
        // A private word or a home path in the binary's raw bytes, in any case.
        reset();
        plant("pkg/usr/bin/herdr-master", QByteArray("\x01ZorBlax\x02", 9));
        std::tie(code, err) = scan();
        QCOMPARE(code, 1);
        reset();
        plant("pkg/usr/bin/herdr-master", "\x01" + home + "\x02");
        std::tie(code, err) = scan();
        QCOMPARE(code, 1);
        // In a text file of the package: the full check.
        reset();
        plant("pkg/usr/share/applications/herdr-master.desktop", "Comment=Ask x@Example.COM\n");
        std::tie(code, err) = scan();
        QCOMPARE(code, 1);
        // A check that can't run is never a pass.
        reset();
        write(dir.filePath("broken.json"), "{\"words\": []}");
        std::tie(code, err) = scan(dir.filePath("broken.json"));
        QCOMPARE(code, 2);
        QDir(dir.filePath("src")).removeRecursively();
        write(dir.filePath("src/one.qml"), "Item {}\n");
        std::tie(code, err) = scan();
        QCOMPARE(code, 2);
    }

    void weeklyEndToEnd()
    {
        QTemporaryDir tmp;
        const QString state = tmp.path() + "/state", projects = tmp.path() + "/projects",
                      settingsPath = tmp.path() + "/claude/settings.json", binary = tmp.path() + "/bin/herdr-master";
        QDir().mkpath(projects + "/-p/s1/subagents");
        QDir().mkpath(tmp.path() + "/claude");
        QDir().mkpath(tmp.path() + "/bin");
        const QByteArray original = "{\n  \"model\": \"opus\",\n  \"theme\": \"dark\"\n}\n";
        auto write = [](const QString &path, const QByteArray &data) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(data);
        };
        write(settingsPath, original);
        const QDateTime noon(QDate(2026, 12, 10), QTime(12, 0));
        const qint64 now = noon.toSecsSinceEpoch();
        // Opus 5.5 input is $4 per million: 250k input tokens = 1.0.
        auto call = [](const QString &id, qint64 t, const char *model = "claude-opus-5-5") {
            return QJsonDocument(QJsonObject{{"type", "assistant"}, {"requestId", "r-" + id},
                                             {"timestamp", QDateTime::fromSecsSinceEpoch(t).toUTC().toString(Qt::ISODateWithMs)},
                                             {"message", QJsonObject{{"id", id}, {"model", model},
                                                                     {"usage", QJsonObject{{"input_tokens", 250000}, {"output_tokens", 0}}}}}})
                       .toJson(QJsonDocument::Compact) + "\n";
        };
        QByteArray main, sub;
        // One call an hour from 20 days ago; the same id twice (a block per line).
        for (qint64 t = now - 20 * 86400 + 1800; t < now; t += 3600)
            main += call("m" + QString::number(t), t) + call("m" + QString::number(t), t);
        main += call("synthetic", now - 60, "<synthetic>");
        main += call("unknown", now - 60, "gpt-9");
        main += "{\"type\":\"user\",\"message\":{\"content\":\"\\\"type\\\":\\\"assistant\\\" \\\"usage\\\"\"}}\n";
        // A subagent copy of a call already counted (a fork): once.
        sub += call("m" + QString::number(now - 1800), now - 1800);
        write(projects + "/-p/s1.jsonl", main);
        write(projects + "/-p/s1/subagents/a.jsonl", sub);

        Weekly w(Weekly::Config{state, settingsPath, projects, binary});
        w.setNow(now);
        QCOMPARE(w.state(), QString("off"));
        QCOMPARE(w.label(), QString("weekly %: off"));
        // The installed app must be there for the status line to run it.
        QVERIFY(w.setEnabled(true).contains("Install it first"));
        QVERIFY(!w.enabled());
        write(binary, "#!/bin/sh\n");
        QFile(binary).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QCOMPARE(w.setEnabled(true), QString());
        QVERIFY(w.enabled());
        QFile sf(settingsPath);
        QVERIFY(sf.open(QIODevice::ReadOnly));
        const QJsonObject on = QJsonDocument::fromJson(sf.readAll()).object();
        sf.close();
        QVERIFY(on["statusLine"].toObject()["command"].toString().contains("--statusline '" + state + "'"));
        QCOMPARE(on["theme"].toString(), QString("dark"));
        QCOMPARE(QDir(state + "/weekly").entryList({"claude-settings.*.json"}).size(), 1);
        QTRY_VERIFY(!w.reading());
        QCOMPARE(w.state(), QString("calibrating"));
        QCOMPARE(w.label(), QString("this PC today: calibrating…"));
        QVERIFY(w.details().contains("0 of 5"));
        QVERIFY(w.details().contains("No reading"));
        QVERIFY(w.details().contains("250000 tokens"));  // gpt-9, left out

        // Readings: every 4 hours the account rose 4 points (this PC alone:
        // 4 hours of use = 4.0, so 1.0 per point).
        QByteArray readings;
        double pct = 0;
        for (qint64 t = now - 6 * 86400; t <= now - 86400; t += 4 * 3600, pct += 4)
            readings += QJsonDocument(QJsonObject{{"t", t}, {"pct", pct}, {"reset", now + 86400}}).toJson(QJsonDocument::Compact) + "\n";
        write(state + "/weekly/readings.jsonl", readings);
        w.refresh();
        QTRY_VERIFY(!w.reading());
        QCOMPARE(w.state(), QString("ready"));
        // Today since local midnight: 12 calls (00:30 … 11:30) = 12.0 → 12%.
        QCOMPARE(w.todayPercent(), 12.0);
        QCOMPARE(w.label(), QString("this PC today: ≈ 12% of weekly"));
        QVERIFY(w.details().contains("Account (every laptop)"));
        QVERIFY(w.problem().isEmpty());

        // Someone changed the status line: said, and off leaves it alone.
        QVERIFY(sf.open(QIODevice::ReadOnly));
        QByteArray edited = sf.readAll();
        sf.close();
        const QByteArray mine = edited;
        edited.replace("--statusline", "--statusline --x");
        write(settingsPath, edited);
        w.refresh();
        QTRY_VERIFY(w.problem().contains("no longer runs"));
        // Off still works, and leaves their status line alone.
        QVERIFY(w.setEnabled(false).startsWith("Turned off."));
        QVERIFY(!w.enabled());
        QVERIFY(sf.open(QIODevice::ReadOnly));
        QCOMPARE(sf.readAll(), edited);
        sf.close();
        // Ours again, as a restarted app finds it: off restores the file exactly.
        write(settingsPath, mine);
        QFile::remove(state + "/weekly/statusline.json");
        QJsonObject st{{"installed", QString::fromUtf8(QJsonDocument(on["statusLine"].toObject()).toJson(QJsonDocument::Compact))},
                       {"settings", settingsPath}, {"at", "2026-12-10T00:00:00"}};
        write(state + "/weekly/statusline.json", QJsonDocument(st).toJson());
        Weekly w2(Weekly::Config{state, settingsPath, projects, binary});
        QVERIFY(w2.enabled());
        QTRY_VERIFY(!w2.reading());
        QCOMPARE(w2.setEnabled(false), QString());
        QVERIFY(!w2.enabled());
        QVERIFY(sf.open(QIODevice::ReadOnly));
        QCOMPARE(sf.readAll(), original);
        sf.close();
        QCOMPARE(w2.state(), QString("off"));
        QVERIFY(!QFile::exists(state + "/weekly/statusline.json"));
        // On again in a new app: it starts on.
        QCOMPARE(w.setEnabled(true), QString());
        Weekly again(Weekly::Config{state, settingsPath, projects, binary});
        QVERIFY(again.enabled());
        QTRY_VERIFY(!again.reading() && again.state() != "reading");
    }

    // v0.20, from the reviews: Claude Code's own layout, a recorder left
    // over from before, toggling during a read, backups, a missing app.
    void weeklySafety()
    {
        QTemporaryDir tmp;
        const QString state = tmp.path() + "/state", projects = tmp.path() + "/projects",
                      settingsPath = tmp.path() + "/settings.json", binary = tmp.path() + "/herdr-master";
        QDir().mkpath(projects + "/-p");
        auto write = [](const QString &path, const QByteArray &data) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(data);
        };
        auto read = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        write(binary, "#!/bin/sh\n");
        QFile(binary).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        // Plenty of transcript, so a read takes a moment.
        QByteArray lines;
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        for (int k = 0; k < 20000; ++k)
            lines += QJsonDocument(QJsonObject{{"type", "assistant"}, {"requestId", "r"},
                                               {"timestamp", QDateTime::fromSecsSinceEpoch(now - k * 60).toUTC().toString(Qt::ISODateWithMs)},
                                               {"message", QJsonObject{{"id", QString("m%1").arg(k)}, {"model", "claude-opus-5-5"},
                                                                       {"usage", QJsonObject{{"input_tokens", 1000}}}}}})
                         .toJson(QJsonDocument::Compact) + "\n";
        write(projects + "/-p/s.jsonl", lines);
        const QByteArray original = "{\n  \"theme\": \"dark\"\n}\n";
        write(settingsPath, original);

        Weekly w(Weekly::Config{state, settingsPath, projects, binary});
        // Off and on while the first read runs: no crash, and the state follows.
        QCOMPARE(w.setEnabled(true), QString());
        QVERIFY(w.reading());
        QCOMPARE(w.state(), QString("reading"));
        QCOMPARE(w.setEnabled(false), QString());
        QCOMPARE(w.state(), QString("off"));
        QCOMPARE(w.setEnabled(true), QString());
        QTRY_VERIFY(!w.reading());
        QCOMPARE(w.state(), QString("calibrating"));
        QCOMPARE(read(settingsPath).contains("--statusline"), true);

        // Claude Code saved the file in its own layout: off still restores it.
        QJsonObject o = QJsonDocument::fromJson(read(settingsPath)).object();
        o["model"] = "opus";
        write(settingsPath, QJsonDocument(o).toJson(QJsonDocument::Indented));
        QVERIFY(w.problem().isEmpty() || !w.problem().contains("no longer runs"));
        QCOMPARE(w.setEnabled(false), QString());
        QCOMPARE(QJsonDocument::fromJson(read(settingsPath)).object(), QJsonObject({{"theme", "dark"}, {"model", "opus"}}));

        // Backups: private, at most five, none for an unchanged file.
        for (int k = 0; k < 4; ++k) {
            QCOMPARE(w.setEnabled(true), QString());
            QCOMPARE(w.setEnabled(false), QString());
        }
        const QStringList backups = QDir(state + "/weekly").entryList({"claude-settings.*.json"}, QDir::Files);
        QVERIFY(backups.size() <= 5);
        QVERIFY(!backups.isEmpty());
        QCOMPARE(QFile(state + "/weekly/" + backups.first()).permissions() & (QFile::ReadGroup | QFile::ReadOther), QFile::Permissions());

        // A recorder left over from before (state folder reset): replaced,
        // not chained to itself; and the recorder won't start itself.
        QCOMPARE(w.setEnabled(true), QString());
        const QByteArray withOurs = read(settingsPath);
        QFile::remove(state + "/weekly/statusline.json");
        Weekly fresh(Weekly::Config{state, settingsPath, projects, binary});
        QVERIFY(!fresh.enabled());
        QVERIFY(fresh.problem().contains("still runs"));
        QVERIFY(fresh.setEnabled(true).contains("left over"));
        QVERIFY(fresh.chained().isEmpty());
        QVERIFY(!read(state + "/weekly/statusline.json").contains("previous"));
        qputenv("HERDR_MASTER_IN_STATUSLINE", "1");
        QCOMPARE(Weekly::record("{\"rate_limits\":{\"seven_day\":{\"used_percentage\":5}}}", state, now), QByteArray());
        qunsetenv("HERDR_MASTER_IN_STATUSLINE");
        Q_UNUSED(withOurs);

        // The installed app went away: said.
        QFile::remove(binary);
        fresh.refresh();
        QTRY_VERIFY(fresh.problem().contains("isn't there any more"));
        QTRY_VERIFY(!fresh.reading());

        // A settings file the app created goes again when it's turned off.
        write(binary, "#!/bin/sh\n");
        QFile(binary).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QVERIFY(fresh.setEnabled(false).isEmpty());
        QFile::remove(settingsPath);
        QCOMPARE(fresh.setEnabled(true), QString());
        QVERIFY(QFile::exists(settingsPath));
        QCOMPARE(fresh.setEnabled(false), QString());
        QVERIFY(!QFile::exists(settingsPath));
        // Out of range figures aren't recorded, and are said.
        Weekly::record("{\"rate_limits\":{\"seven_day\":{\"used_percentage\":250}}}", state, now);
        QVERIFY(read(state + "/weekly/recorder-error.txt").contains("doesn't understand"));
        QTRY_VERIFY(!w.reading());
    }

    // v0.20.1: a provisional figure from the first window, the burst when
    // the status line comes on counted once, the account figure at once.
    void weeklyProvisional()
    {
        QTemporaryDir tmp;
        const QString state = tmp.path() + "/state", projects = tmp.path() + "/projects",
                      settingsPath = tmp.path() + "/settings.json", binary = tmp.path() + "/herdr-master";
        QDir().mkpath(projects + "/-p");
        auto write = [](const QString &path, const QByteArray &data) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(data);
        };
        write(binary, "#!/bin/sh\n");
        QFile(binary).setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(settingsPath, "{}\n");
        const qint64 now = QDateTime(QDate(2026, 12, 10), QTime(12, 0)).toSecsSinceEpoch();
        // 1.0 an hour of this PC's use (Opus 5.5 input: 250k tokens = $1).
        QByteArray main;
        for (qint64 t = now - 2 * 86400 + 1800; t < now; t += 3600)
            main += QJsonDocument(QJsonObject{{"type", "assistant"}, {"requestId", "r"},
                                              {"timestamp", QDateTime::fromSecsSinceEpoch(t).toUTC().toString(Qt::ISODateWithMs)},
                                              {"message", QJsonObject{{"id", QString("m%1").arg(t)}, {"model", "claude-opus-5-5"},
                                                                      {"usage", QJsonObject{{"input_tokens", 250000}}}}}})
                        .toJson(QJsonDocument::Compact) + "\n";
        write(projects + "/-p/s.jsonl", main);
        Weekly w(Weekly::Config{state, settingsPath, projects, binary});
        w.setNow(now);
        QCOMPARE(w.setEnabled(true), QString());
        QTRY_VERIFY(!w.reading());
        QCOMPARE(w.state(), QString("calibrating"));
        auto reading = [](qint64 t, double pct, const char *session = "a") {
            return QJsonDocument(QJsonObject{{"t", t}, {"pct", pct}, {"reset", 9000000000LL}, {"session", session}})
                       .toJson(QJsonDocument::Compact) + "\n";
        };
        // Switched on: every session reports at once, stale figures among
        // them (49, 58, 68): one reading, 68, not two "rises".
        const qint64 on = now - 5 * 3600;
        QByteArray r = reading(on, 49, "a") + reading(on, 58, "b") + reading(on + 1, 68, "c") + reading(on + 1, 58, "b");
        write(state + "/weekly/readings.jsonl", r);
        w.refresh();
        QTRY_VERIFY(!w.reading());
        QCOMPARE(w.state(), QString("calibrating"));
        // The account's figure is in the tooltip from the first reading: the highest.
        QVERIFY(w.details().contains("Account (every laptop): 68% of weekly"));
        // One point in 2 hours: a provisional figure, said to be rough.
        r += reading(on + 2 * 3600, 69, "c");
        write(state + "/weekly/readings.jsonl", r);
        w.refresh();
        QTRY_VERIFY(!w.reading());
        QCOMPARE(w.state(), QString("provisional"));
        QVERIFY(w.details().contains("no 2-point rise"));
        // 2 per point; 12 hours today → 6%.
        QCOMPARE(w.todayPercent(), 6.0);
        QCOMPARE(w.label(), QString("this PC today: ≈ 6.0% of weekly (provisional)"));
        // Then 71: one window of 3 points in 4 hours (68 → 71), 1.33 per point → 9%.
        r += reading(on + 4 * 3600, 71, "c");
        write(state + "/weekly/readings.jsonl", r);
        w.refresh();
        QTRY_VERIFY(!w.reading());
        QCOMPARE(w.state(), QString("provisional"));
        QVERIFY(!w.details().contains("no 2-point rise"));
        QCOMPARE(w.todayPercent(), 9.0);
        // A first guess over 100% (this PC did little in the only window)
        // isn't shown: still calibrating, and said why.
        {
            QTemporaryDir t2;
            const QString st2 = t2.path() + "/state";
            Weekly w2(Weekly::Config{st2, t2.path() + "/settings.json", projects, binary});
            w2.setNow(now);
            QCOMPARE(w2.setEnabled(true), QString());
            // 40 points in 2 hours with 2.0 of use here: 0.05 per point → 240% today.
            write(st2 + "/weekly/readings.jsonl", reading(on, 10) + reading(on + 2 * 3600, 50));
            w2.refresh();
            QTRY_VERIFY(!w2.reading());
            QCOMPARE(w2.state(), QString("calibrating"));
            QVERIFY(w2.details().contains("over 100%"));
            // The account line: the latest window's highest, though an idle
            // session's reset time differs by seconds.
            write(st2 + "/weekly/readings.jsonl", reading(on, 10) + reading(on + 2 * 3600, 50)
                      + QJsonDocument(QJsonObject{{"t", on + 2 * 3600 + 5}, {"pct", 12}, {"reset", 9000000003LL}}).toJson(QJsonDocument::Compact) + "\n");
            w2.refresh();
            QTRY_VERIFY(!w2.reading());
            QVERIFY(w2.details().contains("Account (every laptop): 50% of weekly"));
        }
        // Pairs need 5 minutes: a stale 68 just before a fresh 70 isn't a window.
        QCOMPARE(Weekly::calibrate({{now - 3600, 68, 7}, {now - 3600 + 120, 70, 7}}, [](qint64, qint64) { return 1.0; }, now).pairs, 0);
        // The recorder keeps the session id.
        Weekly::record(R"({"session_id":"abc","rate_limits":{"seven_day":{"used_percentage":72,"resets_at":9000000000}}})", state, now);
        QFile f(state + "/weekly/readings.jsonl");
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().trimmed().split('\n').last().contains("\"session\":\"abc\""));
    }

    void answerMessageFormat()
    {
        QCOMPARE(Protocol::answerMessage("gpu", "q-78-47", {"yes"}, "also accept Alice"),
                 QString("[dashboard] card=gpu q=q-78-47 answer=yes text=\"also accept Alice\""));
        QCOMPARE(Protocol::answerMessage("gpu", "q-1", {"a", "b"}, ""),
                 QString("[dashboard] card=gpu q=q-1 answer=a,b"));
        QCOMPARE(Protocol::answerMessage("web", "q-2", {}, "say \"hi\""),
                 QString("[dashboard] card=web q=q-2 answer= text=\"say \\\"hi\\\"\""));
        QCOMPARE(Protocol::answerMessage("gpu", "q-1", {"yes"}, "   "),
                 QString("[dashboard] card=gpu q=q-1 answer=yes"));
    }

    void actionAndGeneralFormat()
    {
        QCOMPARE(Protocol::actionMessage("gpu", "status"), QString("[dashboard] card=gpu action=status"));
        QCOMPARE(Protocol::generalMessage("  new task\nline two \n"),
                 QString("[dashboard] general: new task\nline two"));
    }

    void outboxAppendsBeforeSendingAndMarksDelivered()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("outbox.jsonl");
        Outbox outbox(path, fakeHerdr(dir.path()), "test-pane");
        outbox.load();
        OutboxEntry entry;
        entry.card = "gpu";
        entry.answers << Protocol::Answer{"q-1", {"yes"}, "", {}};
        entry.message = "[dashboard] card=gpu q=q-1 answer=yes";
        const QString id = outbox.enqueue(entry);
        QVERIFY(!id.isEmpty());

        // On disk, undelivered, before the event loop ran the herdr call.
        auto written = lines(path);
        QCOMPARE(written.size(), 1);
        QCOMPARE(written[0]["id"].toString(), id);
        QCOMPARE(written[0]["delivered"].toBool(), false);
        QVERIFY(written[0]["error"].isNull());
        QCOMPARE(written[0]["card"].toString(), QString("gpu"));
        QCOMPARE(written[0]["message"].toString(), QString("[dashboard] card=gpu q=q-1 answer=yes"));

        QTRY_COMPARE(outbox.pendingCount(), 0);
        written = lines(path);
        QCOMPARE(written.size(), 2);
        QCOMPARE(written[1]["id"].toString(), id);
        QCOMPARE(written[1]["delivered"].toBool(), true);
        QCOMPARE(outbox.questionState("gpu", "q-1"), QString("sent"));

        QFile calls(dir.filePath("calls"));
        QVERIFY(calls.open(QIODevice::ReadOnly));
        QCOMPARE(calls.readAll(), QByteArray("agent|prompt|test-pane|[dashboard] card=gpu q=q-1 answer=yes\n"));
    }

    void outboxKeepsFailedLinesAndRetries()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("outbox.jsonl");
        write(dir.filePath("fail"), "");
        Outbox outbox(path, fakeHerdr(dir.path()), "test-pane");
        outbox.setRetryInterval(200);
        outbox.load();
        OutboxEntry entry;
        entry.text = "hello";
        entry.message = "[dashboard] general: hello";
        outbox.enqueue(entry);
        QTRY_COMPARE(outbox.lastError(), QString("blocked"));
        QCOMPARE(outbox.pendingCount(), 1);
        QCOMPARE(lines(path).size(), 1);

        QFile::remove(dir.filePath("fail"));
        QTRY_COMPARE(outbox.pendingCount(), 0);
        QCOMPARE(lines(path).size(), 2);
    }

    // Messages go to the agent they were meant for, and a master that isn't
    // running doesn't hold back the messages for the others.
    void outboxRoutesPerTargetAndOneFailureDoesNotBlockTheRest()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("outbox.jsonl");
        const QString herdr = dir.filePath("herdr");
        write(herdr, QString("#!/bin/sh\n"
                             "if [ \"$3\" = shop ] && [ -e '%1/down' ]; then echo '{\"error\":{\"code\":\"agent_not_found\",\"message\":\"gone\"}}'; exit 1; fi\n"
                             "printf '%s|%s|%s|%s\\n' \"$1\" \"$2\" \"$3\" \"$4\" >> '%1/calls'\n").arg(dir.path()).toUtf8());
        QFile::setPermissions(herdr, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(dir.filePath("down"), "");
        Outbox outbox(path, herdr, "master");
        outbox.setRetryInterval(300);
        outbox.setCardTarget([](const QString &card) { return card == "forge" ? QString("shop") : QString(); });
        outbox.load();
        auto send = [&](const QString &card, const QString &message) {
            OutboxEntry e;
            e.card = card;
            e.message = message;
            return outbox.enqueue(e);
        };
        send("forge", "[dashboard] card=forge action=status");  // shop is down
        send("backend", "[dashboard] card=backend action=status");
        send("forge", "[dashboard] card=forge action=status2");
        QTRY_COMPARE(callLines(dir.path()), QStringList({"agent|prompt|master|[dashboard] card=backend action=status"}));
        QCOMPARE(outbox.pendingCount(), 2);
        QCOMPARE(outbox.lastErrorTarget(), QString("shop"));
        // Back up: in the order they were sent, to shop.
        QFile::remove(dir.filePath("down"));
        QTRY_COMPARE(outbox.pendingCount(), 0);
        QCOMPARE(callLines(dir.path()).mid(1),
                 QStringList({"agent|prompt|shop|[dashboard] card=forge action=status",
                              "agent|prompt|shop|[dashboard] card=forge action=status2"}));
        // The target is in the file, so a restart sends to the same place.
        QCOMPARE(lines(path)[0]["target"].toString(), QString("shop"));
        QCOMPARE(lines(path)[1]["target"].toString(), QString("master"));
    }

    // A project that changed master while a message waited: it goes to the new one.
    void queuedCardMessagesFollowTheProjectsCurrentMaster()
    {
        QTemporaryDir dir;
        const QString herdr = dir.filePath("herdr");
        write(herdr, QString("#!/bin/sh\n"
                             "if [ \"$3\" = old ]; then echo '{\"error\":{\"code\":\"agent_not_found\",\"message\":\"gone\"}}'; exit 1; fi\n"
                             "printf '%s|%s|%s|%s\\n' \"$1\" \"$2\" \"$3\" \"$4\" >> '%1/calls'\n").arg(dir.path()).toUtf8());
        QFile::setPermissions(herdr, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        Outbox outbox(dir.filePath("outbox.jsonl"), herdr, "master");
        outbox.setRetryInterval(200);
        QString master = "old";
        outbox.setCardTarget([&](const QString &) { return master; });
        outbox.load();
        OutboxEntry e;
        e.card = "forge";
        e.message = "[dashboard] card=forge action=status";
        outbox.enqueue(e);
        QTRY_COMPARE(outbox.lastErrorTarget(), QString("old"));
        master = "new";
        QTRY_COMPARE(outbox.pendingCount(), 0);
        QCOMPARE(callLines(dir.path()), QStringList({"agent|prompt|new|[dashboard] card=forge action=status"}));
    }

    // One folder per project: its agents are its master, "agents" and the
    // names under team/. Boards show only theirs, and messages follow.
    void projectBoardsAndRouting()
    {
        QTemporaryDir dir;
        const QString projects = dir.filePath("projects");
        QDir(projects).mkpath("shop/team");
        write(projects + "/shop/project.json", QJsonDocument(QJsonObject{
            {"name", "shop"}, {"order", 2}, {"master", "shop"}, {"agents", QJsonArray{"scribe"}},
            {"gitlab", QJsonObject{{"group", "acme/shop"}, {"url", "https://git.example/acme/shop"}}}}).toJson());
        write(projects + "/shop/team/forge.md", "brief");
        QDir(projects).mkpath("base");
        write(projects + "/base/project.json", R"({"name":"base","order":1,"master":"master"})");
        QDir(dir.path()).mkpath("cards");
        for (const char *agent : {"master", "backend", "shop", "forge", "critic", "scribe"})
            write(dir.filePath(QString("cards/%1.json").arg(agent)), QString(R"({"agent":"%1","state":"needs_you","questions":[{"id":"q1","text":"?"}]})").arg(agent).toUtf8());
        // critic has no brief of its own yet: nobody claims it, so it's base's.
        write(dir.filePath("topology.json"), R"({"workspaces":[],"panes":[],"agents":[]})");
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("herdr.sock")));
        BackendConfig config{dir.path(), "master", fakeTopologyHerdr(dir.path()), dir.filePath("herdr.sock")};
        config.claudeSessions = dir.filePath("claude-sessions");
        config.claudeProjects = dir.filePath("projects-claude");
        config.projectsDir = projects;
        Backend backend(config);
        backend.start();
        QTRY_VERIFY(backend.herdrAvailable());
        QTRY_COMPARE(backend.cards()->rowCount(), 6);
        QCOMPARE(backend.shownProject(), QString("base"));
        const auto links = backend.projects()->list()[1].toMap().value("links").toList();
        QCOMPARE(links.size(), 1);
        QCOMPARE(links[0].toMap().value("text").toString(), QString("GitLab: acme/shop"));
        QCOMPARE(links[0].toMap().value("url").toString(), QString("https://git.example/acme/shop"));

        auto board = [&] {
            QStringList all = backend.needsCards()->agents() + backend.runningCards()->agents()
                              + backend.backgroundCards()->agents() + backend.idleCards()->agents();
            all.sort();
            return all;
        };
        QCOMPARE(board(), QStringList({"backend", "critic", "master"}));
        QCOMPARE(backend.projectOf("forge"), QString("shop"));
        QCOMPARE(backend.projectOf("scribe"), QString("shop"));
        QCOMPARE(backend.projectOf("backend"), QString("base"));
        QVERIFY(backend.isMasterAgent("shop"));
        QVERIFY(!backend.isMasterAgent("forge"));
        QCOMPARE(backend.projectOpen("shop"), 3);
        QCOMPARE(backend.projectOpen("base"), 3);
        QCOMPARE(backend.shownTarget(), QString("master"));

        backend.showProject("shop");
        QCOMPARE(board(), QStringList({"forge", "scribe", "shop"}));
        QCOMPARE(backend.shownTarget(), QString("shop"));
        QVERIFY(backend.sendGeneral("status please"));
        QVERIFY(!backend.dismissCard("shop"));  // a master isn't closed from a card
        backend.showProject("base");
        QVERIFY(backend.sendGeneral("and you?"));
        backend.showProject("nowhere");  // unknown: back to its own
        QCOMPARE(backend.shownProject(), QString("base"));
        const auto out = lines(dir.filePath("outbox.jsonl"));
        QCOMPARE(out.size(), 2);
        QCOMPARE(out[0]["target"].toString(), QString("shop"));
        QCOMPARE(out[1]["target"].toString(), QString("master"));
        QTRY_COMPARE(backend.pendingCount(), 0);
        const QStringList calls = callLines(dir.path());
        QVERIFY(calls.contains("agent|prompt|shop|[dashboard] general: status please"));
        QVERIFY(calls.contains("agent|prompt|master|[dashboard] general: and you?"));
    }

    void outboxReplaysUndeliveredInOrderOnStart()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("outbox.jsonl");
        write(path,
              "{\"id\":\"a\",\"at\":\"x\",\"card\":null,\"q\":null,\"answer\":[],\"text\":\"one\",\"message\":\"[dashboard] general: one\",\"delivered\":false,\"error\":null}\n"
              "{\"id\":\"b\",\"at\":\"x\",\"card\":\"gpu\",\"q\":\"q-1\",\"answer\":[\"no\"],\"text\":\"\",\"message\":\"[dashboard] card=gpu q=q-1 answer=no\",\"delivered\":false,\"error\":null}\n"
              "{\"id\":\"a\",\"delivered\":true,\"at\":\"y\"}\n"
              "{\"id\":\"c\",\"at\":\"x\",\"card\":null,\"q\":null,\"answer\":[],\"text\":\"three\",\"message\":\"[dashboard] general: three\",\"delivered\":false,\"error\":null}\n"
              "not json\n");
        Outbox outbox(path, fakeHerdr(dir.path()), "test-pane");
        outbox.load();
        QCOMPARE(outbox.entries().size(), 3);
        QCOMPARE(outbox.questionState("gpu", "q-1"), QString("pending"));
        QTRY_COMPARE(outbox.pendingCount(), 0);

        QFile calls(dir.filePath("calls"));
        QVERIFY(calls.open(QIODevice::ReadOnly));
        QCOMPARE(calls.readAll(), QByteArray("agent|prompt|test-pane|[dashboard] card=gpu q=q-1 answer=no\n"
                                             "agent|prompt|test-pane|[dashboard] general: three\n"));
    }

    void cardsSortNeedsYouFirstAndSkipMaster()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"), card("alpha", "done", "2026-01-01T10:00:00+01:00"));
        write(dir.filePath("cards/beta.json"), card("beta", "needs_you", "2026-01-01T09:00:00+01:00"));
        write(dir.filePath("cards/gamma.json"), card("gamma", "needs_you", "2026-01-01T11:00:00+01:00"));
        write(dir.filePath("cards/master.json"), card("master", "info", "2026-01-01T11:00:00+01:00"));
        write(dir.filePath("cards/delta.json.tmp"), card("delta", "needs_you", "2026-01-01T11:00:00+01:00"));
        CardModel model(dir.filePath("cards"));
        QCOMPARE(model.rowCount(), 3);
        QCOMPARE(model.data(model.index(0), CardModel::AgentRole).toString(), QString("gamma"));
        QCOMPARE(model.data(model.index(1), CardModel::AgentRole).toString(), QString("beta"));
        QCOMPARE(model.data(model.index(2), CardModel::AgentRole).toString(), QString("alpha"));
        QCOMPARE(model.needsYouCount(), 2);
    }

    void mastersQuestionsGetACardAtTheTop()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/gamma.json"), card("gamma", "needs_you", "2026-01-01T11:00:00+01:00"));
        const QString q = R"([{"id":"q-apply","text":"Apply it?","kind":"single","options":[{"id":"yes","label":"Yes"}]}])";
        write(dir.filePath("cards/master.json"), card("master", "info", "2026-01-01T09:00:00+01:00", q));
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        Backend backend(config);
        CardModel &model = *backend.cards();
        QCOMPARE(model.rowCount(), 2);
        // First, under its own title, and in "needs you" whatever master is doing.
        QCOMPARE(model.data(model.index(0), CardModel::AgentRole).toString(), QString("master"));
        QCOMPARE(model.data(model.index(0), CardModel::LabelRole).toString(), QString("Master's questions"));
        model.setLive({{"master", "working"}, {"gamma", "idle"}}, true);
        QCOMPARE(model.data(model.index(0), CardModel::SectionRole).toString(), QString("needs"));
        // Its answers are the usual lines, for card=master.
        backend.setDraft("master/q-apply#sel", "yes");
        QVERIFY(backend.submitCard("master"));
        const auto out = lines(dir.filePath("outbox.jsonl"));
        QCOMPARE(out.last()["message"].toString(), QString("[dashboard] card=master q=q-apply answer=yes"));
        // Also first in the "Needs you" row the user sees, above a newer card.
        write(dir.filePath("cards/zeta.json"), card("zeta", "needs_you", "2026-01-02T11:00:00+01:00", q));
        QTRY_COMPARE(backend.needsCards()->rowCount(), 2);  // master and zeta (gamma asks nothing)
        QCOMPARE(backend.needsCards()->index(0, 0).data(CardModel::AgentRole).toString(), QString("master"));
        QFile::remove(dir.filePath("cards/zeta.json"));
        QTRY_COMPARE(model.rowCount(), 2);
        // Counted and notified like any card that needs you, whatever state master wrote.
        QCOMPARE(model.data(model.index(0), CardModel::StateRole).toString(), QString("needs_you"));
        QCOMPARE(model.needsYouCount(), 2);
        // Never closed, renamed or tasked from that card.
        QVERIFY(!backend.closeAgent("master"));
        QVERIFY(!backend.renameCard("master", "x"));
        QVERIFY(!backend.sendTask("master", "do it"));
        // Without questions it goes back to being the header only.
        auto replace = [&](const QByteArray &bytes) {
            write(dir.filePath("cards/master.json.tmp"), bytes);
            QFile::remove(dir.filePath("cards/master.json"));
            QFile::rename(dir.filePath("cards/master.json.tmp"), dir.filePath("cards/master.json"));
        };
        replace(card("master", "info", "2026-01-01T09:30:00+01:00"));
        QTRY_COMPARE(model.rowCount(), 1);
        // A bad write after that doesn't bring the answered questions back.
        replace("{ not json");
        QTRY_VERIFY(!model.error().isEmpty());
        QCOMPARE(model.rowCount(), 1);
        // Another file can't speak for master.
        write(dir.filePath("cards/x.json"), card("master", "needs_you", "2026-01-01T12:00:00+01:00", q));
        QTRY_VERIFY(model.error().contains("x.json"));
        QCOMPARE(model.rowCount(), 1);
    }

    void cardsReloadOnAtomicRename()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"), card("alpha", "working", "2026-01-01T10:00:00+01:00"));
        CardModel model(dir.filePath("cards"));
        QCOMPARE(model.data(model.index(0), CardModel::StateRole).toString(), QString("working"));

        write(dir.filePath("cards/alpha.json.tmp"),
              card("alpha", "needs_you", "2026-01-01T10:05:00+01:00",
                   R"([{"id":"q1","text":"?","kind":"single","options":[{"id":"y","label":"Y"}]}])"));
        QVERIFY(QFile::remove(dir.filePath("cards/alpha.json")));
        QVERIFY(QFile::rename(dir.filePath("cards/alpha.json.tmp"), dir.filePath("cards/alpha.json")));
        QTRY_COMPARE(model.data(model.index(0), CardModel::StateRole).toString(), QString("needs_you"));
        QCOMPARE(model.data(model.index(0), CardModel::OpenCountRole).toInt(), 1);

        model.setAnswered({"alpha/q1"});
        QCOMPARE(model.data(model.index(0), CardModel::OpenCountRole).toInt(), 0);

        write(dir.filePath("cards/beta.json"), card("beta", "info", "2026-01-01T10:00:00+01:00"));
        QTRY_COMPARE(model.rowCount(), 2);
    }

    void cardsKeepLastGoodVersionOnBadJson()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"), card("alpha", "working", "2026-01-01T10:00:00+01:00"));
        CardModel model(dir.filePath("cards"));
        write(dir.filePath("cards/alpha.json"), "{ broken");
        QTRY_VERIFY(!model.error().isEmpty());
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.data(model.index(0), CardModel::StateRole).toString(), QString("working"));
    }

    void cardsFolderAppearsLater()
    {
        QTemporaryDir dir;
        CardModel model(dir.filePath("cards"));
        QVERIFY(!model.folderExists());
        QCOMPARE(model.rowCount(), 0);
        QDir(dir.path()).mkpath("cards");
        QTRY_VERIFY(model.folderExists());
        write(dir.filePath("cards/alpha.json"), card("alpha", "working", "2026-01-01T10:00:00+01:00"));
        QTRY_COMPARE(model.rowCount(), 1);
    }

    void liveStatusMarksGoneOnlyWhenHerdrIsKnown()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"), card("alpha", "working", "2026-01-01T10:00:00+01:00"));
        CardModel model(dir.filePath("cards"));
        QCOMPARE(model.data(model.index(0), CardModel::GoneRole).toBool(), false);
        model.setLive({{"beta", "idle"}}, true);
        QCOMPARE(model.data(model.index(0), CardModel::GoneRole).toBool(), true);
        model.setLive({{"alpha", "blocked"}}, true);
        QCOMPARE(model.data(model.index(0), CardModel::LiveStatusRole).toString(), QString("blocked"));
        QCOMPARE(model.data(model.index(0), CardModel::GoneRole).toBool(), false);
    }

    void batchAndImageFormat()
    {
        const QList<Protocol::Answer> answers{
            {"q-78-47", {"yes"}, "also fix row 12", {"/s/attachments/a.png"}},
            {"q-alice", {"no"}, "", {}},
        };
        QCOMPARE(Protocol::batchMessage("gpu", answers),
                 QString("[dashboard] card=gpu q=q-78-47 answer=yes text=\"also fix row 12\"\n"
                         "[dashboard] image=/s/attachments/a.png\n"
                         "[dashboard] card=gpu q=q-alice answer=no"));
        QCOMPARE(Protocol::generalMessage("how can we improve this section?", {"/s/attachments/b.png"}),
                 QString("[dashboard] general: how can we improve this section?\n"
                         "[dashboard] image=/s/attachments/b.png"));
        // A note can't break the batch into extra lines.
        QCOMPARE(Protocol::answerMessage("gpu", "q", {"y"}, "two\nlines"),
                 QString("[dashboard] card=gpu q=q answer=y text=\"two lines\""));
    }

    void submitSendsOneBatchOfAnsweredQuestions()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"),
              card("alpha", "needs_you", "2026-01-01T10:00:00+01:00", R"([
                {"id":"q1","text":"?","kind":"multi","options":[{"id":"a","label":"A"},{"id":"b","label":"B"},{"id":"c","label":"C"}]},
                {"id":"q2","text":"?","kind":"single","options":[{"id":"y","label":"Y"},{"id":"n","label":"N"}]},
                {"id":"q3","text":"?","kind":"text","options":[]}])"));
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        Backend backend(config);
        backend.start();

        QCOMPARE(backend.draftedCount("alpha"), 0);
        QVERIFY(!backend.submitCard("alpha"));
        // Picks in click order; the batch uses the card's option order.
        backend.setDraft("alpha/q1#sel", "c,a");
        backend.setDraft("alpha/q1", "note \"quoted\"");
        backend.setDraft("alpha/q3", "cheapest");
        QCOMPARE(backend.draftedCount("alpha"), 2);
        QVERIFY(backend.submitCard("alpha"));

        const auto written = lines(dir.filePath("outbox.jsonl"));
        QCOMPARE(written.size(), 1);
        const QString message = "[dashboard] card=alpha q=q1 answer=a,c text=\"note \\\"quoted\\\"\"\n"
                                "[dashboard] card=alpha q=q3 answer= text=\"cheapest\"";
        QCOMPARE(written[0]["message"].toString(), message);
        QCOMPARE(written[0]["card"].toString(), QString("alpha"));
        const QJsonArray answers = written[0]["answers"].toArray();
        QCOMPARE(answers.size(), 2);
        QCOMPARE(answers[0].toObject()["q"].toString(), QString("q1"));
        QCOMPARE(answers[0].toObject()["answer"].toArray().size(), 2);
        QCOMPARE(answers[1].toObject()["text"].toString(), QString("cheapest"));

        // Drafts of sent questions are cleared; q2 stays open.
        QCOMPARE(backend.draft("alpha/q1#sel"), QString());
        QCOMPARE(backend.draftedCount("alpha"), 0);
        QCOMPARE(backend.cards()->openTotal(), 1);
        QTRY_COMPARE(backend.questionState("alpha", "q3"), QString("sent"));
        QCOMPARE(backend.questionState("alpha", "q2"), QString());

        // Exactly one herdr call, carrying the whole batch.
        QFile calls(dir.filePath("calls"));
        QVERIFY(calls.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(calls.readAll()), "agent|prompt|test-pane|" + message + "\n");

        // A re-opened question can be answered again in a later batch.
        backend.reopen("alpha", "q1");
        backend.setDraft("alpha/q1#sel", "b");
        backend.setDraft("alpha/q2#sel", "n");
        QVERIFY(backend.submitCard("alpha"));
        QCOMPARE(lines(dir.filePath("outbox.jsonl"))[2]["message"].toString(),
                 QString("[dashboard] card=alpha q=q1 answer=b\n[dashboard] card=alpha q=q2 answer=n"));
    }

    void batchIsKeptAndRetriedWhenDeliveryFails()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"),
              card("alpha", "needs_you", "2026-01-01T10:00:00+01:00",
                   R"([{"id":"q1","text":"?","kind":"single","options":[{"id":"y","label":"Y"}]},
                       {"id":"q2","text":"?","kind":"single","options":[{"id":"y","label":"Y"}]}])"));
        write(dir.filePath("fail"), "");
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        {
            Backend backend(config);
            backend.outbox()->setRetryInterval(150);
            backend.start();
            backend.setDraft("alpha/q1#sel", "y");
            backend.setDraft("alpha/q2#sel", "y");
            QVERIFY(backend.submitCard("alpha"));
            QTRY_COMPARE(backend.deliveryError(), QString("blocked"));
            QCOMPARE(backend.questionState("alpha", "q1"), QString("pending"));
            QCOMPARE(backend.questionState("alpha", "q2"), QString("pending"));
            QTest::qWait(400); // a few retries, all failing
            QCOMPARE(backend.pendingCount(), 1);
        }
        // Closed while undelivered: the next start replays the same batch.
        QFile::remove(dir.filePath("fail"));
        Backend again(config);
        again.start();
        QCOMPARE(again.questionState("alpha", "q1"), QString("pending"));
        QTRY_COMPARE(again.pendingCount(), 0);
        QCOMPARE(again.questionState("alpha", "q2"), QString("sent"));
        QFile calls(dir.filePath("calls"));
        QVERIFY(calls.open(QIODevice::ReadOnly));
        QCOMPARE(calls.readAll().count("agent|prompt"), 1);
    }

    void imagesAreCopiedAndSentAsImageLines()
    {
        QTemporaryDir dir;
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        Backend backend(config);
        backend.start();

        // Dropped file: a copy under attachments/, never the original.
        const QString original = dir.filePath("photo.jpg");
        QImage image(8, 6, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(original, "JPEG"));
        QCOMPARE(backend.attachUrls("general", {QUrl::fromLocalFile(original)}), 1);
        const QStringList attached = backend.images("general");
        QCOMPARE(attached.size(), 1);
        QVERIFY(attached[0].startsWith(dir.path() + "/attachments/"));
        QVERIFY(attached[0].endsWith(".jpg"));
        QVERIFY(QFile::exists(attached[0]));
        QVERIFY(QFileInfo(attached[0]).isAbsolute());

        // Not images: refused with a notice, nothing attached.
        write(dir.filePath("notes.txt"), "hello");
        QSignalSpy notices(&backend, &Backend::notice);
        QCOMPARE(backend.attachUrls("general", {QUrl::fromLocalFile(dir.filePath("notes.txt")),
                                                QUrl("https://example.com/a.png")}), 0);
        QCOMPARE(notices.size(), 1);
        QVERIFY(!backend.attachData("general", "not an image"));

        // Raw PNG bytes (a paste): saved as .png. Removing deletes our copy.
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        QVERIFY(backend.attachData("general", png));
        const QString pasted = backend.images("general").last();
        QVERIFY(pasted.endsWith(".png"));
        backend.removeImage("general", pasted);
        QVERIFY(!QFile::exists(pasted));
        QVERIFY(QFile::exists(original));
        QCOMPARE(backend.images("general"), attached);

        QVERIFY(backend.sendGeneral("look at this"));
        const auto written = lines(dir.filePath("outbox.jsonl"));
        QCOMPARE(written[0]["message"].toString(),
                 "[dashboard] general: look at this\n[dashboard] image=" + attached[0]);
        QCOMPARE(written[0]["images"].toArray().first().toString(), attached[0]);
        QVERIFY(backend.images("general").isEmpty());
        QTRY_COMPARE(backend.pendingCount(), 0);

        // An image alone is a valid message, with an image on a question too.
        QVERIFY(backend.attachData("general", png));
        QVERIFY(backend.sendGeneral(""));
    }

    void newTaskForOneAgentGoesToMasterAsGeneral()
    {
        QTemporaryDir dir;
        Backend backend(BackendConfig{dir.path(), "test-pane", "/bin/false", dir.filePath("no.sock")});
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(Qt::red);
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");

        QVERIFY(!backend.sendTask("gpu", "   "));
        backend.setDraft("task/gpu", "pull Qwen 4 next");
        QVERIFY(backend.attachData("task/gpu", png));
        const QString img = backend.images("task/gpu").first();
        QVERIFY(backend.sendTask("gpu", "  pull Qwen 4 next "));
        auto written = lines(dir.filePath("outbox.jsonl"));
        QCOMPARE(written.last()["message"].toString(),
                 "[dashboard] general: task for gpu: pull Qwen 4 next\n[dashboard] image=" + img);
        QCOMPARE(written.last()["card"].toString(), QString("gpu"));
        // The box empties; other cards' drafts stay.
        QVERIFY(backend.draft("task/gpu").isEmpty());
        QVERIFY(backend.images("task/gpu").isEmpty());

        QCOMPARE(Protocol::taskMessage("logo", "", {"/x.png"}),
                 QString("[dashboard] general: task for logo: (see the images)\n[dashboard] image=/x.png"));
    }

    void pasteReadsQtClipboardThenWlPaste()
    {
        QTemporaryDir dir;
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        write(dir.filePath("clip.png"), png);
        // A wl-paste stand-in that offers one PNG.
        write(dir.filePath("wl-paste"), QString("#!/bin/sh\n"
              "if [ \"$1\" = --list-types ]; then printf 'text/plain\\nimage/png\\n'; exit 0; fi\n"
              "cat '%1'\n").arg(dir.filePath("clip.png")).toUtf8());
        QFile::setPermissions(dir.filePath("wl-paste"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock"),
                             dir.filePath("wl-paste")};
        Backend backend(config);

        // Text on Qt's clipboard: not an image, the box pastes the text.
        QGuiApplication::clipboard()->setText("plain words");
        if (QGuiApplication::clipboard()->text() == "plain words")
            QVERIFY(!backend.pasteImage("alpha/q1"));

        // An image on Qt's clipboard.
        auto *mime = new QMimeData;
        mime->setData("image/png", png);
        QGuiApplication::clipboard()->setMimeData(mime);
        if (QGuiApplication::clipboard()->mimeData()->hasFormat("image/png")) {
            QVERIFY(backend.pasteImage("alpha/q1"));
            QCOMPARE(backend.images("alpha/q1").size(), 1);
        }

        // Nothing Qt can see: wl-paste supplies the image.
        QGuiApplication::clipboard()->clear();
        const int before = backend.images("alpha/q1").size();
        QVERIFY(backend.pasteImage("alpha/q1"));
        QCOMPARE(backend.images("alpha/q1").size(), before + 1);
        QFile saved(backend.images("alpha/q1").last());
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(saved.readAll(), png);
    }

    void backendReopensAndRunsActions()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"),
              card("alpha", "needs_you", "2026-01-01T10:00:00+01:00",
                   R"([{"id":"q1","text":"?","kind":"single","options":[{"id":"a","label":"A"}]}])"));
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        Backend backend(config);
        backend.start();
        backend.setDraft("alpha/q1#sel", "a");
        QVERIFY(backend.submitCard("alpha"));
        QCOMPARE(backend.cards()->openTotal(), 0);
        backend.reopen("alpha", "q1");
        QCOMPARE(backend.questionState("alpha", "q1"), QString());
        QCOMPARE(backend.cards()->openTotal(), 1);

        // Open in herdr is local and never goes through the outbox.
        QVERIFY(backend.runAction("alpha", "open"));
        QVERIFY(backend.runAction("alpha", "status"));
        QTRY_COMPARE(backend.pendingCount(), 0);
        QStringList messages;
        for (const auto &line : lines(dir.filePath("outbox.jsonl")))
            if (line.contains("message"))
                messages << line["message"].toString();
        QCOMPARE(messages, QStringList({"[dashboard] card=alpha q=q1 answer=a", "[dashboard] card=alpha action=status"}));
        auto calls = [&] {
            QFile f(dir.filePath("calls"));
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        QTRY_VERIFY(calls().contains("agent|focus|alpha|"));
        QCOMPARE(calls().count("agent|prompt"), 2);
    }

    void registryRoundTripAndHiddenIfLive()
    {
        QTemporaryDir dir;
        write(dir.filePath("closed.json"), R"([
            {"agent":"alpha","label":"A","topic":"t","headline":"h","kind":"claude","cwd":"/a","session_id":"s1","closed_at":"2026-01-02T10:00:00+01:00"},
            {"agent":"beta","label":"B","topic":"","headline":"","kind":"claude","cwd":"/b","session_id":"s2","closed_at":"2026-01-01T10:00:00+01:00"},
            {"agent":"","session_id":"broken"}])");
        Sessions sessions(dir.filePath("closed.json"), "herdr", dir.path());
        sessions.load();
        QCOMPARE(sessions.entries().size(), 2);
        QCOMPARE(sessions.entries()[0].agent, QString("alpha"));

        // herdr unknown: every entry counts as closed.
        QCOMPARE(sessions.visible().size(), 2);
        // An entry whose agent is live is never listed, and its card shows.
        sessions.setLive({{"alpha", "idle"}, {"master", "working"}}, true);
        QCOMPARE(sessions.visible().size(), 1);
        QCOMPARE(sessions.visible()[0].agent, QString("beta"));
        QCOMPARE(sessions.closedAgents(), QSet<QString>({"beta"}));

        QVERIFY(sessions.save());
        Sessions again(dir.filePath("closed.json"), "herdr", dir.path());
        again.load();
        QCOMPARE(again.entries().size(), 2);
        QCOMPARE(again.entries()[1].sessionId, QString("s2"));
        QCOMPARE(again.entries()[1].cwd, QString("/b"));
    }

    // A card of an agent that isn't running can be put away (section 29).
    void dismissedCardsHideUntilTheAgentRunsAgain()
    {
        QTemporaryDir dir;
        const QVariantMap card{{"label", "Bug"}, {"headline", "h"}};
        QString why;
        {
            Sessions sessions(dir.filePath("closed.json"), "herdr", dir.path());
            sessions.load();
            // herdr unknown: it may be running.
            QVERIFY(!sessions.dismiss("bugfix", card, true, &why));
            sessions.setLive({{"web", "idle"}}, true);
            QVERIFY(!sessions.dismiss("web", card, false, &why));
            QVERIFY(sessions.dismiss("bugfix", card, true, &why));
            QCOMPARE(sessions.closedAgents(), QSet<QString>({"bugfix"}));
            QVERIFY(sessions.entries().isEmpty());  // nothing to resume
        }
        Sessions again(dir.filePath("closed.json"), "herdr", dir.path());
        again.load();
        QCOMPARE(again.dismissed().size(), 1);
        QCOMPARE(again.dismissed()[0].headline, QString("h"));
        QCOMPARE(again.closedAgents(), QSet<QString>({"bugfix"}));  // before herdr answers, too
        again.setLive({}, true);
        bool told = false;
        QVERIFY(again.restore("bugfix", &told, &why));
        QVERIFY(told);
        QVERIFY(again.closedAgents().isEmpty());
        QVERIFY(!again.restore("bugfix", &told, &why));

        // Seen running: the entry goes, so a later stop shows the card again.
        QVERIFY(again.dismiss("bugfix", card, false, &why));
        again.setLive({{"bugfix", "working"}}, true);
        QVERIFY(again.dismissed().isEmpty());
        again.setLive({}, true);
        QVERIFY(again.closedAgents().isEmpty());

        // Master was told: its return is announced, once. A list that can't
        // be rewritten is said, and the stale entry doesn't hide the card.
        QSignalSpy returned(&again, &Sessions::dismissedReturned);
        QSignalSpy notices(&again, &Sessions::notice);
        QVERIFY(again.dismiss("bugfix", card, true, &why));
        QFile saved(dir.filePath("dismissed.json"));
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const QByteArray stale = saved.readAll();
        saved.close();
        write(dir.filePath("dismissed.json"), "{broken");
        again.setLive({{"bugfix", "idle"}}, true);
        QCOMPARE(returned.size(), 1);
        QCOMPARE(notices.size(), 1);
        write(dir.filePath("dismissed.json"), stale);
        again.setLive({}, true);  // stopped again before it could be saved
        QVERIFY(again.closedAgents().isEmpty());
        QCOMPARE(returned.size(), 1);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(saved.readAll()).array().size(), 0);
        saved.close();

        // A file that can't be read is never replaced.
        write(dir.filePath("dismissed.json"), "{broken");
        QVERIFY(!again.dismiss("bugfix", card, false, &why));
        QVERIFY(why.contains("dismissed.json"));
        QFile f(dir.filePath("dismissed.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("{broken"));
    }

    void dismissingTellsMasterOnlyAboutOpenQuestions()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/asking.json"), R"({"agent":"asking","questions":[{"id":"q1","text":"?"}]})");
        write(dir.filePath("cards/quiet.json"), R"({"agent":"quiet"})");
        write(dir.filePath("topology.json"), R"({"workspaces":[],"panes":[],"agents":[]})");
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("herdr.sock")));
        BackendConfig config{dir.path(), "test-pane", fakeTopologyHerdr(dir.path()), dir.filePath("herdr.sock")};
        config.claudeSessions = dir.filePath("claude-sessions");
        config.claudeProjects = dir.filePath("projects");
        Backend backend(config);
        backend.start();
        QTRY_VERIFY(backend.herdrAvailable());
        QTRY_COMPARE(backend.cards()->rowCount(), 2);
        QCOMPARE(backend.openQuestions("asking"), 1);
        QVERIFY(!backend.dismissCard("master"));
        QVERIFY(backend.dismissCard("asking"));
        QVERIFY(backend.dismissCard("quiet"));
        QCOMPARE(backend.cards()->rowCount(), 0);
        QCOMPARE(backend.cards()->openTotal(), 0);
        QCOMPARE(backend.dismissedCards().size(), 2);
        QStringList sent;
        for (const auto &line : lines(dir.filePath("outbox.jsonl")))
            if (line.contains("message"))
                sent << line["message"].toString();
        QCOMPARE(sent, QStringList{"[dashboard] card=asking action=dismissed"});
        QVERIFY(backend.restoreCard("asking"));
        QCOMPARE(backend.cards()->rowCount(), 1);
        QVERIFY(QFile::exists(dir.filePath("cards/quiet.json")));  // history stays
    }

    void projectsAreReadFromTheirFolders()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("zeta");
        QDir(dir.path()).mkpath("alpha");
        QDir(dir.path()).mkpath("broken");
        QDir(dir.path()).mkpath("half");  // no project.json yet: not a project
        write(dir.filePath("zeta/project.json"), QJsonDocument(QJsonObject{
            {"name", "Zeta"}, {"order", 1},
            {"plane", QJsonObject{{"key", "ZZ"}, {"url", "https://plane.example/zz"}}},
            {"forgejo", QJsonObject{{"org", "z"}, {"url", "file:///etc"}}}}).toJson());
        write(dir.filePath("alpha/project.json"), R"({"name":"Alpha","order":2,"master":"al-master"})");
        write(dir.filePath("broken/project.json"), "{");
        Projects projects(dir.path());
        QSignalSpy notices(&projects, &Projects::notice);
        QCOMPARE(projects.list().size(), 2);
        const QVariantMap zeta = projects.list()[0].toMap();
        QCOMPARE(zeta.value("id").toString(), QString("zeta"));
        QCOMPARE(zeta.value("master").toString(), QString("master"));
        QCOMPARE(zeta.value("links").toList().size(), 1);  // only http(s), and said
        QCOMPARE(projects.list()[1].toMap().value("master").toString(), QString("al-master"));
        QTRY_COMPARE(notices.size(), 2);
        const QString said = notices[0][0].toString() + notices[1][0].toString();
        QVERIFY(said.contains("broken") && said.contains("file:///etc"));
        // A change on disk shows without a restart; the same problem isn't said again.
        write(dir.filePath("half/project.json"), R"({"name":"Half","order":3})");
        QTRY_COMPARE(projects.list().size(), 3);
        QTest::qWait(50);
        QCOMPARE(notices.size(), 2);
        QVERIFY(Projects(QString()).list().isEmpty());
    }

    void sessionIdCapture()
    {
        QTemporaryDir dir;
        const QJsonObject info = QJsonDocument::fromJson(R"({"id":"cli:pane:process_info","result":{"process_info":{
            "foreground_processes":[{"name":"bun","pid":11},{"name":"claude","pid":1227636}],"pane_id":"wR:p1"}}})").object();
        QCOMPARE(Sessions::claudePid(info), 1227636);
        QCOMPARE(Sessions::claudePid(QJsonDocument::fromJson(R"({"process_info":{"foreground_processes":[{"name":"zsh","pid":3}]}})").object()), 0);

        write(dir.filePath("1227636.json"), R"({"pid":1227636,"sessionId":"7ecda6c0","cwd":"/home/x","status":"idle"})");
        QString id, cwd;
        QVERIFY(Sessions::readSession(dir.path(), 1227636, &id, &cwd));
        QCOMPARE(id, QString("7ecda6c0"));
        QCOMPARE(cwd, QString("/home/x"));
        QVERIFY(!Sessions::readSession(dir.path(), 999, &id, &cwd));
        QVERIFY(!Sessions::readSession(dir.path(), 0, &id, &cwd));
        write(dir.filePath("5.json"), R"({"pid":5})");
        QVERIFY(!Sessions::readSession(dir.path(), 5, &id, &cwd));
    }

    void closeCapturesSessionExitsAndClosesWorkspace()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"), card("alpha", "needs_you", "2026-01-01T10:00:00+01:00"));
        write(dir.filePath("status"), "working");
        BackendConfig config{dir.path(), "test-pane", fakeSessionHerdr(dir.path()), dir.filePath("no.sock"),
                             "wl-paste", dir.filePath("sessions")};
        Backend backend(config);
        backend.sessions()->setPollInterval(20);
        backend.sessions()->setKeyDelay(10);
        backend.start();
        QCOMPARE(backend.cards()->rowCount(), 1);

        QSignalSpy closed(backend.sessions(), &Sessions::closed);
        QVERIFY(backend.closeAgent("alpha"));
        QCOMPARE(backend.sessionBusy("alpha"), QString("closing"));
        QVERIFY(!backend.closeAgent("alpha")); // already on it
        QTRY_COMPARE(closed.size(), 1);

        // The topology calls only; the outbox's delivery to master is
        // checked below and may land in the log at any point.
        QStringList calls = callLines(dir.path());
        calls.removeIf([](const QString &c) { return c.startsWith("agent|prompt|test-pane|"); });
        const int keys = calls.indexOf("agent|send-keys|alpha|ctrl+c");
        QVERIFY(keys >= 0);
        QCOMPARE(calls[keys + 1], QString("agent|send-keys|alpha|ctrl+c"));
        QVERIFY(calls.indexOf("agent|prompt|alpha|/exit") > keys);
        QVERIFY(calls.indexOf("pane|process-info|--pane|w9:p1") < keys);
        QCOMPARE(calls.last(), QString("workspace|close|w9"));
        QVERIFY(!calls.contains("pane|close|w9:p1"));

        // The registry entry, with the session id from the claude pid's file.
        const QJsonArray registry = QJsonDocument::fromJson([&] {
            QFile f(dir.filePath("closed.json")); f.open(QIODevice::ReadOnly); return f.readAll(); }()).array();
        QCOMPARE(registry.size(), 1);
        QCOMPARE(registry[0]["agent"].toString(), QString("alpha"));
        QCOMPARE(registry[0]["session_id"].toString(), QString("sid-1"));
        QCOMPARE(registry[0]["cwd"].toString(), QString("/work/x"));
        QCOMPARE(registry[0]["label"].toString(), QString("alpha"));
        QCOMPARE(registry[0]["kind"].toString(), QString("claude"));

        // The card leaves the grid; the panel lists it; master is told.
        QCOMPARE(backend.cards()->rowCount(), 0);
        QCOMPARE(backend.closedSessions().size(), 1);
        QTRY_COMPARE(backend.pendingCount(), 0);
        QVERIFY(callLines(dir.path()).contains("agent|prompt|test-pane|[dashboard] card=alpha action=closed"));
    }

    void closeRefusesWithoutSessionId()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"), card("alpha", "needs_you", "2026-01-01T10:00:00+01:00"));
        BackendConfig config{dir.path(), "test-pane", fakeSessionHerdr(dir.path()), dir.filePath("no.sock"),
                             "wl-paste", dir.filePath("sessions")};
        Backend backend(config);
        backend.start();

        // No claude process in the pane.
        write(dir.filePath("noclaude"), "");
        QSignalSpy failed(backend.sessions(), &Sessions::failed);
        QVERIFY(backend.closeAgent("alpha"));
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(failed[0][1].toString().contains("session id"));

        // A claude process, but no session file for its pid.
        QFile::remove(dir.filePath("noclaude"));
        QFile::remove(dir.filePath("sessions/4242.json"));
        QVERIFY(backend.closeAgent("alpha"));
        QTRY_COMPARE(failed.size(), 2);
        QVERIFY(failed[1][1].toString().contains("4242"));

        // Nothing was shut down or recorded, and the card stays.
        for (const QString &call : callLines(dir.path()))
            QVERIFY2(!call.startsWith("agent|prompt") && !call.startsWith("agent|send-keys")
                         && !call.contains("close"), qPrintable(call));
        QVERIFY(!QFile::exists(dir.filePath("closed.json")));
        QCOMPARE(backend.cards()->rowCount(), 1);
        QCOMPARE(backend.sessionBusy("alpha"), QString());
    }

    void closeKeepsOtherPanesAndReportsStubbornAgents()
    {
        QTemporaryDir dir;
        write(dir.filePath("panes"), "2");
        Sessions sessions(dir.filePath("closed.json"), fakeSessionHerdr(dir.path()), dir.filePath("sessions"));
        sessions.setPollInterval(20);
        QSignalSpy closed(&sessions, &Sessions::closed);
        QSignalSpy failed(&sessions, &Sessions::failed);
        QVERIFY(sessions.close("alpha", {}));
        QTRY_COMPARE(closed.size(), 1);
        // Idle: no interrupt. Another pane in the workspace: close only ours.
        QVERIFY(!callLines(dir.path()).join('\n').contains("send-keys"));
        QCOMPARE(callLines(dir.path()).last(), QString("pane|close|w9:p1"));

        // An agent that doesn't exit: reported, nothing closed, and the
        // registry entry is removed again since the session is still open.
        QFile::remove(dir.filePath("gone"));
        QFile::remove(dir.filePath("calls"));
        write(dir.filePath("stubborn"), "");
        sessions.setExitTimeout(200);
        QSignalSpy closeFailed(&sessions, &Sessions::closeFailed);
        QVERIFY(sessions.close("alpha", {}));
        QTRY_COMPARE(closeFailed.size(), 1);
        QVERIFY(closeFailed[0][1].toString().contains("did not exit"));
        QVERIFY(!callLines(dir.path()).join('\n').contains("close"));
        QCOMPARE(sessions.entries().size(), 0);
        QFile registry(dir.filePath("closed.json"));
        QVERIFY(registry.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(registry.readAll()).array().size(), 0);
        QCOMPARE(sessions.busy("alpha"), QString());
    }

    void closeFailureIsReportedOnTheCardAndToMaster()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"), card("alpha", "info", "2026-01-01T10:00:00+01:00"));
        write(dir.filePath("stubborn"), "");
        BackendConfig config{dir.path(), "test-pane", fakeSessionHerdr(dir.path()), dir.filePath("no.sock"),
                             "wl-paste", dir.filePath("sessions")};
        Backend backend(config);
        backend.sessions()->setPollInterval(20);
        backend.sessions()->setExitTimeout(200);
        backend.start();
        QSignalSpy closeFailed(backend.sessions(), &Sessions::closeFailed);
        QVERIFY(backend.closeAgent("alpha"));
        QTRY_COMPARE(closeFailed.size(), 1);
        QVERIFY(backend.closeError("alpha").contains("did not exit"));
        QCOMPARE(backend.cards()->rowCount(), 1);
        QCOMPARE(backend.closedSessions().size(), 0);
        QTRY_COMPARE(backend.pendingCount(), 0);
        QVERIFY(callLines(dir.path()).contains("agent|prompt|test-pane|[dashboard] card=alpha action=close_failed"));
        backend.dismissCloseError("alpha");
        QCOMPARE(backend.closeError("alpha"), QString());
    }

    void backgroundExitQuestionIsOnlyAnsweredWhenConfirmed()
    {
        QTemporaryDir dir;
        Sessions sessions(dir.filePath("closed.json"), fakeSessionHerdr(dir.path()), dir.filePath("sessions"));
        sessions.setPollInterval(20);
        QSignalSpy closed(&sessions, &Sessions::closed);
        QSignalSpy closeFailed(&sessions, &Sessions::closeFailed);

        // Not confirmed: Claude's question is left for the user.
        write(dir.filePath("bgdialog"), "");
        QVERIFY(sessions.close("alpha", {}, false));
        QTRY_COMPARE(closeFailed.size(), 1);
        QVERIFY(closeFailed[0][1].toString().contains("background work"));
        QVERIFY(!callLines(dir.path()).join('\n').contains("send-keys"));
        QVERIFY(QFile::exists(dir.filePath("bgdialog")));
        QCOMPARE(sessions.entries().size(), 0);

        // Confirmed in the close dialog: "1. Exit and stop tasks".
        QFile::remove(dir.filePath("calls"));
        QVERIFY(sessions.close("alpha", {}, true));
        QTRY_COMPARE(closed.size(), 1);
        QVERIFY(callLines(dir.path()).contains("pane|send-keys|w9:p1|1"));
        QCOMPARE(sessions.entries().size(), 1);
    }

    void backgroundShellsFromTheProcessTree()
    {
        QTemporaryDir dir;
        auto proc = [&](qint64 pid, const QByteArray &cmdline, const QByteArray &children = {}) {
            QDir().mkpath(dir.filePath(QString("%1/task/%1").arg(pid)));
            QByteArray raw = cmdline;
            raw.replace(' ', '\0');
            write(dir.filePath(QString("%1/cmdline").arg(pid)), raw);
            write(dir.filePath(QString("%1/task/%1/children").arg(pid)), children);
        };
        const QByteArray snap = "/usr/bin/bash -c source /home/u/.claude/shell-snapshots/snapshot-bash-1.sh 2>/dev/null || true && eval ";
        proc(100, "claude", "200 300 600 ");
        proc(200, snap + "'kubectl -n ai port-forward svc/ollama 11434:11434 > /tmp/pf.log 2>&1' < /dev/null && pwd -P >| /tmp/c", "500 ");
        proc(500, "kubectl -n ai port-forward svc/ollama");  // under a shell: not counted again
        proc(300, "bun run server.ts", "400 ");
        proc(400, snap + "'cd /srv/x && python fetch.py --all' < /dev/null && pwd -P >| /tmp/c");
        proc(600, "/usr/bin/bash -c echo plain");  // not a Claude shell
        const QStringList shells = Background::shells(100, dir.path());
        QCOMPARE(shells.size(), 2);
        QVERIFY(shells.contains("kubectl -n ai port-forward svc/ollama 11434:11434 > /tmp/pf.log 2>&1"));
        QVERIFY(shells.contains("python fetch.py --all"));
        QCOMPARE(Background::shells(999, dir.path()).size(), 0);

        QCOMPARE(Background::footerCount("  ⏵⏵ auto mode on · 3 shells"), 3);
        QCOMPARE(Background::footerCount("1 shell still running"), 1);
        QCOMPARE(Background::footerCount("nothing here"), -1);
        QCOMPARE(Background::describe(snap + "'echo it'\\''s fine' < /dev/null"), QString("echo it's fine"));
        QVERIFY(Background::exitDialogShown("  Background work is running\n  1. Exit and stop tasks"));

        // The watcher: process-info gives the claude pid, /proc the shells;
        // without a readable tree, the footer's count.
        write(dir.filePath("herdr"), QString("#!/bin/sh\n"
              "case \"$1 $2\" in\n"
              "  'pane process-info') if [ \"$4\" = w1:p1 ]; then pid=100; else pid=77; fi; "
              "echo \"{\\\"result\\\":{\\\"process_info\\\":{\\\"foreground_processes\\\":[{\\\"name\\\":\\\"claude\\\",\\\"pid\\\":$pid}]}}}\" ;;\n"
              "  'pane read') echo '  bypass permissions on · 4 shells' ;;\n"
              "  *) echo '{\"result\":{}}' ;;\n"
              "esac\n").toUtf8());
        QFile::setPermissions(dir.filePath("herdr"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        BackgroundWatch watch(dir.filePath("herdr"), dir.path());
        watch.setDelays(10, 100000);
        QSignalSpy changed(&watch, &BackgroundWatch::changed);
        watch.setAgents({{"alpha", "w1:p1"}, {"beta", "w2:p1"}});
        QTRY_COMPARE(changed.size(), 1);
        QCOMPARE(watch.counts().value("alpha"), 2);
        QCOMPARE(watch.counts().value("beta"), 4);
        QCOMPARE(watch.shells("alpha").size(), 2);

        CardModel model(dir.filePath("cards"));
        model.setProvisional({QVariantMap{{"agent", "alpha"}, {"provisional", true}}});
        model.setBackground(watch.counts());
        QCOMPARE(model.index(0).data(CardModel::BackgroundRole).toInt(), 2);
    }

    void resumeUsesTheTitleTheUserGave()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("closed.json"), R"([{"agent":"alpha","label":"🅰 alpha","topic":"t","headline":"h",
            "kind":"claude","cwd":"/work/x","session_id":"sid-1","closed_at":"2026-01-02T10:00:00+01:00"}])");
        write(dir.filePath("labels.json"), R"({"alpha": "Alpha 🚀"})");
        BackendConfig config{dir.path(), "test-pane", fakeSessionHerdr(dir.path()), dir.filePath("no.sock"),
                             "wl-paste", dir.filePath("sessions")};
        Backend backend(config);
        backend.start();
        QCOMPARE(backend.titleOf("alpha", "🅰 alpha"), QString("Alpha 🚀"));
        QSignalSpy resumed(backend.sessions(), &Sessions::resumed);
        QVERIFY(backend.resumeSession("sid-1"));
        QTRY_COMPARE(resumed.size(), 1);
        const QStringList calls = callLines(dir.path());
        QCOMPARE(calls[0], QString("workspace|create|--cwd|/work/x|--label|Alpha 🚀|--no-focus"));
        QCOMPARE(calls[1], QString("tab|rename|w8:t1|Alpha 🚀"));
    }

    void resumeRestoresTheSession()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"), card("alpha", "needs_you", "2026-01-01T10:00:00+01:00"));
        write(dir.filePath("closed.json"), R"([{"agent":"alpha","label":"🅰 alpha","topic":"t","headline":"h",
            "kind":"claude","cwd":"/work/x","session_id":"sid-1","closed_at":"2026-01-02T10:00:00+01:00"}])");
        BackendConfig config{dir.path(), "test-pane", fakeSessionHerdr(dir.path()), dir.filePath("no.sock"),
                             "wl-paste", dir.filePath("sessions")};
        Backend backend(config);
        backend.start();
        QCOMPARE(backend.cards()->rowCount(), 0);
        QCOMPARE(backend.closedSessions().size(), 1);

        QSignalSpy resumed(backend.sessions(), &Sessions::resumed);
        QVERIFY(backend.resumeSession("sid-1"));
        QCOMPARE(backend.sessionBusy("alpha"), QString("resuming"));
        QTRY_COMPARE(resumed.size(), 1);
        const QStringList calls = callLines(dir.path());
        QCOMPARE(calls[0], QString("workspace|create|--cwd|/work/x|--label|🅰 alpha|--no-focus"));
        QCOMPARE(calls[1], QString("tab|rename|w8:t1|🅰 alpha"));
        QCOMPARE(calls[2], QString("agent|start|alpha|--kind|claude|--pane|w8:p1|--timeout|120000|--|--model|opus|--resume|sid-1"));

        QCOMPARE(backend.closedSessions().size(), 0);
        QCOMPARE(backend.cards()->rowCount(), 1);
        QFile registry(dir.filePath("closed.json"));
        QVERIFY(registry.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(registry.readAll()).array().size(), 0);
        QTRY_COMPARE(backend.pendingCount(), 0);
        QVERIFY(callLines(dir.path()).contains("agent|prompt|test-pane|[dashboard] card=alpha action=resumed"));
    }

    void resumeFailureKeepsTheEntryAndCleansUp()
    {
        QTemporaryDir dir;
        write(dir.filePath("closed.json"), R"([{"agent":"alpha","label":"A","kind":"claude","cwd":"/work/x",
            "session_id":"sid-1","closed_at":"x"}])");
        write(dir.filePath("startfail"), "");
        Sessions sessions(dir.filePath("closed.json"), fakeSessionHerdr(dir.path()), dir.filePath("sessions"));
        sessions.load();
        QSignalSpy failed(&sessions, &Sessions::failed);
        QVERIFY(sessions.resume("sid-1"));
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(failed[0][1].toString().contains("blocked during startup"));
        QCOMPARE(sessions.entries().size(), 1);
        QVERIFY(sessions.entries()[0].error.contains("blocked during startup"));
        QTRY_VERIFY(callLines(dir.path()).contains("workspace|close|w8"));
        QCOMPARE(sessions.busy("alpha"), QString());

        // A live agent is never resumed twice.
        sessions.setLive({{"alpha", "idle"}}, true);
        QVERIFY(!sessions.resume("sid-1"));
        QVERIFY(!sessions.resume("unknown"));
    }

    void slugsAndAgentNames()
    {
        QCOMPARE(Workspaces::projectSlug("/home/you/Work/acme"), QString("-home-you-Work-acme"));
        QCOMPARE(Workspaces::projectSlug("/home/you/my_app.v2"), QString("-home-you-my-app-v2"));
        QCOMPARE(Workspaces::agentName("customer apps", {}), QString("customer-apps"));
        QCOMPARE(Workspaces::agentName("AI HELPER", {}), QString("ai-helper"));
        QCOMPARE(Workspaces::agentName("~", {}), QString("home"));
        QCOMPARE(Workspaces::agentName("🧪 dashtest", {}), QString("dashtest"));
        QCOMPARE(Workspaces::agentName("42 things", {}), QString("w-42-things"));
        QCOMPARE(Workspaces::agentName("🎩", {}), QString("workspace"));
        QCOMPARE(Workspaces::agentName("notes", {"notes"}), QString("notes-2"));
        QCOMPARE(Workspaces::agentName("notes", {"notes", "notes-2"}), QString("notes-3"));
        const QString longName = Workspaces::agentName(QString(40, 'a'), {QString(32, 'a')});
        QCOMPARE(longName, QString(30, 'a') + "-2");
        QRegularExpression valid("^[a-z][a-z0-9_-]{0,31}$");
        for (const QString &label : {"customer apps", "~", "Ünïcødé", "a b  c", "x/y.z"})
            QVERIFY2(valid.match(Workspaces::agentName(label, {})).hasMatch(), qPrintable(label));
    }

    void titlesAreReadFromTheEnd()
    {
        QTemporaryDir dir;
        // The newest title sits after ~3 MB, past several read chunks.
        transcript(dir.filePath("big.jsonl"), {"Old title", "New title"}, "first prompt", 30000);
        QVERIFY(QFileInfo(dir.filePath("big.jsonl")).size() > 3 << 20);
        QCOMPARE(Workspaces::readTitle(dir.filePath("big.jsonl")), QString("New title"));
        // With only 64 KB read from the end, the last title isn't in reach:
        // the start of the file still gives the early one.
        transcript(dir.filePath("early.jsonl"), {"Early title"}, "first prompt", 30000);
        QCOMPARE(Workspaces::readTitle(dir.filePath("early.jsonl"), 64 * 1024), QString("Early title"));
        // No title at all: the first real prompt, not the injected caveat.
        transcript(dir.filePath("untitled.jsonl"), {}, "Fix the   login\npage please");
        QCOMPARE(Workspaces::readTitle(dir.filePath("untitled.jsonl")), QString("Fix the login page please"));
        transcript(dir.filePath("long.jsonl"), {}, QString(200, 'x'));
        QCOMPARE(Workspaces::readTitle(dir.filePath("long.jsonl")).size(), 80);
        transcript(dir.filePath("empty.jsonl"), {}, "");
        QCOMPARE(Workspaces::readTitle(dir.filePath("empty.jsonl")), QString());
        QCOMPARE(Workspaces::readTitle(dir.filePath("missing.jsonl")), QString());
        // A title line that straddles a chunk boundary is still found.
        QByteArray data;
        data += QByteArray(256 * 1024 - 20, 'x') + "\n";
        data += R"({"type":"ai-title","aiTitle":"Across the boundary"})" "\n";
        data += QByteArray(256 * 1024 - 10, 'y') + "\n";
        write(dir.filePath("straddle.jsonl"), data);
        QCOMPARE(Workspaces::readTitle(dir.filePath("straddle.jsonl")), QString("Across the boundary"));
    }

    void idleWorkspacesHaveNoLiveAgent()
    {
        const QJsonArray workspaces = QJsonDocument::fromJson(R"([
            {"workspace_id":"wA","label":"finance"},{"workspace_id":"wE","label":"notes"},
            {"workspace_id":"wK","label":"~"},{"workspace_id":"wZ","label":"empty"}])").array();
        const QJsonArray panes = QJsonDocument::fromJson(R"([
            {"pane_id":"wA:p1","workspace_id":"wA","agent":"claude","cwd":"/a"},
            {"pane_id":"wA:p2","workspace_id":"wA","agent":null,"cwd":"/a"},
            {"pane_id":"wE:p1","workspace_id":"wE","agent":null,"cwd":"/e"},
            {"pane_id":"wE:p2","workspace_id":"wE","agent":null,"cwd":"/e/sub"},
            {"pane_id":"wK:p1","workspace_id":"wK","agent":null,"cwd":"/k"}])").array();
        // wK's pane runs a named agent herdr hasn't typed yet.
        const auto idle = Workspaces::idleWorkspaces(workspaces, panes, {{"wK:p1", "home"}});
        QCOMPARE(idle.size(), 1);
        QCOMPARE(idle[0].id, QString("wE"));
        QCOMPARE(idle[0].label, QString("notes"));
        QCOMPARE(idle[0].panes.size(), 2);

        QVERIFY(Workspaces::isIdleShell(QJsonDocument::fromJson(R"({"result":{"process_info":{
            "foreground_processes":[{"name":"bash","pid":7}],"shell_pid":7}}})").object()));
        QVERIFY(!Workspaces::isIdleShell(QJsonDocument::fromJson(R"({"process_info":{
            "foreground_processes":[{"name":"vim","pid":9}],"shell_pid":7}})").object()));
        QVERIFY(!Workspaces::isIdleShell(QJsonDocument::fromJson(R"({"process_info":{
            "foreground_processes":[],"shell_pid":7}})").object()));
    }

    void sessionsByFolderWithoutOpenOnes()
    {
        QTemporaryDir dir;
        const QString projects = dir.filePath("projects");
        const QString repo = dir.filePath("repo");
        QDir().mkpath(repo + "/app");
        QProcess git;
        git.start("git", {"init", "-q", repo});
        QVERIFY(git.waitForFinished());
        const QString home = dir.filePath("home");
        QDir().mkpath(home);
        write(dir.filePath("topology.json"), QJsonDocument(QJsonObject{
            {"workspaces", QJsonArray{QJsonObject{{"workspace_id", "wE"}, {"label", "notes"}},
                                      QJsonObject{{"workspace_id", "wA"}, {"label", "busy"}}}},
            {"panes", QJsonArray{
                QJsonObject{{"pane_id", "wE:p1"}, {"workspace_id", "wE"}, {"cwd", repo + "/app"}, {"agent", QJsonValue()}},
                QJsonObject{{"pane_id", "wA:p1"}, {"workspace_id", "wA"}, {"cwd", repo}, {"agent", "claude"}}}},
            {"agents", QJsonArray{QJsonObject{{"name", "busy"}, {"pane_id", "wA:p1"}}}}}).toJson());
        // herdr's own record gives wE a third folder.
        write(dir.filePath("session.json"), QJsonDocument(QJsonObject{{"workspaces", QJsonArray{
            QJsonObject{{"id", "wE"}, {"identity_cwd", home}}}}}).toJson());

        const QDateTime t0 = QDateTime::currentDateTime().addDays(-1);
        transcript(projects + "/" + Workspaces::projectSlug(repo + "/app") + "/s-app.jsonl", {"In app"}, "x", 0, t0.addSecs(10));
        transcript(projects + "/" + Workspaces::projectSlug(repo) + "/s-root.jsonl", {"At the root"}, "x", 0, t0.addSecs(30));
        transcript(projects + "/" + Workspaces::projectSlug(home) + "/s-home.jsonl", {"At home"}, "x", 0, t0.addSecs(20));
        transcript(projects + "/" + Workspaces::projectSlug(repo) + "/s-open.jsonl", {"Open in wA"}, "x", 0, t0.addSecs(40));
        transcript(projects + "/" + Workspaces::projectSlug(repo) + "/s-closed.jsonl", {"In closed.json"}, "x", 0, t0.addSecs(50));
        transcript(projects + "/" + Workspaces::projectSlug(home) + "/s-alive.jsonl", {"Running elsewhere"}, "x", 0, t0.addSecs(60));
        transcript(projects + "/" + Workspaces::projectSlug(dir.filePath("elsewhere")) + "/s-other.jsonl", {"Elsewhere"});
        // wA's claude (pid 4242 per the fake herdr) runs s-open; this test
        // process stands in for a claude running outside herdr with s-alive.
        QDir().mkpath(dir.filePath("claude-sessions"));
        write(dir.filePath("claude-sessions/4242.json"), R"({"pid":4242,"sessionId":"s-open"})");
        write(dir.filePath("claude-sessions/" + QString::number(QCoreApplication::applicationPid()) + ".json"),
              R"({"sessionId":"s-alive"})");
        write(dir.filePath("busy-wA:p1").replace(':', '_'), "");

        Workspaces w({fakeTopologyHerdr(dir.path()), projects, dir.filePath("claude-sessions"), dir.filePath("session.json")});
        w.setExcluded({"s-closed"});
        QSignalSpy changed(&w, &Workspaces::changed);
        feed(w, dir.path());
        QTRY_VERIFY(w.openSessions().contains("s-open"));
        QVERIFY(w.openSessions().contains("s-alive"));

        QCOMPARE(w.idle().size(), 1);
        QCOMPARE(w.candidateFolders("wE"), QStringList({repo + "/app", repo, home}));
        int total = 0;
        auto list = w.sessions("wE", 2, &total);
        QCOMPARE(total, 3);
        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0].id, QString("s-root"));
        QCOMPARE(list[0].title, QString("At the root"));
        QCOMPARE(list[0].folder, repo);
        QCOMPARE(list[1].id, QString("s-home"));
        list = w.sessions("wE", 8);
        QCOMPARE(list.size(), 3);
        QCOMPARE(list[2].id, QString("s-app"));
        QCOMPARE(w.homeFolder("wE"), home);
    }

    void startResumesInAnIdleShellAndCardAppears()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        const QString folder = dir.filePath("proj");
        const QString other = dir.filePath("other dir");
        QDir().mkpath(folder);
        QDir().mkpath(other);
        write(dir.filePath("topology.json"), QJsonDocument(QJsonObject{
            {"workspaces", QJsonArray{QJsonObject{{"workspace_id", "wE"}, {"label", "Customer App"}},
                                      QJsonObject{{"workspace_id", "w0"}, {"label", "master"}}}},
            {"panes", QJsonArray{
                QJsonObject{{"pane_id", "wE:p1"}, {"workspace_id", "wE"}, {"cwd", other}, {"agent", QJsonValue()}},
                QJsonObject{{"pane_id", "wE:p2"}, {"workspace_id", "wE"}, {"cwd", folder}, {"agent", QJsonValue()}},
                QJsonObject{{"pane_id", "w0:p1"}, {"workspace_id", "w0"}, {"cwd", "/"}, {"agent", "claude"}}}},
            {"agents", QJsonArray{QJsonObject{{"name", "master"}, {"pane_id", "w0:p1"}}}}}).toJson());
        transcript(dir.filePath("projects/" + Workspaces::projectSlug(folder) + "/sid-9.jsonl"), {"Checkout flow"});
        // wE:p2 is in the folder but busy (an editor): wE:p1 is used, after a cd.
        write(QString(dir.filePath("busy-wE:p2")).replace("busy-wE:p2", "busy-wE_p2"), "");

        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("herdr.sock")));
        BackendConfig config{dir.path(), "test-pane", fakeTopologyHerdr(dir.path()), dir.filePath("herdr.sock"),
                             "wl-paste", dir.filePath("claude-sessions"), dir.filePath("projects"),
                             dir.filePath("session.json")};
        Backend backend(config);
        backend.workspaces()->setPollInterval(20);
        backend.start();
        QTRY_VERIFY(server.hasPendingConnections());
        QLocalSocket *client = server.nextPendingConnection();
        QTRY_VERIFY(backend.herdrAvailable());
        QTRY_COMPARE(backend.idleWorkspaces().size(), 1);
        const QVariantMap listing = backend.workspaceSessions("wE", 8);
        QCOMPARE(listing["total"].toInt(), 1);
        QCOMPARE(listing["items"].toList()[0].toMap()["title"].toString(), QString("Checkout flow"));

        QSignalSpy started(backend.workspaces(), &Workspaces::started);
        QVERIFY(backend.startSession("wE", "sid-9"));
        QVERIFY(!backend.startSession("wE", "sid-9")); // already starting
        QTRY_COMPARE(started.size(), 1);
        QCOMPARE(started[0][0].toString(), QString("customer-app"));

        const QStringList calls = callLines(dir.path());
        QVERIFY(calls.contains("pane|run|wE:p1|cd '" + folder + "'"));
        QVERIFY(calls.contains("agent|start|customer-app|--kind|claude|--pane|wE:p1|--timeout|120000|--|--model|opus|--resume|sid-9"));
        QVERIFY(!calls.join('\n').contains("split"));

        // The provisional card is there at once, and the workspace is gone
        // from the idle list.
        QCOMPARE(backend.idleWorkspaces().size(), 0);
        QCOMPARE(backend.cards()->rowCount(), 1);
        const QModelIndex row = backend.cards()->index(0);
        QCOMPARE(row.data(CardModel::AgentRole).toString(), QString("customer-app"));
        QCOMPARE(row.data(CardModel::LabelRole).toString(), QString("Customer App"));
        QCOMPARE(row.data(CardModel::TopicRole).toString(), QString("Checkout flow"));
        QCOMPARE(row.data(CardModel::HeadlineRole).toString(), QString("resumed, waiting for master's briefing"));
        QCOMPARE(row.data(CardModel::ProvisionalRole).toBool(), true);
        QTRY_COMPARE(backend.pendingCount(), 0);
        QVERIFY(callLines(dir.path()).contains(
            "agent|prompt|test-pane|[dashboard] card=customer-app action=resumed session=sid-9 workspace=wE"));

        // Master's card replaces it.
        write(dir.filePath("cards/customer-app.json"), card("customer-app", "info", "2026-01-01T10:00:00+01:00"));
        backend.cards()->reload();
        QCOMPARE(backend.cards()->rowCount(), 1);
        QCOMPARE(backend.cards()->index(0).data(CardModel::ProvisionalRole).toBool(), false);
        delete client;
    }

    void newSessionSplitsWhenNoShellIsFree()
    {
        QTemporaryDir dir;
        const QString folder = dir.filePath("home");
        QDir().mkpath(folder);
        write(dir.filePath("topology.json"), QJsonDocument(QJsonObject{
            {"workspaces", QJsonArray{QJsonObject{{"workspace_id", "wK"}, {"label", "~"}}}},
            {"panes", QJsonArray{QJsonObject{{"pane_id", "wK:p1"}, {"workspace_id", "wK"}, {"cwd", folder},
                                             {"agent", QJsonValue()}}}}}).toJson());
        write(dir.filePath("busy-wK_p1"), "");
        Workspaces w({fakeTopologyHerdr(dir.path()), dir.filePath("projects"), dir.filePath("cs"), dir.filePath("none.json")});
        w.setPollInterval(20);
        feed(w, dir.path());
        QSignalSpy started(&w, &Workspaces::started);
        QVERIFY(w.start("wK", "", {"home"}));
        QTRY_COMPARE(started.size(), 1);
        QCOMPARE(started[0][0].toString(), QString("home-2"));
        QCOMPARE(started[0][2].toString(), QString());
        const QStringList calls = callLines(dir.path());
        QVERIFY(calls.contains("pane|split|wK:p1|--direction|right|--cwd|" + folder));
        QCOMPARE(calls.last(), QString("agent|start|home-2|--kind|claude|--pane|wK:p9|--timeout|120000|--|--model|opus"));
        QCOMPARE(Protocol::startMessage("home-2", "", "wK"), QString("[dashboard] card=home-2 action=started workspace=wK"));
    }

    void failedStartLeavesThePaneAsItWas()
    {
        QTemporaryDir dir;
        const QString folder = dir.filePath("proj");
        const QString was = dir.filePath("was");
        QDir().mkpath(folder);
        QDir().mkpath(was);
        write(dir.filePath("topology.json"), QJsonDocument(QJsonObject{
            {"workspaces", QJsonArray{QJsonObject{{"workspace_id", "wE"}, {"label", "notes"}}}},
            {"panes", QJsonArray{QJsonObject{{"pane_id", "wE:p1"}, {"workspace_id", "wE"}, {"cwd", was},
                                             {"agent", QJsonValue()}}}}}).toJson());
        write(dir.filePath("session.json"), QJsonDocument(QJsonObject{{"workspaces", QJsonArray{
            QJsonObject{{"id", "wE"}, {"identity_cwd", folder}}}}}).toJson());
        transcript(dir.filePath("projects/" + Workspaces::projectSlug(folder) + "/sid-1.jsonl"), {"T"});
        write(dir.filePath("startfail"), "");
        Workspaces w({fakeTopologyHerdr(dir.path()), dir.filePath("projects"), dir.filePath("cs"), dir.filePath("session.json")});
        w.setPollInterval(20);
        feed(w, dir.path());
        QSignalSpy failed(&w, &Workspaces::failed);
        QVERIFY(w.start("wE", "sid-1", {}));
        QTRY_COMPARE(failed.size(), 1);
        QVERIFY(failed[0][2].toString().contains("trust prompt"));
        QVERIFY(w.error("wE", "sid-1").contains("trust prompt"));
        QCOMPARE(w.busy("wE"), QString());
        // claude was stopped and the shell went back where it was.
        const QStringList calls = callLines(dir.path());
        QVERIFY(calls.contains("pane|send-keys|wE:p1|ctrl+c"));
        QCOMPARE(calls.last(), QString("pane|run|wE:p1|cd '" + was + "'"));
        QVERIFY(!QFile::exists(dir.filePath("busy-wE_p1")));
        // Still idle, so it can be tried again.
        QCOMPARE(w.idle().size(), 1);
        // A workspace that isn't idle, or an unknown session, isn't started.
        QVERIFY(!w.start("wX", "", {}));
        QVERIFY(!w.start("wE", "no-such-session", {}));
    }

    void everyLiveAgentGetsACard()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"), card("alpha", "needs_you", "2026-01-01T10:00:00+01:00"));
        CardModel model(dir.filePath("cards"));
        model.setProvisional({QVariantMap{{"agent", "alpha"}, {"label", "A"}, {"provisional", true}},
                              QVariantMap{{"agent", "beta"}, {"label", "B"}, {"state", "info"}, {"provisional", true}},
                              QVariantMap{{"agent", "master"}, {"provisional", true}}});
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.index(0).data(CardModel::AgentRole).toString(), QString("alpha"));
        QCOMPARE(model.index(0).data(CardModel::ProvisionalRole).toBool(), false);
        QCOMPARE(model.index(1).data(CardModel::AgentRole).toString(), QString("beta"));
        QCOMPARE(model.index(1).data(CardModel::ProvisionalRole).toBool(), true);
        model.setHidden({"beta"});
        QCOMPARE(model.rowCount(), 1);
    }

    void cardsSplitIntoRunningBackgroundAndIdleRows()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        const QString q = R"([{"id":"q1","kind":"confirm","text":"ok?","options":[{"id":"yes","label":"Yes"}]}])";
        write(dir.filePath("cards/a-work.json"), card("a-work", "info", "2026-01-01T10:00:00+01:00"));
        write(dir.filePath("cards/b-block.json"), card("b-block", "info", "2026-01-01T09:00:00+01:00"));
        write(dir.filePath("cards/c-work-q.json"), card("c-work-q", "needs_you", "2026-01-01T08:00:00+01:00", q));
        write(dir.filePath("cards/d-bg.json"), card("d-bg", "done", "2026-01-01T07:00:00+01:00"));
        write(dir.filePath("cards/e-idle.json"), card("e-idle", "done", "2026-01-01T12:00:00+01:00"));
        write(dir.filePath("cards/f-idle-q.json"), card("f-idle-q", "needs_you", "2026-01-01T06:00:00+01:00", q));
        write(dir.filePath("cards/g-gone.json"), card("g-gone", "done", "2026-01-01T13:00:00+01:00"));
        CardModel cards(dir.filePath("cards"));
        SectionModel needs("needs", &cards), running("running", &cards), background("background", &cards), idle("idle", &cards);

        // herdr unknown: nothing runs; the ones with questions wait for you.
        QCOMPARE(running.count(), 0);
        QCOMPARE(needs.agents(), QStringList({"c-work-q", "f-idle-q"}));
        QCOMPARE(idle.count(), 5);

        cards.setLive({{"a-work", "working"}, {"b-block", "blocked"}, {"c-work-q", "working"}, {"d-bg", "idle"},
                       {"e-idle", "done"}, {"f-idle-q", "idle"}}, true);
        cards.setBackground({{"d-bg", 2}, {"b-block", 1}, {"g-gone", 3}});
        // Blocked first, then needing you, then newest.
        QCOMPARE(running.agents(), QStringList({"b-block", "c-work-q", "a-work"}));
        QCOMPARE(background.agents(), QStringList({"d-bg"}));
        // A gone agent is idle whatever was seen before.
        QCOMPARE(idle.agents(), QStringList({"g-gone", "e-idle"}));
        // Stopped and waiting for answers: on top, whatever else it has.
        QCOMPARE(needs.agents(), QStringList({"f-idle-q"}));
        QCOMPARE(running.openTotal(), 1);
        QCOMPARE(needs.openTotal(), 1);
        QCOMPARE(idle.openTotal(), 0);
        QCOMPARE(background.openTotal(), 0);

        // Live moves: rows change in place, without resetting the cards.
        QSignalSpy resets(&cards, &QAbstractItemModel::modelReset);
        QSignalSpy runningCount(&running, &SectionModel::countsChanged);
        cards.setLive({{"a-work", "idle"}, {"b-block", "blocked"}, {"c-work-q", "working"}, {"d-bg", "working"},
                       {"e-idle", "done"}, {"f-idle-q", "idle"}}, true);
        QCOMPARE(running.agents(), QStringList({"b-block", "c-work-q", "d-bg"}));
        QCOMPARE(background.count(), 0);
        QCOMPARE(idle.agents(), QStringList({"g-gone", "e-idle", "a-work"}));
        QVERIFY(runningCount.size() > 0);
        QCOMPARE(resets.size(), 0);
        cards.setBackground({{"a-work", 1}});
        QCOMPARE(background.agents(), QStringList({"a-work"}));
        // A card with questions stays on top even with background tasks…
        cards.setBackground({{"a-work", 1}, {"f-idle-q", 2}});
        QCOMPARE(needs.agents(), QStringList({"f-idle-q"}));
        // …and answering them moves it down to where it belongs.
        cards.setAnswered({"f-idle-q/q1"});
        QCOMPARE(needs.count(), 0);
        QCOMPARE(background.agents(), QStringList({"a-work", "f-idle-q"}));

        QCOMPARE(CardModel::sectionOf("blocked", false, 0), QString("running"));
        QCOMPARE(CardModel::sectionOf("done", false, 1), QString("background"));
        QCOMPARE(CardModel::sectionOf("unknown", false, 0), QString("idle"));
        QCOMPARE(CardModel::sectionOf("working", true, 2), QString("idle"));
        QCOMPARE(CardModel::sectionOf("working", false, 0, 2), QString("running"));
        QCOMPARE(CardModel::sectionOf("idle", false, 1, 1), QString("needs"));
        QCOMPARE(CardModel::sectionOf("gone", true, 0, 1), QString("needs"));
    }

    void collapsedRowsAreRemembered()
    {
        QTemporaryDir dir;
        {
            Backend backend(BackendConfig{dir.path(), "test-pane", "/bin/false", dir.filePath("no.sock")});
            backend.setDraft("ui#row/idle", "1");
            backend.setDraft("ui#row/running", "0");
            backend.saveDrafts();
        }
        Backend again(BackendConfig{dir.path(), "test-pane", "/bin/false", dir.filePath("no.sock")});
        QCOMPARE(again.draft("ui#row/idle"), QString("1"));
        QCOMPARE(again.draft("ui#row/running"), QString("0"));
        QCOMPARE(again.idleCards()->section(), QString("idle"));
    }

    void draftsSurviveRestart()
    {
        QTemporaryDir dir;
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        {
            Backend backend(config);
            backend.setDraft("general", "half a thought");
            backend.saveDrafts();
        }
        Backend again(config);
        QCOMPARE(again.draft("general"), QString("half a thought"));
    }

    void agentNamedAfterItAppearsBecomesLive()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        // Master wrote the card first; herdr knows no "demos" yet.
        write(dir.filePath("cards/demos.json"), card("demos", "info", "2026-01-01T10:00:00+01:00"));
        write(dir.filePath("herdr"),
              "#!/bin/sh\n"
              "d=\"$(dirname \"$0\")\"\n"
              "case \"$1 $2\" in\n"
              "  'pane list') if [ -e \"$d/pane\" ]; then echo '{\"result\":{\"panes\":[{\"pane_id\":\"w0:p1\",\"agent_status\":\"idle\"},{\"pane_id\":\"w2:p1\",\"agent_status\":\"working\"}]}}'; else echo '{\"result\":{\"panes\":[{\"pane_id\":\"w0:p1\",\"agent_status\":\"idle\"}]}}'; fi ;;\n"
              "  'agent list') if [ -e \"$d/named\" ]; then echo '{\"result\":{\"agents\":[{\"name\":\"master\",\"pane_id\":\"w0:p1\"},{\"name\":\"demos\",\"pane_id\":\"w2:p1\",\"agent_status\":\"working\"}]}}'; else echo '{\"result\":{\"agents\":[{\"name\":\"master\",\"pane_id\":\"w0:p1\"}]}}'; fi ;;\n"
              "  *) echo '{\"result\":{}}' ;;\n"
              "esac\n");
        QFile::setPermissions(dir.filePath("herdr"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("herdr.sock")));
        Backend backend(BackendConfig{dir.path(), "master", dir.filePath("herdr"), dir.filePath("herdr.sock")});
        backend.start();
        QTRY_VERIFY(backend.herdrAvailable());
        QTRY_VERIFY(server.hasPendingConnections());
        QLocalSocket *client = server.nextPendingConnection();
        CardModel *cards = backend.cards();
        QCOMPARE(cards->data(cards->index(0), CardModel::GoneRole).toBool(), true);

        // The agent appears: herdr reports the pane, but `agent start` gives
        // it its name only a moment later, with no event for that.
        write(dir.filePath("pane"), "");
        client->write("{\"event\":\"pane.agent_detected\",\"data\":{\"pane_id\":\"w2:p1\"}}\n");
        client->flush();
        QTest::qWait(1000);
        QCOMPARE(cards->data(cards->index(0), CardModel::GoneRole).toBool(), true);
        write(dir.filePath("named"), "");
        QTRY_COMPARE_WITH_TIMEOUT(cards->data(cards->index(0), CardModel::GoneRole).toBool(), false, 10000);
        QCOMPARE(cards->data(cards->index(0), CardModel::LiveStatusRole).toString(), QString("working"));
        QCOMPARE(cards->data(cards->index(0), CardModel::SectionRole).toString(), QString("running"));
    }

    void cardFileForAnUnnamedAgentLooksAgain()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("herdr"),
              "#!/bin/sh\n"
              "d=\"$(dirname \"$0\")\"\n"
              "echo \"$1 $2\" >> \"$d/calls\"\n"
              "case \"$1 $2\" in\n"
              "  'pane list') echo '{\"result\":{\"panes\":[{\"pane_id\":\"w0:p1\",\"agent_status\":\"idle\"},{\"pane_id\":\"w2:p1\",\"agent_status\":\"idle\"}]}}' ;;\n"
              "  'agent list') if [ -e \"$d/named\" ]; then echo '{\"result\":{\"agents\":[{\"name\":\"master\",\"pane_id\":\"w0:p1\"},{\"name\":\"demos\",\"pane_id\":\"w2:p1\"}]}}'; else echo '{\"result\":{\"agents\":[{\"name\":\"master\",\"pane_id\":\"w0:p1\"}]}}'; fi ;;\n"
              "  *) echo '{\"result\":{}}' ;;\n"
              "esac\n");
        QFile::setPermissions(dir.filePath("herdr"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("herdr.sock")));
        Backend backend(BackendConfig{dir.path(), "master", dir.filePath("herdr"), dir.filePath("herdr.sock")});
        backend.start();
        QTRY_VERIFY(backend.herdrAvailable());
        // Let the late checks after the first snapshot pass.
        QTest::qWait(9000);
        QFile::remove(dir.filePath("calls"));
        // Named now, but no event comes; the card file showing up is the cue.
        write(dir.filePath("named"), "");
        write(dir.filePath("cards/demos.json"), card("demos", "info", "2026-01-01T10:00:00+01:00"));
        CardModel *cards = backend.cards();
        QTRY_COMPARE(cards->rowCount(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(cards->data(cards->index(0), CardModel::GoneRole).toBool(), false, 4000);
    }

    void linksAreFoundInBriefingAndHeadline()
    {
        QTemporaryDir dir;
        const QString md = QString(
            "- Plan in /home/someone/plans/demo.md, screenshots in ~/Work/review/.\n"
            "- Preview http://127.0.0.1:4391/en/ (see [docs](https://example.com/docs)) or <https://example.org/a>.\n"
            "- Code: `~/Work/x/y.txt` and `run /usr/bin/thing --flag`.\n"
            "- Not links: 14/14 checks, and/or, Claude's /exit, S-0259/S-0007.\n"
            "- Existing one-segment path: %1\n").arg(dir.path());
        QStringList found;
        const QString out = Links::linkifyMarkdown(md, &found);
        QCOMPARE(found, QStringList({"/home/someone/plans/demo.md", "~/Work/review/", "http://127.0.0.1:4391/en/",
                                     "https://example.org/a", "~/Work/x/y.txt", dir.path()}));
        // As Qt renders it: each link carries its target.
        QTextDocument doc;
        doc.setMarkdown(out);
        QHash<QString, QString> anchors;
        for (QTextBlock b = doc.begin(); b.isValid(); b = b.next())
            for (auto it = b.begin(); !it.atEnd(); ++it)
                if (it.fragment().charFormat().isAnchor())
                    anchors.insert(it.fragment().text(), it.fragment().charFormat().anchorHref());
        QCOMPARE(Links::fromHref(anchors.value("/home/someone/plans/demo.md")), QString("/home/someone/plans/demo.md"));
        QCOMPARE(Links::fromHref(anchors.value("~/Work/x/y.txt")), QString("~/Work/x/y.txt"));
        QCOMPARE(anchors.value("docs"), QString("https://example.com/docs"));
        QVERIFY(!anchors.contains("/exit"));
        QVERIFY(doc.toPlainText().contains("run /usr/bin/thing --flag"));
        QVERIFY(doc.toPlainText().contains("14/14 checks, and/or, Claude's /exit"));

        // Rich text for the card: links in the given colour, no page font.
        const QString html = Links::markdownHtml(out, "#ffd60a");
        QVERIFY(html.contains("color:#ffd60a"));
        QVERIFY(!html.contains("<body style"));
        QVERIFY(html.contains("href=\"open:%2Fhome%2Fsomeone%2Fplans%2Fdemo.md\""));

        // The headline is plain text: HTML-escaped, links as <a>.
        QStringList hfound;
        QCOMPARE(Links::linkifyPlain("Ready <now>: ~/Work/a.md", &hfound),
                 QString("Ready &lt;now&gt;: <a href=\"open:~%2FWork%2Fa.md\">~/Work/a.md</a>"));
        QCOMPARE(hfound, QStringList({"~/Work/a.md"}));
    }

    void linkChipsFromCardAndText()
    {
        QTemporaryDir dir;
        write(dir.filePath("plan.md"), "x");
        auto link = [](const QString &label, const QString &target, const QString &kind) {
            return QJsonObject{{"label", label}, {"target", target}, {"kind", kind}};
        };
        const QJsonArray links{
            link("Plan", dir.path() + "/plan.md", "file"),
            link("Gone", dir.path() + "/nope/", "dir"),
            link("Preview", "http://localhost:4391/", "url"),
            link("Install", "sudo pacman -U /x.pkg.tar.zst", "command"),
            link("Site", "https://example.com", "url"),
        };
        const QVariantList chips = Links::chips(links, {dir.filePath("plan.md"), "~/Work", dir.path() + "/nope"});
        QCOMPARE(chips.size(), 6);  // the two found again are not listed twice
        auto at = [&](int i) { return chips[i].toMap(); };
        QCOMPARE(at(0)["exists"].toBool(), true);
        QCOMPARE(at(1)["exists"].toBool(), false);
        QCOMPARE(at(2)["local"].toBool(), true);
        QCOMPARE(at(3)["kind"].toString(), QString("command"));
        QCOMPARE(at(3)["exists"].toBool(), true);
        QCOMPARE(at(4)["local"].toBool(), false);
        QCOMPARE(at(5)["label"].toString(), QString("Work"));
        QCOMPARE(at(5)["path"].toString(), QDir::homePath() + "/Work");

        // From a card file, through the model.
        QDir(dir.path()).mkpath("cards");
        QJsonObject c = QJsonDocument::fromJson(card("demos", "info", "2026-01-01T10:00:00+01:00")).object();
        c["links"] = links;
        c["headline"] = "Plan ready: " + dir.filePath("plan.md");
        write(dir.filePath("cards/demos.json"), QJsonDocument(c).toJson());
        CardModel model(dir.filePath("cards"));
        QCOMPARE(model.data(model.index(0), CardModel::LinksRole).toList().size(), 5);
        QVERIFY(model.data(model.index(0), CardModel::HeadlineRichRole).toString().contains("<a href=\"open:"));
    }

    void linksOpenOnlyOnClickAndCommandsAreCopied()
    {
        QTemporaryDir dir;
        write(dir.filePath("opener"), "#!/bin/sh\necho \"$1\" >> \"$(dirname \"$0\")/opened\"\n");
        QFile::setPermissions(dir.filePath("opener"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(dir.filePath("plan.md"), "x");
        BackendConfig config{dir.path(), "test-pane", "/bin/false", dir.filePath("no.sock")};
        config.opener = dir.filePath("opener");
        Backend backend(config);
        QSignalSpy notices(&backend, &Backend::notice);

        QVERIFY(backend.openLink(dir.filePath("plan.md"), "file"));
        QVERIFY(backend.openLink(dir.filePath("plan.md"), "file", true));
        QVERIFY(backend.openLink("http://127.0.0.1:4391/en/", "url"));
        QVERIFY(backend.openHref(Links::href(dir.path())));
        QVERIFY(!backend.openLink(dir.filePath("missing.md"), "file"));
        QVERIFY(!backend.openLink("javascript:alert(1)", "url"));
        QVERIFY(!backend.openLink("file:///etc/passwd", "url"));
        QVERIFY(backend.openLink("touch " + dir.filePath("ran"), "command"));
        QTRY_VERIFY(QFile(dir.filePath("opened")).size() > 0);
        QTest::qWait(300);
        QFile f(dir.filePath("opened"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QStringList opened = QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(QSet<QString>(opened.begin(), opened.end()),
                 QSet<QString>({dir.filePath("plan.md"), dir.path(), "http://127.0.0.1:4391/en/"}));
        QCOMPARE(opened.size(), 4);
        // The command was copied, not run.
        QVERIFY(!QFile::exists(dir.filePath("ran")));
        QCOMPARE(QGuiApplication::clipboard()->text(), "touch " + dir.filePath("ran"));
        QVERIFY(notices.size() >= 3);
    }

    void filesOpenWithTheirConfiguredProgramElseXdgOpen()
    {
        QTemporaryDir dir;
        auto script = [&](const QString &name, const QString &body) {
            write(dir.filePath(name), ("#!/bin/sh\n" + body + "\n").toUtf8());
            QFile::setPermissions(dir.filePath(name), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            return dir.filePath(name);
        };
        const QString log = dir.filePath("log");
        const QString editor = script("editor", "echo \"editor $*\" >> " + log);
        const QString fallback = script("xdg", "echo \"xdg $*\" >> " + log);
        const QString broken = script("broken", "exit 3");
        for (const char *f : {"a.md", "b.txt", "c.log", "d.json", "e.note", "F.MD"})
            write(dir.filePath(f), "x");
        write(dir.filePath("openers.json"), QJsonDocument(QJsonObject{
            {".md", QJsonArray{editor}},
            {".txt", QJsonArray{broken}},
            {".log", QJsonArray{dir.filePath("no-such-program")}},
            {".note", QJsonArray{editor, "obsidian://open?path={path}"}},
            {"shift+.md", QJsonArray{editor, "--edit"}},
        }).toJson());
        BackendConfig config{dir.path(), "test-pane", "/bin/false", dir.filePath("no.sock")};
        config.opener = fallback;
        config.openers = dir.filePath("openers.json");
        Backend backend(config);
        backend.opener()->setGrace(800);
        QSignalSpy notices(&backend, &Backend::notice);
        auto logged = [&] {
            QFile f(log);
            f.open(QIODevice::ReadOnly);
            return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
        };
        auto clicked = [&](const QString &name, const QString &expect) {
            QFile::remove(log);
            QVERIFY(backend.openLink(dir.filePath(name), "file"));
            QTRY_VERIFY2(logged().contains(expect), qPrintable(logged().join(" | ") + " wanted " + expect));
            QTest::qWait(1000);  // nothing else follows
            QCOMPARE(logged(), QStringList({expect}));
        };

        clicked("a.md", "editor " + dir.filePath("a.md"));
        clicked("F.MD", "editor " + dir.filePath("F.MD"));
        QCOMPARE(notices.size(), 0);
        clicked("d.json", "xdg " + dir.filePath("d.json"));  // not listed
        clicked("e.note", "editor obsidian://open?path=" + QString::fromUtf8(QUrl::toPercentEncoding(dir.filePath("e.note"))));
        // A program that fails: xdg-open opens it instead, and says why.
        clicked("b.txt", "xdg " + dir.filePath("b.txt"));
        QVERIFY(notices.last().at(0).toString().contains("exited with 3"));
        clicked("c.log", "xdg " + dir.filePath("c.log"));
        QVERIFY(notices.last().at(0).toString().contains("was not found"));
        // Folders and URLs go straight to xdg-open.
        clicked(".", "xdg " + dir.filePath("."));
        // Shift: the shift+ entry for Markdown, the folder for the rest.
        QFile::remove(log);
        QVERIFY(backend.openLink(dir.filePath("a.md"), "file", true));
        QTRY_COMPARE(logged(), QStringList({"editor --edit " + dir.filePath("a.md")}));
        QFile::remove(log);
        QVERIFY(backend.openLink(dir.filePath("d.json"), "file", true));
        QTRY_COMPARE(logged(), QStringList({"xdg " + dir.path()}));

        // A program's own reason (its last stderr line) is in the notice.
        const QString says = script("says", "echo 'glow is not installed' >&2; exit 127");
        write(dir.filePath("openers.json"), QJsonDocument(QJsonObject{{".md", QJsonArray{says}}}).toJson());
        clicked("a.md", "xdg " + dir.filePath("a.md"));
        QVERIFY2(notices.last().at(0).toString().contains("says failed (glow is not installed)"),
                 qPrintable(notices.last().at(0).toString()));
        // A "notice:" line is shown even when the program worked.
        const QString hint = script("hint", "echo 'notice: Install cmark-gfm for the rendered view' >&2; echo \"hint $*\" >> " + log);
        write(dir.filePath("openers.json"), QJsonDocument(QJsonObject{{".md", QJsonArray{hint}}}).toJson());
        clicked("a.md", "hint " + dir.filePath("a.md"));
        QTRY_COMPARE(notices.last().at(0).toString(), QString("Install cmark-gfm for the rendered view"));
        // A broken openers.json is said, not silently ignored.
        write(dir.filePath("openers.json"), "{\".md\": [\"x\"],}");
        clicked("a.md", "xdg " + dir.filePath("a.md"));
        QVERIFY(notices.last().at(0).toString().contains("openers.json"));
        write(dir.filePath("openers.json"), "{\".md\": \"typora\"}");
        clicked("a.md", "xdg " + dir.filePath("a.md"));
        QVERIFY(notices.last().at(0).toString().contains("isn't a list"));

        // xdg-open itself failing is said too.
        Opener bad({}, broken, dir.filePath("status"));
        bad.setGrace(800);
        QSignalSpy badNotices(&bad, &Opener::notice);
        bad.open(dir.filePath("a.md"), true);
        QTRY_COMPARE(badNotices.size(), 1);
        QVERIFY(badNotices.first().at(0).toString().contains("exited with 3"));
        QVERIFY(badNotices.first().at(0).toString().contains("could not be opened"));

        // First run: the defaults are written once, never over the user's.
        Opener fresh(dir.filePath("cfg/openers.json"), fallback, dir.filePath("status"));
        fresh.ensureConfig();
        // Markdown is read rendered; Shift-click edits it.
        QCOMPARE(fresh.commandFor("/x/notes.md"), QStringList({"herdr-master-mdview", "{path}"}));
        QCOMPARE(fresh.commandFor("/x/notes.markdown", true), QStringList({"subl"}));
        QCOMPARE(fresh.commandFor("/x/run.yml"), QStringList({"subl"}));
        QCOMPARE(fresh.commandFor("/x/run.yml", true), QStringList());
        QCOMPARE(fresh.hint("/x/notes.md"), QVariantMap({{"click", "the rendered view"}, {"shift", "subl"}}));
        QCOMPARE(fresh.hint("/x/run.yml"), QVariantMap({{"click", "subl"}, {"shift", ""}}));
        QCOMPARE(fresh.hint("/x/photo.png"), QVariantMap({{"click", "xdg-open"}, {"shift", ""}}));
        QCOMPARE(fresh.commandFor("/x/photo.png"), QStringList());
        QCOMPARE(fresh.commandFor("/x/.md"), QStringList());
        write(dir.filePath("cfg/openers.json"), "{\".md\": [\"typora\"]}");
        QCOMPARE(fresh.commandFor("/x/notes.md", true), QStringList());
        fresh.ensureConfig();
        QCOMPARE(fresh.commandFor("/x/notes.md"), QStringList({"typora"}));
        QCOMPARE(Opener::withPath({"a", "--file={path}"}, "/p q"), QStringList({"a", "--file=/p q"}));
    }

    void ownHelpersAreFoundBesideTheAppFirst()
    {
        QTemporaryDir app, path;
        auto exe = [](const QString &file) {
            write(file, "#!/bin/sh\n");
            QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        };
        // Beside the app: used, even though PATH has one too.
        exe(app.filePath("herdr-master-float"));
        exe(path.filePath("herdr-master-float"));
        qputenv("PATH", (path.path() + ":" + qgetenv("PATH")).toUtf8());
        QCOMPARE(Opener::resolved({"herdr-master-float", "glow", "/x.md"}, app.path()),
                 QStringList({app.filePath("herdr-master-float"), "glow", "/x.md"}));
        // Other programs follow PATH even if one sits beside the app.
        exe(app.filePath("subl"));
        QCOMPARE(Opener::resolved({"subl", "/x.md"}, app.path()), QStringList({"subl", "/x.md"}));
        QFile::remove(app.filePath("subl"));
        // Not beside it: left to PATH. Absolute paths and directories stay as they are.
        QCOMPARE(Opener::resolved({"subl", "/x.md"}, app.path()), QStringList({"subl", "/x.md"}));
        QCOMPARE(Opener::resolved({"/usr/bin/subl"}, app.path()), QStringList({"/usr/bin/subl"}));
        QDir(app.path()).mkpath("herdr-master-dir");
        QCOMPARE(Opener::resolved({"herdr-master-dir"}, app.path()), QStringList({"herdr-master-dir"}));
        // The real layout: bin/build puts the helper beside build/herdr-master.
        const QString build = QStringLiteral(SRCDIR "/../build");
        if (!QFileInfo(build + "/herdr-master").isExecutable())
            QSKIP("the app isn't built in <repo>/build (bin/build): the layout check needs it");
        QVERIFY(QFileInfo(build + "/herdr-master-float").isExecutable());
        QCOMPARE(Opener::resolved({"herdr-master-float"}, build).first(), build + "/herdr-master-float");
    }

    void markdownViewerRendersAThemedPageOrFallsBackToGlow()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        auto script = [&](const QString &file, const QString &body) {
            write(file, ("#!/bin/bash\n" + body + "\n").toUtf8());
            QFile::setPermissions(file, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        };
        // A copy of the helper with stand-ins beside it and on PATH; only
        // basic tools besides, so no real browser or terminal can start.
        QDir(d).mkpath("app");
        QDir(d).mkpath("stubs");
        QDir(d).mkpath("tools");
        QDir(d).mkpath("run");
        QFile::copy(QDir(QStringLiteral(SRCDIR "/..")).filePath("bin/herdr-master-mdview"), d + "/app/herdr-master-mdview");
        QFile::setPermissions(d + "/app/herdr-master-mdview", QFile::ReadOwner | QFile::ExeOwner);
        script(d + "/app/herdr-master-float", "echo \"float $*\" > " + d + "/float-args");
        script(d + "/stubs/glow", "true");
        script(d + "/stubs/omarchy-launch-webapp", "echo \"$1\" > " + d + "/opened-url");
        for (const char *tool : {"bash", "realpath", "dirname", "basename", "sed", "head", "mkdir", "chmod", "sha256sum",
                                 "cut", "tr", "jq", "cat", "mv", "id", "setsid"}) {
            const QString real = QStandardPaths::findExecutable(tool);
            QVERIFY2(!real.isEmpty(), tool);
            QFile::link(real, d + "/tools/" + tool);
        }
        QDir(d).mkpath("home/.local/state/omarchy/current/theme");
        write(d + "/home/.local/state/omarchy/current/theme/colors.toml",
              "mode = \"dark\"\naccent = \"#ff00aa\"\nbackground = \"#101010\"\nforeground = \"#eeeeee\"\n");
        QDir(d).mkpath("My Docs");
        const QString md = d + "/My Docs/a<b>.md";
        write(md, "# Hi\n");
        QProcessEnvironment env;
        env.insert("PATH", d + "/stubs:" + d + "/tools");
        env.insert("HOME", d + "/home");
        env.insert("XDG_RUNTIME_DIR", d + "/run");
        QProcess p;
        p.setProcessEnvironment(env);

        // Without cmark-gfm: glow in the floating terminal, with a notice.
        p.start(d + "/app/herdr-master-mdview", {md});
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.exitCode(), 0);
        QVERIFY(p.readAllStandardError().startsWith("notice: Install cmark-gfm for the rendered view"));
        QFile fa(d + "/float-args");
        QVERIFY(fa.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(fa.readAll()).trimmed(), "float glow -p -s auto -w {cols} " + md);

        // With it: a themed page beside nothing of the user's, then the app window.
        // Like the real one: no "--", and only extensions it has.
        script(d + "/stubs/cmark-gfm",
               "for a in \"$@\"; do [ \"$a\" = -- ] && { echo 'Usage: cmark-gfm [FILE*]' >&2; exit 1; }; done\n"
               "echo \"$*\" > " + d + "/cmark-args; echo '<h1>Hi</h1><table><tr><td>x</td></tr></table>'");
        p.start(d + "/app/herdr-master-mdview", {md});
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.exitCode(), 0);
        QFile ca(d + "/cmark-args");
        QVERIFY(ca.open(QIODevice::ReadOnly));
        const QString cargs = QString::fromUtf8(ca.readAll());
        for (const char *ext : {"table", "strikethrough", "autolink", "tasklist"})
            QVERIFY2(cargs.contains(QString("--extension ") + ext), qPrintable(cargs));
        QVERIFY(!cargs.contains("unsafe"));
        QFile url(d + "/opened-url");
        QVERIFY(url.open(QIODevice::ReadOnly));
        const QString opened = QString::fromUtf8(url.readAll()).trimmed();
        QVERIFY2(opened.startsWith("file://" + d + "/run/herdr-master-md/") && opened.endsWith(".html"), qPrintable(opened));
        QFile page(opened.mid(7));
        QVERIFY(page.open(QIODevice::ReadOnly));
        const QString html = QString::fromUtf8(page.readAll());
        QVERIFY(html.contains("<title>a&lt;b&gt;.md</title>"));
        QVERIFY2(html.contains("<base href=\"file://" + QString(d).replace(" ", "%20") + "/My%20Docs/\">"), qPrintable(html.left(600)));
        QVERIFY(html.contains("--accent: #ff00aa"));
        QVERIFY(html.contains("--bg: #101010"));
        QVERIFY(html.contains("max-width: 900px"));
        QVERIFY(html.contains("<h1>Hi</h1><table>"));

        // Neither renderer: 127 with the reason.
        QFile::remove(d + "/stubs/cmark-gfm");
        QFile::remove(d + "/stubs/glow");
        p.start(d + "/app/herdr-master-mdview", {md});
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.exitCode(), 127);
        QVERIFY(p.readAllStandardError().contains("neither cmark-gfm nor glow is installed"));
    }

    void floatingViewerSizesItsWindowAndWaitsForIt()
    {
        // herdr-master-float with stand-ins for the terminal and Hyprland.
        QTemporaryDir dir;
        auto script = [&](const QString &name, const QString &body) {
            write(dir.filePath(name), ("#!/bin/bash\n" + body + "\n").toUtf8());
            QFile::setPermissions(dir.filePath(name), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        };
        const QString d = dir.path();
        script("xdg-terminal-exec", "echo org.wezfurlong.wezterm.desktop");
        // The "terminal" runs the inner command right here, as the window would.
        script("wezterm", "echo \"$@\" > " + d + "/wezterm-args; touch " + d + "/window; shift 5; \"$@\" > " + d + "/inner-out 2>&1 &");
        script("tput", "echo 104");
        script("hyprctl",
               "case \"$1 $2\" in\n"
               "  'clients -j') if [ -e " + d + "/window ]; then echo '[{\"class\":\"TUI.float\",\"address\":\"0xabc\"}]'; else echo '[]'; fi ;;\n"
               "  'monitors -j') echo '[{\"focused\":true,\"width\":1920,\"height\":1080,\"scale\":1}]' ;;\n"
               "  dispatch*) echo \"$2\" >> " + d + "/dispatched ;;\n"
               "esac");
        QProcess p;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("PATH", d + ":" + env.value("PATH"));
        env.insert("XDG_RUNTIME_DIR", d);
        p.setProcessEnvironment(env);
        p.start(QDir(QStringLiteral(SRCDIR "/..")).filePath("bin/herdr-master-float"),
                {"echo", "glow", "-w", "{cols}", "/x/{cols} My Notes.md"});
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.exitCode(), 0);
        QVERIFY(QFile(d + "/wezterm-args").open(QIODevice::ReadOnly));
        QTRY_VERIFY(QFile(d + "/inner-out").size() > 0);
        QFile out(d + "/inner-out");
        out.open(QIODevice::ReadOnly);
        // glow gets the width after the window was sized; the path stays whole.
        QCOMPARE(QString::fromUtf8(out.readAll()).trimmed(), QString("glow -w 100 /x/{cols} My Notes.md"));
        QFile disp(d + "/dispatched");
        QVERIFY(disp.open(QIODevice::ReadOnly));
        const QString dispatched = QString::fromUtf8(disp.readAll());
        QVERIFY2(dispatched.contains("x = 1152, y = 864") && dispatched.contains("address:0xabc"), qPrintable(dispatched));
        QVERIFY(dispatched.contains("hl.dsp.window.center"));

        // The viewer isn't installed: 127 with the reason, before any window.
        QFile::remove(d + "/window");
        p.start(QDir(QStringLiteral(SRCDIR "/..")).filePath("bin/herdr-master-float"), {"no-such-viewer", "/x.md"});
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.exitCode(), 127);
        QVERIFY(p.readAllStandardError().contains("no-such-viewer is not installed"));
        QVERIFY(!QFile::exists(d + "/window"));

        // The terminal quits without a window: 1, and says so.
        script("wezterm", "exit 5");
        p.start(QDir(QStringLiteral(SRCDIR "/..")).filePath("bin/herdr-master-float"), {"true"});
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.exitCode(), 1);
        QVERIFY(p.readAllStandardError().contains("quit before showing a window (exit 5)"));

        // No terminal at all: 127, which the opener reports and falls back on.
        // Only the stand-ins and basic tools are on PATH, so no real
        // terminal can start.
        QFile::remove(d + "/wezterm");
        QDir(d).mkpath("tools");
        for (const char *tool : {"bash", "jq", "seq", "comm", "sort", "head", "sleep", "rm", "touch", "setsid", "cat"}) {
            const QString real = QStandardPaths::findExecutable(tool);
            QVERIFY2(!real.isEmpty(), tool);
            QFile::link(real, d + "/tools/" + tool);
        }
        env.insert("PATH", d + ":" + d + "/tools");
        p.setProcessEnvironment(env);
        p.start(QDir(QStringLiteral(SRCDIR "/..")).filePath("bin/herdr-master-float"), {"true"});
        QVERIFY(p.waitForFinished(10000));
        QCOMPARE(p.exitCode(), 127);
    }

    void localhostLinksShowWhetherTheyAnswer()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, &server, [&] {
            QTcpSocket *s = server.nextPendingConnection();
            connect(s, &QTcpSocket::readyRead, s, [s] {
                s->readAll();
                s->write("HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                s->disconnectFromHost();
            });
        });
        const QString up = QString("http://127.0.0.1:%1/").arg(server.serverPort());
        QTcpServer closed;
        QVERIFY(closed.listen(QHostAddress::LocalHost));
        const QString down = QString("http://localhost:%1/").arg(closed.serverPort());
        closed.close();

        LinkProbe probe;
        probe.watch("https://example.com/", true);  // not local: never checked
        probe.watch(up, true);
        probe.watch(down, true);
        QTRY_COMPARE(probe.state(up), QString("up"));
        QTRY_COMPARE(probe.state(down), QString("down"));
        QCOMPARE(probe.state("https://example.com/"), QString());
        // Checked again while shown: the server going away turns it grey.
        probe.setInterval(200);
        probe.watch(up, false);
        probe.watch(up, true);
        server.close();
        QTRY_COMPARE_WITH_TIMEOUT(probe.state(up), QString("down"), 3000);
    }

    void briefingWithAngleBracketsKeepsEveryBullet()
    {
        // The real dashboard card that rendered one cut bullet and four empty ones.
        const QString briefing = R"BRIEF(- Every card has a 'New task for <agent>' box (Enter sends, images OK, saved as a draft).
- Goes to master as '[dashboard] general: task for <agent>: …'; master passes it on.
- 44 tests pass; committed e5142de.
- Install: sudo pacman -U /home/you/herdr-master/dashboard/pkgbuild/herdr-master-0.5.2-1-x86_64.pkg.tar.zst
- Leftover empty 'dashboard' workspace (wS) closed.)BRIEF";
        QTextDocument doc;
        doc.setMarkdown(Links::linkifyMarkdown(briefing));
        QStringList items;
        for (QTextBlock b = doc.begin(); b.isValid(); b = b.next())
            if (b.textList())
                items << b.text();
        QCOMPARE(items.size(), 5);
        for (const QString &item : items)
            QVERIFY2(item.size() > 20, qPrintable(item));
        QVERIFY(items[0].contains("'New task for <agent>' box"));
        QVERIFY(items[1].contains("task for <agent>: …"));
        QVERIFY(items[3].contains("sudo pacman -U"));
        // Code spans stay literal; nothing else changes.
        QCOMPARE(CardModel::safeMarkdown("a `<b>` and ``x`<y`` <z> **bold**"),
                 QString("a `<b>` and ``x`<y`` &lt;z> **bold**"));
        QCOMPARE(CardModel::safeMarkdown("unclosed `<q"), QString("unclosed `&lt;q"));
    }

    void cardTitlesAreTheUsersButNamesStay()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        auto withLabel = [](const QString &agent, const QString &label) {
            QJsonObject c = QJsonDocument::fromJson(card(agent, "info", "2026-01-01T10:00:00+01:00")).object();
            c["label"] = label;
            return QJsonDocument(c).toJson();
        };
        write(dir.filePath("cards/demos.json"), withLabel("demos", "🤖 demos"));
        write(dir.filePath("cards/alpha.json"), withLabel("alpha", "alpha"));
        write(dir.filePath("cards/beta.json"), withLabel("beta", "beta"));
        write(dir.filePath("cards/gone.json"), withLabel("gone", "gone"));
        // herdr: demos alone in w2, alpha and beta share w3; renames are
        // logged, and one containing FAIL is refused.
        write(dir.filePath("herdr"),
              "#!/bin/sh\n"
              "d=\"$(dirname \"$0\")\"\n"
              "case \"$1 $2\" in\n"
              "  'pane list') echo '{\"result\":{\"panes\":[{\"pane_id\":\"w0:p1\",\"workspace_id\":\"w0\",\"agent_status\":\"idle\"},"
              "{\"pane_id\":\"w2:p1\",\"workspace_id\":\"w2\",\"agent_status\":\"idle\"},{\"pane_id\":\"w3:p1\",\"workspace_id\":\"w3\",\"agent_status\":\"idle\"},"
              "{\"pane_id\":\"w3:p2\",\"workspace_id\":\"w3\",\"agent_status\":\"idle\"}]}}' ;;\n"
              "  'agent list') echo '{\"result\":{\"agents\":[{\"name\":\"master\",\"pane_id\":\"w0:p1\"},{\"name\":\"demos\",\"pane_id\":\"w2:p1\"},"
              "{\"name\":\"alpha\",\"pane_id\":\"w3:p1\"},{\"name\":\"beta\",\"pane_id\":\"w3:p2\"}]}}' ;;\n"
              "  'workspace list') echo '{\"result\":{\"workspaces\":[{\"workspace_id\":\"w0\",\"label\":\"master\"},{\"workspace_id\":\"w2\",\"label\":\"demos\"},{\"workspace_id\":\"w3\",\"label\":\"pair\"}]}}' ;;\n"
              "  'workspace rename') shift 2; echo \"$*\" >> \"$d/renamed\"; case \"$*\" in *FAIL*) echo '{\"error\":{\"message\":\"no such workspace\"}}'; exit 1 ;; esac; echo '{\"result\":{}}' ;;\n"
              "  *) echo '{\"result\":{}}' ;;\n"
              "esac\n");
        QFile::setPermissions(dir.filePath("herdr"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("herdr.sock")));
        auto renamed = [&] {
            QFile f(dir.filePath("renamed"));
            f.open(QIODevice::ReadOnly);
            return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
        };
        // Messages only: delivery appends {id, delivered} marks.
        auto sentMessages = [&] {
            QStringList out;
            for (const auto &o : lines(dir.filePath("outbox.jsonl")))
                if (o.contains("message"))
                    out << o["message"].toString();
            return out;
        };
        auto label = [](CardModel *m, const QString &agent) {
            for (int i = 0; i < m->rowCount(); ++i)
                if (m->data(m->index(i), CardModel::AgentRole).toString() == agent)
                    return m->data(m->index(i), CardModel::LabelRole).toString();
            return QString();
        };
        {
            Backend backend(BackendConfig{dir.path(), "test-pane", dir.filePath("herdr"), dir.filePath("herdr.sock")});
            backend.start();
            QTRY_VERIFY(backend.herdrAvailable());
            QSignalSpy notices(&backend, &Backend::notice);

            // Renamed: shown everywhere, the name unchanged, master and herdr told.
            QVERIFY(backend.renameCard("demos", "  🤖 Demos\nAI  "));
            QCOMPARE(label(backend.cards(), "demos"), QString("🤖 Demos AI"));
            QCOMPARE(backend.cards()->card("demos")["label"].toString(), QString("🤖 Demos AI"));  // what close stores
            QCOMPARE(backend.cards()->card("demos")["agent"].toString(), QString("demos"));
            QCOMPARE(backend.cards()->defaultLabel("demos"), QString("🤖 demos"));
            QCOMPARE(backend.titleOf("demos", "x"), QString("🤖 Demos AI"));
            QTRY_COMPARE(renamed(), QStringList({"w2 🤖 Demos AI"}));
            QCOMPARE(sentMessages().last(), QString("[dashboard] card=demos action=renamed label=\"🤖 Demos AI\""));
            QCOMPARE(notices.size(), 0);
            // Quotes in a title are escaped for master.
            QVERIFY(backend.renameCard("demos", "say \"hi\""));
            QCOMPARE(sentMessages().last(), QString("[dashboard] card=demos action=renamed label=\"say \\\"hi\\\"\""));

            // Empty is refused: nothing changes, nobody is told.
            const int sent = sentMessages().size();
            QVERIFY(!backend.renameCard("demos", "   "));
            QVERIFY(notices.last().at(0).toString().contains("can't be empty"));
            QCOMPARE(label(backend.cards(), "demos"), QString("say \"hi\""));
            QCOMPARE(sentMessages().size(), sent);
            // Saving the same title again tells nobody.
            QVERIFY(backend.renameCard("demos", "say \"hi\""));
            QCOMPARE(sentMessages().size(), sent);

            // Two quick renames reach herdr in order, the last one last.
            QTRY_COMPARE(renamed().last(), QString("w2 say \"hi\""));
            // A workspace shared with another agent keeps its name.
            QFile::remove(dir.filePath("renamed"));
            QVERIFY(backend.renameCard("alpha", "Alpha"));
            QVERIFY(notices.last().at(0).toString().contains("also holds other agents"));
            // An agent that isn't running: saved, no workspace to rename.
            QVERIFY(backend.renameCard("gone", "Gone one"));
            QVERIFY(notices.last().at(0).toString().contains("isn't running"));
            QTest::qWait(300);
            QVERIFY(renamed().isEmpty());
            QCOMPARE(label(backend.cards(), "gone"), QString("Gone one"));

            // herdr refusing: the app keeps the title and says why.
            QVERIFY(backend.renameCard("demos", "FAIL here"));
            QTRY_VERIFY(!notices.isEmpty() && notices.last().at(0).toString().contains("wasn't renamed: no such workspace"));
            QCOMPARE(label(backend.cards(), "demos"), QString("FAIL here"));

            // Reset: master's label again, everywhere.
            QVERIFY(backend.customTitle("demos"));
            QVERIFY(backend.resetTitle("demos"));
            QVERIFY(!backend.customTitle("demos"));
            QCOMPARE(label(backend.cards(), "demos"), QString("🤖 demos"));
            QCOMPARE(sentMessages().last(), QString("[dashboard] card=demos action=renamed label=\"🤖 demos\""));
            QTRY_VERIFY(renamed().contains("w2 🤖 demos"));
            // Enter on master's title unchanged doesn't freeze it.
            QVERIFY(backend.renameCard("demos", "🤖 demos"));
            QVERIFY(!backend.customTitle("demos"));
            // Unknown agents are ignored.
            QVERIFY(!backend.renameCard("nobody", "x"));
        }
        // Saved atomically, and kept across restarts; master's label is only a fallback.
        QFile f(dir.filePath("labels.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject saved = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(saved, QJsonObject({{"alpha", "Alpha"}, {"gone", "Gone one"}}));
        write(dir.filePath("cards/alpha.json"), withLabel("alpha", "master's new alpha"));
        Backend again(BackendConfig{dir.path(), "test-pane", "/bin/false", dir.filePath("no.sock")});
        QTRY_COMPARE(label(again.cards(), "alpha"), QString("Alpha"));
        QCOMPARE(label(again.cards(), "demos"), QString("🤖 demos"));
        QCOMPARE(Labels::clean("  a\tb \n c "), QString("a b c"));

        // An unreadable labels.json is reported and kept as .bad before
        // the first save, never silently overwritten.
        write(dir.filePath("labels.json"), "{\"alpha\": \"Alpha\", oops");
        Labels broken(dir.filePath("labels.json"));
        QVERIFY(!broken.loadError().isEmpty());
        QVERIFY(broken.set("beta", "B"));
        QFile bad(dir.filePath("labels.json.bad"));
        QVERIFY(bad.open(QIODevice::ReadOnly));
        QVERIFY(bad.readAll().contains("oops"));
        QCOMPARE(Labels(dir.filePath("labels.json")).get("beta"), QString("B"));
        QVERIFY(Labels(dir.filePath("labels.json")).loadError().isEmpty());
        QCOMPARE(Labels::clean(QString(100, 'x')).size(), 80);
    }

    void urlsBeforePunctuationStayLinks()
    {
        const QStringList cases = {
            "- **Watch:** http://127.0.0.1:8790/. The rest",
            "See https://example.com/a, then go",
            "(see https://example.com/b) and",
            "Open http://localhost:3000/x: it works",
            "Docs at https://example.com/c.",
            "Path /home/you/x/plan.md, and ~/Work/y/z.md.",
            "Run at http://127.0.0.1:8790/; logs in /tmp/x/y.log!",
        };
        const QStringList targets = {"http://127.0.0.1:8790/", "https://example.com/a", "https://example.com/b",
                                     "http://localhost:3000/x", "https://example.com/c", "/home/you/x/plan.md",
                                     "http://127.0.0.1:8790/"};
        for (int i = 0; i < cases.size(); ++i) {
            QStringList found;
            const QString md = Links::linkifyMarkdown(cases[i], &found);
            QVERIFY2(!found.isEmpty() && found.first() == targets[i], qPrintable(cases[i] + " -> " + found.join("|")));
            // In the rendered page too, as a link to exactly that target.
            const QString html = Links::markdownHtml(md, "#ff0000");
            QVERIFY2(html.contains("href=\"" + Links::href(targets[i]) + "\""), qPrintable(html));
            QStringList plainFound;
            Links::linkifyPlain(cases[i], &plainFound);
            QCOMPARE(plainFound.first(), targets[i]);
        }
    }

    // A fake herdr for master's resume: agents and workspaces from files in
    // its folder, every call logged to "calls".
    static QString keeperHerdr(const QString &d)
    {
        const QString path = d + "/herdr";
        write(path,
              "#!/bin/sh\n"
              "d=\"$(dirname \"$0\")\"\n"
              "echo \"$*\" >> \"$d/calls\"\n"
              "case \"$1 $2\" in\n"
              "  'agent list') if [ -f \"$d/foreign-master\" ]; then echo '{\"result\":{\"agents\":[{\"name\":\"master\",\"pane_id\":\"w2:p1\",\"cwd\":\"/srv/their-project\"}]}}'; "
              "elif [ -f \"$d/has-master\" ]; then echo '{\"result\":{\"agents\":[{\"name\":\"master\",\"pane_id\":\"w9:p1\"}]}}'; "
              "else echo '{\"result\":{\"agents\":[]}}'; fi ;;\n"
              "  'pane process-info') if [ -f \"$d/claude-in-$4\" ]; then echo '{\"result\":{\"process_info\":{\"foreground_processes\":[{\"name\":\"claude\",\"pid\":5}]}}}'; "
              "else echo '{\"result\":{\"process_info\":{\"foreground_processes\":[{\"name\":\"bash\",\"pid\":4}]}}}'; fi ;;\n"
              "  'workspace create') echo '{\"result\":{\"workspace\":{\"workspace_id\":\"w9\"},\"root_pane\":{\"pane_id\":\"w9:p1\"},\"tab\":{\"tab_id\":\"w9:t1\"}}}' ;;\n"
              "  'agent start') if [ -f \"$d/start-fails\" ]; then echo '{\"error\":{\"message\":\"claude exited\"}}'; exit 1; fi; "
              "touch \"$d/has-master\"; echo '{\"result\":{}}' ;;\n"
              "  'server '*|'server') sleep 30 ;;\n"
              "  *) echo '{\"result\":{}}' ;;\n"
              "esac\n");
        QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        return path;
    }
    static QStringList keeperCalls(const QString &d)
    {
        QFile f(d + "/calls");
        f.open(QIODevice::ReadOnly);
        return QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
    }

    void masterIsResumedWhenHerdrHasNone()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        const QString herdr = keeperHerdr(d);
        MasterKeeper::Config config{herdr, "master", "🎩 master", d, d + "/sessions", d + "/projects", d + "/master-session.json"};
        const QJsonArray noWorkspaces, noPanes;

        // Nothing known about master's session: a clear failure, no workspace.
        {
            MasterKeeper keeper(config);
            keeper.setEnabled(true);
            keeper.setGrace(10);
            QSignalSpy notices(&keeper, &MasterKeeper::notice);
            keeper.setTopology(true, {}, noWorkspaces, noPanes);
            QTRY_VERIFY(keeper.state().contains("can't be found"));
            QVERIFY(!keeperCalls(d).join(";").contains("workspace create"));
            QVERIFY(!notices.isEmpty());
        }
        // Found by its title when never seen running; remembered afterwards wins.
        QDir().mkpath(d + "/projects/" + Workspaces::projectSlug(d));
        write(d + "/projects/" + Workspaces::projectSlug(d) + "/sid-old.jsonl", "{\"type\":\"ai-title\",\"aiTitle\":\"Something else\"}\n");
        QTest::qWait(20);
        write(d + "/projects/" + Workspaces::projectSlug(d) + "/sid-title.jsonl", "{\"type\":\"ai-title\",\"aiTitle\":\"Herdr master session management\"}\n");
        {
            MasterKeeper keeper(config);
            QString cwd;
            QCOMPARE(keeper.lastSession(&cwd), QString("sid-title"));
            keeper.remember("sid-seen", d);
            QCOMPARE(keeper.lastSession(&cwd), QString("sid-title"));  // its conversation isn't there yet
            write(d + "/projects/" + Workspaces::projectSlug(d) + "/sid-seen.jsonl", "");
            QCOMPARE(keeper.lastSession(&cwd), QString("sid-seen"));
            QCOMPARE(cwd, d);
        }

        // Master present: nothing happens. Disabled: nothing happens.
        QFile::remove(d + "/calls");
        {
            MasterKeeper keeper(config);
            keeper.setEnabled(true);
            keeper.setGrace(10);
            keeper.setTopology(true, {{"master", "idle"}}, noWorkspaces, noPanes);
            MasterKeeper off(config);
            off.setGrace(10);
            off.setTopology(true, {}, noWorkspaces, noPanes);
            QTest::qWait(300);
            QVERIFY(keeperCalls(d).isEmpty());
        }

        // A master workspace where claude already runs (not named yet): left alone.
        const QJsonArray masterWs{QJsonObject{{"workspace_id", "wQ"}, {"label", "🎩 master"}}};
        const QJsonArray masterPanes{QJsonObject{{"pane_id", "wQ:p1"}, {"workspace_id", "wQ"}}};
        write(d + "/claude-in-wQ:p1", "");
        {
            MasterKeeper keeper(config);
            keeper.setEnabled(true);
            keeper.setGrace(10);
            QSignalSpy notices(&keeper, &MasterKeeper::notice);
            keeper.setTopology(true, {}, masterWs, masterPanes);
            QTRY_VERIFY(!notices.isEmpty());
            QVERIFY(notices.last().at(0).toString().contains("not starting another"));
            QTest::qWait(100);
            QVERIFY(!keeperCalls(d).join(";").contains("agent start"));
            QVERIFY(keeper.state().isEmpty());
        }
        // The same workspace without claude: master goes into its pane.
        QFile::remove(d + "/claude-in-wQ:p1");
        QFile::remove(d + "/calls");
        {
            MasterKeeper keeper(config);
            keeper.setEnabled(true);
            keeper.setGrace(10);
            QSignalSpy resumed(&keeper, &MasterKeeper::resumed);
            keeper.setTopology(true, {}, masterWs, masterPanes);
            QTRY_COMPARE(resumed.size(), 1);
            const QString calls = keeperCalls(d).join(";");
            QVERIFY(!calls.contains("workspace create"));
            QVERIFY(calls.contains("agent start master --kind claude --pane wQ:p1 --timeout 120000 -- --model opus --resume sid-seen"));
        }

        // Starting fails: the new workspace is closed, the reason shown, and
        // it isn't tried again for this server until Retry.
        QFile::remove(d + "/has-master");
        QFile::remove(d + "/calls");
        write(d + "/start-fails", "");
        {
            MasterKeeper keeper(config);
            keeper.setEnabled(true);
            keeper.setGrace(10);
            keeper.setTopology(true, {}, noWorkspaces, noPanes);
            QTRY_VERIFY(keeper.state().contains("claude exited"));
            QTRY_VERIFY(keeperCalls(d).contains("workspace close w9"));
            const int before = keeperCalls(d).size();
            keeper.setTopology(true, {}, noWorkspaces, noPanes);
            QTest::qWait(200);
            QCOMPARE(keeperCalls(d).size(), before);
            QFile::remove(d + "/start-fails");
            QSignalSpy resumed(&keeper, &MasterKeeper::resumed);
            keeper.retry();
            QTRY_COMPARE(resumed.size(), 1);
            QVERIFY(keeper.state().isEmpty());
        }
    }

    void mastersShippedPermissionsNeverAllowRunningOrTyping()
    {
        // Master reads other agents' output, which may carry injected text:
        // commands that run things, type into another agent or close
        // something always ask. Reading, relaying and starting agents don't.
        QFile f(QStringLiteral(SRCDIR "/../kit/master/.claude/settings.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject permissions = QJsonDocument::fromJson(f.readAll()).object()["permissions"].toObject();
        const QJsonArray allow = permissions["allow"].toArray();
        QVERIFY(allow.size() > 5);
        for (const auto &v : allow) {
            const QString rule = v.toString();
            for (const QString &bad : {"herdr pane:", "herdr agent:", "herdr workspace:", "herdr tab:", "pane run",
                                       "send-keys", "send-text", "attach", "close", "kill", "settings.json",
                                       "phone", "Bash(python3:", "Bash(*"})
                QVERIFY2(!rule.contains(bad), qPrintable(rule));
            if (rule.startsWith("Edit("))
                QVERIFY2(rule.contains("/cards/") || rule.endsWith("locks.json)"), qPrintable(rule));
        }
        QStringList ask;
        for (const auto &v : permissions["ask"].toArray())
            ask << v.toString();
        for (const QString &must : {"Bash(herdr pane run:*)", "Bash(herdr agent send-keys:*)", "Bash(herdr pane send-keys:*)",
                                    "Bash(herdr pane send-text:*)", "Bash(herdr pane close:*)", "Bash(herdr workspace close:*)"})
            QVERIFY2(ask.contains(must), qPrintable(must));
    }

    void firstRunSetsUpANewUserWithoutTouchingTheirOwnFiles()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        // What the package ships: master's folder, its skills inside.
        write(d + "/share/master/.claude/skills/herdr-master/SKILL.md", "master v1\n");
        write(d + "/share/master/.claude/skills/agent-naming/SKILL.md", "naming v1\n");
        write(d + "/share/master/CLAUDE.md", "folder v1\n");
        write(d + "/share/master/.claude/settings.json", "{}\n");
        Setup::Config config;
        config.shareDir = d + "/share";
        config.masterDir = d + "/home/.local/share/herdr-master/master";
        config.recordFile = d + "/home/.local/share/herdr-master/setup.json";
        config.version = "1";
        const QString skills = config.masterDir + "/.claude/skills";
        // The user already put their own agent-naming skill there.
        write(skills + "/agent-naming/SKILL.md", "my own naming\n");
        auto bytes = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<missing>");
        };
        // Not set up by the app: nothing happens at all.
        {
            Setup inactive(config);
            inactive.installFiles();
            QCOMPARE(inactive.claude(), QString("ok"));
            QVERIFY(!QFileInfo::exists(skills + "/herdr-master/SKILL.md"));
        }
        QVERIFY(Setup::markActive(config.recordFile, nullptr));
        config.active = true;
        {
            Setup setup(config);
            QSignalSpy notices(&setup, &Setup::notice);
            QVERIFY(setup.installFiles());
            QCOMPARE(bytes(skills + "/herdr-master/SKILL.md"), QByteArray("master v1\n"));
            QCOMPARE(bytes(skills + "/agent-naming/SKILL.md"), QByteArray("my own naming\n"));
            QCOMPARE(bytes(config.masterDir + "/CLAUDE.md"), QByteArray("folder v1\n"));
            QCOMPARE(bytes(config.masterDir + "/.claude/settings.json"), QByteArray("{}\n"));
            QCOMPARE(notices.size(), 1);
            QVERIFY(notices.first().at(0).toString().contains("agent-naming"));
        }
        // A new version: files the app wrote and nobody changed follow it;
        // one the user edited stays theirs.
        write(d + "/share/master/.claude/skills/herdr-master/SKILL.md", "master v2\n");
        write(d + "/share/master/CLAUDE.md", "folder v2\n");
        write(config.masterDir + "/CLAUDE.md", "folder v1, edited by the user\n");
        config.version = "2";
        {
            Setup setup(config);
            QSignalSpy notices(&setup, &Setup::notice);
            setup.installFiles();
            QCOMPARE(bytes(skills + "/herdr-master/SKILL.md"), QByteArray("master v2\n"));
            QCOMPARE(bytes(config.masterDir + "/CLAUDE.md"), QByteArray("folder v1, edited by the user\n"));
            QCOMPARE(bytes(skills + "/agent-naming/SKILL.md"), QByteArray("my own naming\n"));
            QCOMPARE(notices.size(), 1);
            // Said once per version, not on every launch.
            setup.installFiles();
            QCOMPARE(notices.size(), 1);
        }
        // A skill folder deleted by the user comes back.
        QDir(skills + "/herdr-master").removeRecursively();
        {
            Setup setup(config);
            setup.installFiles();
            QCOMPARE(bytes(skills + "/herdr-master/SKILL.md"), QByteArray("master v2\n"));
        }
        // Nothing went into the user's own ~/.claude.
        QVERIFY(!QFileInfo::exists(d + "/home/.claude"));

        // Claude Code's state: only loggedIn is read; trust per folder.
        bool known = false;
        QVERIFY(Setup::loggedIn(R"({"loggedIn": true, "email": "x"})", &known) && known);
        QVERIFY(!Setup::loggedIn(R"({"loggedIn": false})", &known) && known);
        QVERIFY(!Setup::loggedIn("Error: something", &known) && !known);
        // A warning line before the JSON, text after it.
        QVERIFY(Setup::loggedIn("Warning: {odd} config\n{\"loggedIn\": true}\ntrailing", &known) && known);
        write(d + "/claude.json", QString(R"({"projects": {"%1": {"hasTrustDialogAccepted": true}, "/other": {}}})")
                                      .arg(config.masterDir).toUtf8());
        QVERIFY(Setup::trusted(d + "/claude.json", config.masterDir));
        QVERIFY(!Setup::trusted(d + "/claude.json", "/other"));
        QVERIFY(!Setup::trusted(d + "/none.json", config.masterDir));
        // Trust given to a folder above holds (Claude Code asks nothing then).
        write(d + "/parent.json", QString(R"({"projects": {"%1": {"hasTrustDialogAccepted": true}}})").arg(d + "/home").toUtf8());
        QVERIFY(Setup::trusted(d + "/parent.json", config.masterDir));
        QVERIFY(!Setup::trusted(d + "/parent.json", d + "/elsewhere"));

        // The whole check, with a fake claude: logged out, then in but the
        // folder not trusted, then ready.
        const QString claude = d + "/claude";
        write(claude, QString("#!/bin/sh\ncat '%1/auth'\n").arg(d).toUtf8());
        QFile::setPermissions(claude, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        config.claude = claude;
        config.claudeConfig = d + "/claude2.json";
        write(d + "/auth", R"({"loggedIn": false})");
        Setup setup(config);
        setup.check();
        QTRY_COMPARE(setup.claude(), QString("login"));
        write(d + "/auth", R"({"loggedIn": true})");
        setup.check();
        QTRY_COMPARE(setup.claude(), QString("trust"));
        QVERIFY(QFile::copy(d + "/claude.json", d + "/claude2.json"));
        setup.check();
        QTRY_COMPARE(setup.claude(), QString("ok"));
        QVERIFY(setup.ready());
        // No claude at all.
        config.claude = d + "/no-claude";
        Setup missing(config);
        missing.check();
        QTRY_COMPARE(missing.claude(), QString("missing"));
        // The package's files missing: said, and master isn't started.
        config.claude = claude;
        config.shareDir = d + "/no-share";
        Setup noFiles(config);
        QVERIFY(!noFiles.installFiles());
        QCOMPARE(noFiles.claude(), QString("files"));
        QVERIFY(!noFiles.ready());
        noFiles.check();
        QTest::qWait(300);
        QCOMPARE(noFiles.claude(), QString("files"));
    }

    void aNewUsersFirstMasterIsStartedFresh()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        const QString herdr = keeperHerdr(d);
        MasterKeeper::Config config{herdr, "master", "🎩 master", d, d + "/sessions", d + "/projects", d + "/master-session.json"};
        const QJsonArray none;
        MasterKeeper keeper(config);
        keeper.setEnabled(true);
        keeper.setGrace(10);
        keeper.setFresh(d + "/masterdir", "Load the herdr-master skill.");
        // "Set up Claude" ran claude in master's folder first and left a
        // conversation there: that one isn't master's.
        QDir().mkpath(d + "/projects/" + Workspaces::projectSlug(d + "/masterdir"));
        write(d + "/projects/" + Workspaces::projectSlug(d + "/masterdir") + "/sid-setup.jsonl", "");
        QVERIFY(keeper.lastSession(nullptr).isEmpty());
        QTest::qWait(1100);  // the start comes later than that file
        QSignalSpy started(&keeper, &MasterKeeper::started);
        QSignalSpy resumed(&keeper, &MasterKeeper::resumed);
        // Claude Code not set up yet: it waits, quietly.
        keeper.setTopology(true, {}, none, none);
        QTest::qWait(200);
        QVERIFY(!keeperCalls(d).join(";").contains("workspace create"));
        QVERIFY(keeper.state().isEmpty());
        // Ready: a fresh master in its own folder, with the prompt.
        keeper.setFreshReady(true);
        QTRY_COMPARE(started.size(), 1);
        QCOMPARE(resumed.size(), 0);
        const QString calls = keeperCalls(d).join(";");
        QVERIFY2(calls.contains("workspace create --cwd " + d + "/masterdir --label 🎩 master --no-focus"), qPrintable(calls));
        QVERIFY(calls.contains("agent start master --kind claude --pane w9:p1 --timeout 120000 -- --model opus Load the herdr-master skill."));
        QVERIFY(QFileInfo(d + "/masterdir").isDir());
        QVERIFY(keeper.state().isEmpty());

        // Once master has a session to resume, that's what happens: no new one,
        // even if its id was never saved (any conversation in its folder is master's).
        QFile::remove(d + "/has-master");
        QFile::remove(d + "/calls");
        QDir().mkpath(d + "/projects/" + Workspaces::projectSlug(d + "/masterdir"));
        write(d + "/projects/" + Workspaces::projectSlug(d + "/masterdir") + "/sid-1.jsonl", "");
        QString where;
        QCOMPARE(keeper.lastSession(&where), QString("sid-1"));
        QCOMPARE(where, d + "/masterdir");
        keeper.setTopology(false, {}, none, none);
        keeper.setOutage(0);
        keeper.setTopology(true, {}, none, none);
        QTRY_COMPARE(resumed.size(), 1);
        QVERIFY(keeperCalls(d).join(";").contains("-- --model opus --resume sid-1"));
        QCOMPARE(started.size(), 1);
    }

    void aUsersOwnAgentNamedMasterIsLeftAlone()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        const QString herdr = keeperHerdr(d);
        MasterKeeper::Config config{herdr, "master", "🎩 master", d, d + "/sessions", d + "/projects", d + "/master-session.json"};
        // The friend's herdr: their own "master" agent, and their own
        // workspace labelled like ours, with claude running in it.
        write(d + "/foreign-master", "");
        write(d + "/claude-in-w2:p1", "");
        const QJsonArray workspaces{QJsonObject{{"workspace_id", "w2"}, {"label", "🎩 master"}}};
        const QJsonArray panes{QJsonObject{{"pane_id", "w2:p1"}, {"workspace_id", "w2"}}};
        MasterKeeper keeper(config);
        keeper.setEnabled(true);
        keeper.setGrace(10);
        keeper.setFresh(d + "/masterdir", "Load the herdr-master skill.");
        // Messages wait from the very start: no master of the app's yet.
        QVERIFY(keeper.holdsMessages());
        QSignalSpy started(&keeper, &MasterKeeper::started);
        // Seen for what it is even before Claude Code is set up: said,
        // nothing started, nothing sent to theirs.
        keeper.setTopology(true, {{"master", "working"}}, workspaces, panes);
        QTRY_VERIFY(keeper.conflict());
        QVERIFY(keeper.holdsMessages());
        keeper.setFreshReady(true);
        QVERIFY(keeper.state().contains("/srv/their-project"));
        // Its session isn't taken for master's either.
        keeper.remember("their-session", "/srv/their-project");
        QVERIFY(!QFileInfo::exists(d + "/master-session.json"));
        QTest::qWait(200);
        QCOMPARE(started.size(), 0);
        for (const QString &call : keeperCalls(d))
            QVERIFY2(call.startsWith("agent list"), qPrintable(call));

        // An outbox held for it keeps the message until it's ours.
        QDir().mkpath(d + "/state");
        Outbox outbox(d + "/state/outbox.jsonl", herdr, "master");
        outbox.setHeld(true);
        OutboxEntry entry;
        entry.message = "[dashboard] hello";
        QVERIFY(!outbox.enqueue(entry).isEmpty());
        QTest::qWait(300);
        for (const QString &call : keeperCalls(d))
            QVERIFY2(!call.startsWith("agent prompt"), qPrintable(call));

        // They rename theirs: the app starts its own master in a new
        // workspace (never in their "🎩 master" one), and the queue goes out.
        QFile::remove(d + "/foreign-master");
        keeper.setTopology(true, {{"other", "working"}}, workspaces, panes);
        QTRY_COMPARE(started.size(), 1);
        QVERIFY(!keeper.conflict());
        QVERIFY(!keeper.holdsMessages());  // the app's own master now
        const QString calls = keeperCalls(d).join(";");
        QVERIFY2(calls.contains("workspace create --cwd " + d + "/masterdir"), qPrintable(calls));
        QVERIFY2(!calls.contains("--pane w2:p1"), qPrintable(calls));
        outbox.setHeld(false);
        QTRY_VERIFY(keeperCalls(d).join(";").contains("agent prompt master [dashboard] hello"));
    }

    void herdrAndClaudeAreFoundWhereverTheUserInstalledThem()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        auto tool = [](const QString &path, const QByteArray &body) {
            write(path, body);
            QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        };
        // Not on PATH: herdr from cargo, claude from the native installer.
        tool(d + "/home/.cargo/bin/herdr", "#!/bin/sh\necho herdr 0.9.4\n");
        tool(d + "/home/.local/bin/claude", "#!/bin/sh\n");
        const QByteArray path = qgetenv("PATH");
        qputenv("PATH", QFile::encodeName(d + "/empty"));
        QCOMPARE(Setup::findTool("herdr", d + "/home"), d + "/home/.cargo/bin/herdr");
        QCOMPARE(Setup::findTool("claude", d + "/home"), d + "/home/.local/bin/claude");
        QCOMPARE(Setup::findTool("no-such-tool-xyz", d + "/home"), QString());
        // mise's command wrappers (where mise puts a tool installed with it).
        tool(d + "/home/.local/share/mise/command-wrappers/bin/tailscale", "#!/bin/sh\n");
        QCOMPARE(Setup::findTool("tailscale", d + "/home"), d + "/home/.local/share/mise/command-wrappers/bin/tailscale");
        qputenv("PATH", path);
        // Only the user's shell knows (mise activated in .bashrc): its noise is ignored.
        tool(d + "/shell", QString("#!/bin/sh\necho 'welcome!'\necho %1/home/.cargo/bin/herdr\necho /nonexistent/claude\n")
                               .arg(d).toUtf8());
        const QByteArray shell = qgetenv("SHELL");
        qputenv("SHELL", QFile::encodeName(d + "/shell"));
        const auto found = Setup::shellLookup({"herdr", "claude"});
        qputenv("SHELL", shell);
        QCOMPARE(found.value("herdr"), d + "/home/.cargo/bin/herdr");
        QVERIFY(!found.contains("claude"));
        // Versions.
        QVERIFY(Setup::versionAtLeast("herdr 0.9.5", "0.9.5"));
        QVERIFY(Setup::versionAtLeast("herdr 0.10.0 (abc)", "0.9.5"));
        QVERIFY(!Setup::versionAtLeast("herdr 0.9.4", "0.9.5"));
        QVERIFY(!Setup::versionAtLeast("garbage", "0.9.5"));

        // In the app: no herdr at all -> "noherdr", and the install offers
        // only what's missing; an old one -> a warning, not a block.
        tool(d + "/claude", "#!/bin/sh\necho '{\"loggedIn\": true}'\n");
        write(d + "/share/master/.claude/skills/herdr-master/SKILL.md", "x\n");
        Setup::Config config;
        config.active = true;
        config.shareDir = d + "/share";
        config.masterDir = d + "/masterdir";
        config.recordFile = d + "/setup.json";
        config.claude = d + "/claude";
        config.claudeConfig = d + "/claude.json";
        config.herdr = d + "/no-herdr";
        config.terminal = {d + "/term"};
        tool(d + "/term", "#!/bin/sh\necho \"$@\" > \"$(dirname \"$0\")/term.log\"\n");
        {
            Setup setup(config);
            setup.check();
            QTRY_COMPARE(setup.claude(), QString("noherdr"));
            QCOMPARE(setup.missingPackages(), QStringList{"herdr"});
            QVERIFY(!setup.ready());
            QVERIFY(setup.installMissing());
            QTRY_VERIFY(QFileInfo::exists(d + "/term.log"));
            QFile log(d + "/term.log");
            QVERIFY(log.open(QIODevice::ReadOnly));
            const QString line = QString::fromUtf8(log.readAll());
            QVERIFY2(line.contains("sudo pacman -S --needed") && line.trimmed().endsWith("herdr"), qPrintable(line));
        }
        config.herdr = d + "/home/.cargo/bin/herdr";
        {
            Setup setup(config);
            setup.check();
            QTRY_COMPARE(setup.claude(), QString("trust"));
            QVERIFY(setup.warning().contains("0.9.4"));
            QVERIFY(setup.missingPackages().isEmpty());
        }
        // The user's own settings skip prompts: said (and their file untouched).
        const QByteArray theirs = R"({"permissions": {"defaultMode": "bypassPermissions"}})";
        write(d + "/settings.json", theirs);
        config.claudeSettings = d + "/settings.json";
        {
            Setup setup(config);
            setup.check();
            QTRY_COMPARE(setup.claude(), QString("trust"));
            QVERIFY(setup.warning().contains("skip permission prompts"));
        }
        QFile again(d + "/settings.json");
        QVERIFY(again.open(QIODevice::ReadOnly));
        QCOMPARE(again.readAll(), theirs);
    }

    void theStoriesFolderIsPickedInTheApp()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        QDir().mkpath(d + "/proj/stories");
        write(d + "/proj/stories/S-0001-a.md", "---\nid: S-0001\ntitle: A\nstatus: todo\n---\n");
        write(d + "/settings.json", "{\"other\": 1}");
        // Nothing picked: no folder, and it says so.
        Stories stories({Stories::savedFolder(d + "/settings.json"), d, "/bin/false", d + "/settings.json"});
        QVERIFY(!stories.available());
        QCOMPARE(stories.folder(), QString());
        QVERIFY(stories.folderPicked());
        QVERIFY(!stories.setFolder(d + "/nope").isEmpty());
        QVERIFY(!stories.setFolder("relative/path").isEmpty());
        QCOMPARE(stories.setFolder(d + "/proj/stories/"), QString());
        QVERIFY(stories.available());
        QCOMPARE(stories.items().size(), 1);
        // Kept, with the file's other settings.
        QCOMPARE(Stories::savedFolder(d + "/settings.json"), d + "/proj/stories");
        QFile f(d + "/settings.json");
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(f.readAll()).object()["other"].toInt(), 1);
        f.close();
        // Turned off again.
        QCOMPARE(stories.setFolder(""), QString());
        QVERIFY(!stories.available());
        QCOMPARE(Stories::savedFolder(d + "/settings.json"), QString());
        // A folder given by HERDR_MASTER_STORIES can't be changed here.
        Stories fixed({d + "/proj/stories", d, "/bin/false"});
        QVERIFY(!fixed.folderPicked());
        QVERIFY(!fixed.setFolder("").isEmpty());
        QVERIFY(fixed.available());
    }

    void masterIsNeverResumedTwice()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        const QString herdr = keeperHerdr(d);
        QDir().mkpath(d + "/sessions");
        QDir().mkpath(d + "/projects/" + Workspaces::projectSlug(d));
        write(d + "/projects/" + Workspaces::projectSlug(d) + "/sid-live.jsonl", "");
        MasterKeeper::Config config{herdr, "master", "🎩 master", d, d + "/sessions", d + "/projects", d + "/master-session.json"};
        const QJsonArray none;

        // The session already runs somewhere (a live pid's session file says
        // so): herdr not knowing it as master doesn't matter.
        {
            MasterKeeper keeper(config);
            keeper.remember("sid-live", d);
            write(d + "/sessions/" + QString::number(QCoreApplication::applicationPid()) + ".json",
                  R"({"sessionId":"sid-live","cwd":"/"})");
            QCOMPARE(keeper.runningSession("sid-live"), qint64(QCoreApplication::applicationPid()));
            keeper.setEnabled(true);
            keeper.setGrace(10);
            QSignalSpy notices(&keeper, &MasterKeeper::notice);
            keeper.setTopology(true, {}, none, none);
            QTRY_VERIFY(!notices.isEmpty() && notices.last().at(0).toString().contains("not starting it twice"));
            QTest::qWait(100);
            QVERIFY(!keeperCalls(d).join(";").contains("workspace create"));
            QFile::remove(d + "/sessions/" + QString::number(QCoreApplication::applicationPid()) + ".json");
        }
        // A remembered session whose conversation is gone: the title scan instead.
        {
            MasterKeeper keeper(config);
            keeper.remember("sid-gone", d);
            write(d + "/projects/" + Workspaces::projectSlug(d) + "/sid-t.jsonl", "{\"type\":\"ai-title\",\"aiTitle\":\"Herdr master x\"}\n");
            QCOMPARE(keeper.lastSession(nullptr), QString("sid-t"));
            keeper.remember("sid-live", d);
        }

        // What runs in master's workspace can't be told: no resume, a reason.
        write(d + "/pi-fails", "");
        write(herdr, QString::fromUtf8([&] { QFile f(herdr); f.open(QIODevice::ReadOnly); return f.readAll(); }())
                         .replace("  'pane process-info')", "  'pane process-info') [ -f \"$d/pi-fails\" ] && { echo '{\"error\":{\"message\":\"timed out\"}}'; exit 1; }; ") .toUtf8());
        const QJsonArray ws{QJsonObject{{"workspace_id", "wQ"}, {"label", "🎩 master"}}};
        const QJsonArray panes{QJsonObject{{"pane_id", "wQ:p1"}, {"workspace_id", "wQ"}}};
        QFile::remove(d + "/calls");
        {
            MasterKeeper keeper(config);
            keeper.setEnabled(true);
            keeper.setGrace(10);
            keeper.setTopology(true, {}, ws, panes);
            QTRY_VERIFY(keeper.state().contains("Can't tell what runs"));
            QVERIFY(!keeperCalls(d).join(";").contains("agent start"));
        }
        QFile::remove(d + "/pi-fails");

        // An agent list without agents: looked at again, then a reason; never a resume.
        write(d + "/bad-list", "");
        write(herdr, QString::fromUtf8([&] { QFile f(herdr); f.open(QIODevice::ReadOnly); return f.readAll(); }())
                         .replace("  'agent list')", "  'agent list') [ -f \"$d/bad-list\" ] && { echo '{\"result\":{}}'; exit 0; }; ").toUtf8());
        QFile::remove(d + "/calls");
        {
            MasterKeeper keeper(config);
            keeper.setEnabled(true);
            keeper.setGrace(10);
            keeper.setTopology(true, {}, none, none);
            QTRY_VERIFY(keeper.state().contains("Can't tell whether master is running"));
            QCOMPARE(keeperCalls(d).count("agent list"), 3);
            QVERIFY(!keeperCalls(d).join(";").contains("workspace create"));
            // Retry while herdr is down says it waits for herdr.
            keeper.setTopology(false, {}, none, none);
            QVERIFY(keeper.state().isEmpty());
            keeper.retry();
            QVERIFY(keeper.state().contains("will be resumed when it is"));
        }
        QFile::remove(d + "/bad-list");

        // Failed once: a brief herdr hiccup doesn't bring a second try; a
        // real outage (a new server) does.
        write(d + "/start-fails", "");
        QFile::remove(d + "/calls");
        {
            MasterKeeper keeper(config);
            keeper.setEnabled(true);
            keeper.setGrace(10);
            keeper.setOutage(300);
            keeper.setTopology(true, {}, none, none);
            QTRY_VERIFY(keeper.state().contains("Could not resume"));
            QVERIFY(keeper.state().contains("closed again"));
            const int starts = keeperCalls(d).count("agent start master --kind claude --pane w9:p1 --timeout 120000 -- --model opus --resume sid-live");
            QCOMPARE(starts, 1);
            keeper.setTopology(false, {}, none, none);
            keeper.setTopology(true, {}, none, none);
            QTest::qWait(200);
            QCOMPARE(keeperCalls(d).count("agent start master --kind claude --pane w9:p1 --timeout 120000 -- --model opus --resume sid-live"), 1);
            keeper.setTopology(false, {}, none, none);
            QTest::qWait(400);
            keeper.setTopology(true, {}, none, none);
            QTRY_COMPARE(keeperCalls(d).count("agent start master --kind claude --pane w9:p1 --timeout 120000 -- --model opus --resume sid-live"), 2);
        }
    }

    void notificationsAnswerLikeTheCard()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        QDir().mkpath(d + "/cards");
        const QString qs = R"([{"id":"q1","text":"Ship it?","kind":"single","options":[{"id":"yes","label":"Yes"},{"id":"no","label":"No"},{"id":"later","label":"Later"},{"id":"never","label":"Never"}]},{"id":"q2","text":"Why?","kind":"text"}])";
        write(d + "/cards/gpu.json", card("gpu", "needs_you", "2026-12-04T10:00:00Z", qs));
        write(d + "/cards/web.json", card("web", "working", "2026-12-04T10:00:00Z"));
        FakeSink sink;
        BackendConfig config{d, "test-pane", fakeHerdr(d), d + "/no.sock"};
        config.notifySink = &sink;
        {
            Backend backend(config);
            backend.notifier()->setTiming(10, 0);
            backend.start();
            QTRY_COMPARE(sink.shown.size(), 1);
            const auto n = sink.shown.first();
            QCOMPARE(n.summary, QString("gpu needs you"));
            QVERIFY(n.body.startsWith("Ship it?"));
            QVERIFY(n.body.contains("+1 more"));
            // Three option buttons at most, plus a click on the body.
            QCOMPARE(n.actions, (QStringList{"default", "Show", "o1", "Yes", "o2", "No", "o3", "Later"}));
            QSignalSpy notices(&backend, &Backend::notice);
            // A note drafted on the card goes along, as Submit would send it.
            backend.setDraft("gpu/q1", "because Friday");
            // The option's words changed since it was shown: refused.
            QVERIFY(!backend.answerFromNotification("gpu", "q1", "no", "Nope"));
            QVERIFY(!QFile::exists(d + "/outbox.jsonl") || lines(d + "/outbox.jsonl").isEmpty());
            sink.click(n.id, "o2");
            // Exactly what the card's Submit sends for that pick.
            Protocol::Answer a;
            a.question = "q1";
            a.answer = QStringList{"no"};
            a.text = "because Friday";
            QList<QJsonObject> out;
            for (const auto &o : lines(d + "/outbox.jsonl"))
                if (o.contains("message"))
                    out << o;
            QCOMPARE(out.size(), 1);
            QCOMPARE(out.first()["message"].toString(), Protocol::batchMessage("gpu", {a}));
            QCOMPARE(backend.questionState("gpu", "q1"), QString("pending"));
            QCOMPARE(backend.draft("gpu/q1"), QString());
            QVERIFY(!notices.isEmpty() && notices.last().at(0).toString().contains("Answered gpu: No"));
            // A second click (the same notification again) sends nothing more.
            QVERIFY(!backend.answerFromNotification("gpu", "q1", "yes"));
            QCOMPARE(lines(d + "/outbox.jsonl").size(), 1);
            // q2 is still open: that's news now (its own notification).
            QTRY_COMPARE(sink.shown.size(), 2);
            QVERIFY(sink.shown.last().body.startsWith("Why?"));
        }
        // A restart doesn't show it again.
        {
            Backend backend(config);
            backend.notifier()->setTiming(10, 0);
            backend.start();
            QTest::qWait(600);
            QCOMPARE(sink.shown.size(), 2);
            // Two more at once: one notification for both.
            write(d + "/cards/web.json", card("web", "needs_you", "2026-12-04T10:01:00Z", R"([{"id":"w1","text":"Deploy?","kind":"confirm","options":[{"id":"go","label":"Go"}]}])"));
            write(d + "/cards/doc.json", card("doc", "needs_you", "2026-12-04T10:01:00Z", R"([{"id":"d1","text":"Pick","kind":"multi","options":[{"id":"a","label":"A"}]}])"));
            QTRY_COMPARE(sink.shown.size(), 3);
            QCOMPARE(sink.shown.last().summary, QString("2 agents need you"));
            QVERIFY(sink.shown.last().body.contains("web needs you") && sink.shown.last().body.contains("doc needs you"));
            const uint group = sink.shown.last().id;
            // Dealt with in the app: the notification is taken back once
            // both are.
            write(d + "/cards/web.json", card("web", "done", "2026-12-04T10:02:00Z"));
            QTest::qWait(500);
            QVERIFY(!sink.closedIds.contains(group));
            write(d + "/cards/doc.json", card("doc", "done", "2026-12-04T10:02:00Z"));
            QTRY_VERIFY(sink.closedIds.contains(group));
            // Off, Do Not Disturb, or the window has the focus: nothing shown
            // (and not shown later either).
            backend.setNotifications(false);
            write(d + "/cards/doc.json", card("doc", "needs_you", "2026-12-04T10:03:00Z", R"([{"id":"d2","text":"?","kind":"text"}])"));
            QTest::qWait(500);
            backend.setNotifications(true);
            QTest::qWait(300);
            QCOMPARE(sink.shown.size(), 3);
            sink.dnd = true;
            write(d + "/cards/doc.json", card("doc", "needs_you", "2026-12-04T10:04:00Z", R"([{"id":"d3","text":"?","kind":"text"}])"));
            QTest::qWait(500);
            QCOMPARE(sink.shown.size(), 3);
            sink.dnd = false;
            backend.setWindowActive(true);
            write(d + "/cards/doc.json", card("doc", "needs_you", "2026-12-04T10:05:00Z", R"([{"id":"d4","text":"?","kind":"text"}])"));
            QTest::qWait(500);
            QCOMPARE(sink.shown.size(), 3);
        }
        // The setting is kept.
        {
            Backend backend(config);
            QVERIFY(backend.notifications());
            backend.setNotifications(false);
        }
        {
            Backend backend(config);
            QVERIFY(!backend.notifications());
        }
    }

    void notifierWaitsBetweenNotifications()
    {
        QTemporaryDir dir;
        FakeSink sink;
        Notifier n(&sink, dir.path() + "/notified.json");
        n.setTiming(10, 400, 300, 100);
        NotifyItem a{"blocked:a", "a", "a is blocked", "b", {}, true};
        NotifyItem b{"blocked:b", "b", "b is blocked", "b", {}, true};
        n.update({a}, true);
        QTRY_COMPARE(sink.shown.size(), 1);
        QVERIFY(sink.shown.first().actions.contains("herdr"));
        QSignalSpy herdr(&n, &Notifier::openInHerdr);
        sink.click(sink.shown.first().id, "herdr");
        QCOMPARE(herdr.size(), 1);
        QCOMPARE(herdr.first().at(0).toString(), QString("a"));
        n.update({a, b}, true);
        QTest::qWait(150);
        QCOMPARE(sink.shown.size(), 1);  // waits out the gap
        QTRY_COMPARE(sink.shown.size(), 2);
        // herdr down: blocked agents aren't forgotten (no repeat when it's back).
        n.update({}, false);
        n.update({a, b}, true);
        QTest::qWait(600);
        QCOMPARE(sink.shown.size(), 2);
        // Do Not Disturb holds it; when it ends, it goes out (if still waiting).
        sink.dnd = true;
        NotifyItem c{"blocked:c", "c", "c is blocked", "b", {}, true};
        n.update({a, b, c}, true);
        QTest::qWait(600);
        QCOMPARE(sink.shown.size(), 2);
        sink.dnd = false;
        QTRY_COMPARE(sink.shown.size(), 3);
        QCOMPARE(sink.shown.last().summary, QString("c is blocked"));
        // The server not answering (just after login): tried again.
        sink.failNext = 2;
        NotifyItem e{"blocked:e", "e", "e is blocked", "b", {}, true};
        n.update({a, b, c, e}, true);
        QTRY_VERIFY_WITH_TIMEOUT(sink.shown.size() == 4, 5000);
        QCOMPARE(sink.shown.last().summary, QString("e is blocked"));
        // Someone else's notification: ignored.
        QSignalSpy shows(&n, &Notifier::show);
        sink.click(4242, "default");
        QCOMPARE(shows.size(), 0);
    }

    void locksShowWhatIsLiveAndUntilWhen()
    {
        QTemporaryDir dir;
        const QString f = dir.path() + "/locks.json";
        Locks locks(f);
        QVERIFY(locks.locks().isEmpty());
        QVERIFY(locks.error().isEmpty());
        const QDateTime now = QDateTime::currentDateTime();
        write(f, QString(R"([{"id":"s","owner":"sim","what":"🧪 sim run live, staging locked","until":"%1","created_at":"%2"},
                             {"id":"o","owner":"web","what":"old","until":"%3"},
                             {"id":"ancient","what":"gone","until":"%4"},
                             {"id":"bad","what":"x"}])")
                     .arg(now.addSecs(600).toString(Qt::ISODate), now.toString(Qt::ISODate),
                          now.addSecs(-60).toString(Qt::ISODate), now.addDays(-1).toString(Qt::ISODate))
                     .toUtf8());
        QTRY_COMPARE(locks.locks().size(), 2);
        const QVariantMap live = locks.locks().first().toMap();
        QCOMPARE(live["id"].toString(), QString("s"));
        QVERIFY(!live["expired"].toBool());
        QCOMPARE(live["until"].toLongLong() / 1000, now.addSecs(600).toSecsSinceEpoch());
        QVERIFY(locks.locks().last().toMap()["expired"].toBool());
        QVERIFY(locks.error().contains("bad"));
        // {"locks": [...]} works too; ending makes it expired on its own.
        write(f, QString(R"({"locks":[{"id":"q","what":"quick","until":"%1"}]})").arg(now.addMSecs(1500).toString(Qt::ISODateWithMs)).toUtf8());
        QTRY_COMPARE(locks.locks().size(), 1);
        QVERIFY(!locks.locks().first().toMap()["expired"].toBool());
        QTRY_VERIFY_WITH_TIMEOUT(locks.locks().first().toMap()["expired"].toBool(), 4000);
        write(f, "not json");
        QTRY_VERIFY(locks.error().contains("isn't valid JSON"));
        QCOMPARE(locks.locks().size(), 1);  // the last good list stays
        QFile::remove(f);
        QTRY_VERIFY(locks.locks().isEmpty() && locks.error().isEmpty());
    }

    void updaterOffersANewerUserBuild()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        auto setTime = [](const QString &path, qint64 secs) {
            struct utimbuf t{time_t(secs), time_t(secs)};
            utime(QFile::encodeName(path).constData(), &t);
        };
        write(d + "/running", "old");
        setTime(d + "/running", 1000000);
        // The very file that runs: nothing to offer.
        {
            Updater u(d + "/running", d + "/build.json", d + "/running");
            QVERIFY(!u.available());
        }
        // A copy of the build that runs (installed from it): not an update.
        write(d + "/copy", "old");
        setTime(d + "/copy", 2000000);
        {
            Updater u(d + "/copy", d + "/build.json", d + "/running");
            QVERIFY(!u.available());
        }
        // Older than what runs: nothing either.
        write(d + "/bin", "#!/bin/sh\n[ \"$1\" = --self-test ] && exit 3\necho \"$@\" > \"$(dirname \"$0\")/started\"\n");
        QFile::setPermissions(d + "/bin", QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        setTime(d + "/bin", 900000);
        Updater u(d + "/bin", d + "/build.json", d + "/running");
        QVERIFY(!u.available());
        write(d + "/build.json", R"({"version":"0.8.0","commit":"abc1234"})");
        setTime(d + "/bin", 2000000);
        u.check();
        QVERIFY(u.available());
        QCOMPARE(u.version(), QString("0.8.0 (abc1234)"));
        // Running from the user path itself, then replaced there: an update.
        {
            write(d + "/self", "v1");
            setTime(d + "/self", 1000000);
            Updater self(d + "/self", d + "/build.json", d + "/self");
            QVERIFY(!self.available());
            QFile::remove(d + "/self");
            write(d + "/self", "v1");  // same bytes, new file
            QFile::setPermissions(d + "/self", QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            setTime(d + "/self", 3000000);
            self.check();
            QVERIFY(self.available());
        }
        // A build that fails --version isn't started.
        QSignalSpy quit(&u, &Updater::quitRequested);
        QSignalSpy notices(&u, &Updater::notice);
        u.relaunch();
        QTRY_COMPARE(notices.size(), 1);
        QVERIFY(notices.first().at(0).toString().contains("self-test exited 3"));
        QCOMPARE(quit.size(), 0);
        QVERIFY(!u.relaunching());
        QVERIFY(!QFile::exists(d + "/started"));
        // One that works: started with --relaunched, and this one quits.
        write(d + "/bin", "#!/bin/sh\n[ \"$1\" = --self-test ] && exit 0\necho \"$@\" > \"$(dirname \"$0\")/started\"\n");
        u.relaunch();
        QTRY_COMPARE(quit.size(), 1);
        QTRY_VERIFY(QFile::exists(d + "/started"));
        QFile started(d + "/started");
        QVERIFY(started.open(QIODevice::ReadOnly));
        QCOMPARE(started.readAll().trimmed(), QByteArray("--relaunched"));
    }

    void backendResumesMasterAndTellsIt()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        const QString herdr = keeperHerdr(d);
        write(d + "/master-session.json", R"({"session_id":"sid-7","cwd":"/"})");
        QDir().mkpath(d + "/projects/-");
        QDir().mkpath(d + "/sessions");
        write(d + "/projects/-/sid-7.jsonl", "");
        QLocalServer server;
        QVERIFY(server.listen(d + "/herdr.sock"));
        BackendConfig config{d, "test-pane", herdr, d + "/herdr.sock"};
        config.claudeSessions = d + "/sessions";
        config.claudeProjects = d + "/projects";
        config.resumeMaster = true;
        Backend backend(config);
        backend.keeper()->setGrace(20);
        backend.start();
        QTRY_VERIFY_WITH_TIMEOUT(keeperCalls(d).join(";").contains("agent start master"), 10000);
        const QString calls = keeperCalls(d).join(";");
        QVERIFY(calls.contains("workspace create --cwd / --label 🎩 master --no-focus"));
        QVERIFY(calls.contains("tab rename w9:t1 🎩 master"));
        QVERIFY(calls.contains("-- --model opus --resume sid-7"));
        QTRY_VERIFY([&] {
            for (const auto &o : lines(d + "/outbox.jsonl"))
                if (o["message"].toString() == "[dashboard] action=master_resumed")
                    return true;
            return false;
        }());
    }

    void startButtonUsesTheServiceElseHerdr()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        const QString herdr = keeperHerdr(d);
        write(d + "/systemctl", "#!/bin/sh\necho \"$*\" >> \"$(dirname \"$0\")/calls\"\n[ -f \"$(dirname \"$0\")/no-unit\" ] && { echo 'Unit herdr-server.service not found.' >&2; exit 5; }\nexit 0\n");
        QFile::setPermissions(d + "/systemctl", QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        BackendConfig config{d, "test-pane", herdr, d + "/no.sock"};
        config.systemctl = d + "/systemctl";
        {
            // A server that answers (even if listing fails): Start does nothing.
            QLocalServer live;
            QVERIFY(live.listen(d + "/live.sock"));
            BackendConfig up = config;
            up.socketPath = d + "/live.sock";
            Backend backend(up);
            backend.start();
            QTest::qWait(300);
            QVERIFY(!backend.serverDown());
            backend.startServer();
            QVERIFY(!backend.serverStarting());
            QVERIFY(!keeperCalls(d).join(";").contains("herdr-server"));
        }
        {
            Backend backend(config);
            backend.start();
            QTRY_VERIFY(backend.serverDown());
            backend.startServer();
            QVERIFY(backend.serverStarting());
            backend.startServer();  // a second click while starting does nothing
            QTRY_VERIFY(keeperCalls(d).contains("--user start herdr-server.service"));
            QCOMPARE(keeperCalls(d).count("--user start herdr-server.service"), 1);
            QTest::qWait(200);
            QVERIFY(!keeperCalls(d).contains("server"));
        }
        // No unit: herdr itself, and the notice says why.
        QFile::remove(d + "/calls");
        write(d + "/no-unit", "");
        Backend backend(config);
        backend.start();
        QSignalSpy notices(&backend, &Backend::notice);
        QTRY_VERIFY(backend.serverDown());
        backend.startServer();
        QTRY_VERIFY(keeperCalls(d).contains("server"));
        QTRY_VERIFY([&] {
            for (const auto &n : notices)
                if (n.at(0).toString().contains("not found") && n.at(0).toString().contains("directly"))
                    return true;
            return false;
        }());
        QProcess::execute("pkill", {"-f", d + "/herdr server"});
    }

    void masterReplyIsTheLastFinishedTurnsText()
    {
        auto line = [](const QString &type, const QJsonObject &extra) {
            QJsonObject o = extra;
            o["type"] = type;
            return QJsonDocument(o).toJson(QJsonDocument::Compact);
        };
        auto user = [&](const QString &text, const QString &kind = "human") {
            return line("user", {{"origin", QJsonObject{{"kind", kind}}}, {"message", QJsonObject{{"role", "user"}, {"content", text}}}});
        };
        auto assistant = [&](const QJsonArray &content, const QString &stop, const QString &at) {
            return line("assistant", {{"timestamp", at}, {"message", QJsonObject{{"content", content}, {"stop_reason", stop}}}});
        };
        auto text = [](const QString &t) { return QJsonObject{{"type", "text"}, {"text", t}}; };
        const QJsonObject tool{{"type", "tool_use"}, {"name", "Bash"}};

        MasterReply::Parser p;
        p.feed(user("hi"));
        p.feed(assistant({text("Looking.")}, "tool_use", "2026-12-04T08:00:00Z"));
        p.feed(assistant({tool}, "tool_use", "2026-12-04T08:00:01Z"));
        QVERIFY(p.text.isEmpty());  // the turn isn't finished
        QVERIFY(p.feed(assistant({text("Done: **all** good.")}, "end_turn", "2026-12-04T08:00:05Z")));
        QCOMPARE(p.text, QString("Done: **all** good."));
        QCOMPARE(p.at, QString("2026-12-04T08:00:05Z"));
        // A new turn in progress keeps the last reply.
        p.feed(user("next"));
        p.feed(assistant({text("Working on it")}, "tool_use", "2026-12-04T08:01:00Z"));
        QCOMPARE(p.text, QString("Done: **all** good."));
        // Sidechains (subagents) and blank text don't count; the last text block wins.
        p.feed(line("assistant", {{"isSidechain", true}, {"message", QJsonObject{{"content", QJsonArray{text("sub")}}, {"stop_reason", "end_turn"}}}}));
        QVERIFY(p.feed(assistant({text("First"), text("  "), text("Second")}, "end_turn", "2026-12-04T08:02:00Z")));
        QCOMPARE(p.text, QString("Second"));
        // A notification isn't a user message: a turn it starts that ends
        // without text keeps showing the reply before it; a user message
        // followed by a silent end does too.
        p.feed(user("<task-notification>x</task-notification>", "task-notification"));
        QVERIFY(!p.feed(assistant({tool}, "end_turn", "2026-12-04T08:03:00Z")));
        QCOMPARE(p.text, QString("Second"));
        QVERIFY(!p.feed("not json"));
        QVERIFY(!p.feed(""));
    }

    void masterReplyFollowsMastersTranscript()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("sessions");
        QDir(dir.path()).mkpath("projects/-home-me");
        const QString herdr = dir.filePath("herdr");
        write(herdr, "#!/bin/sh\n"
                     "if [ -f \"$(dirname \"$0\")/noclaude\" ]; then echo '{\"result\":{\"process_info\":{\"foreground_processes\":[{\"name\":\"bash\",\"pid\":1}]}}}'; exit 0; fi\n"
                     "echo '{\"result\":{\"process_info\":{\"foreground_processes\":[{\"name\":\"claude\",\"pid\":4242}]}}}'\n");
        QFile::setPermissions(herdr, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(dir.filePath("sessions/4242.json"), R"({"pid":4242,"sessionId":"sid-1","cwd":"/home/me"})");
        const QString file = dir.filePath("projects/-home-me/sid-1.jsonl");
        auto turn = [](const QString &reply, const QString &at) {
            return QByteArray("{\"type\":\"user\",\"origin\":{\"kind\":\"human\"},\"message\":{\"content\":\"q\"}}\n")
                 + "{\"type\":\"assistant\",\"timestamp\":\"" + at.toUtf8() + "\",\"message\":{\"stop_reason\":\"end_turn\",\"content\":[{\"type\":\"text\",\"text\":\""
                 + reply.toUtf8() + "\"}]}}\n";
        };
        // The reply, then over 1 MB of other lines after it.
        QByteArray data = turn("Old reply", "2026-12-04T07:00:00Z") + turn("See /tmp/x.md and https://example.com", "2026-12-04T07:52:00Z");
        const QByteArray filler = "{\"type\":\"file-history-snapshot\",\"pad\":\"" + QByteArray(2000, 'x') + "\"}\n";
        for (int i = 0; i < 700; ++i)
            data += filler;
        write(file, data);

        MasterReply reply(herdr, dir.filePath("sessions"), dir.filePath("projects"));
        reply.setDebounce(20);
        QSignalSpy changed(&reply, &MasterReply::changed);
        reply.setAgent("w0:p1", "working", true);
        QTRY_COMPARE(reply.text(), QString("See /tmp/x.md and https://example.com"));
        QVERIFY(reply.problem().isEmpty());
        QCOMPARE(reply.transcript(), file);
        QCOMPARE(reply.preview(), QString("See /tmp/x.md and https://example.com"));
        QCOMPARE(reply.at(), QDateTime::fromString("2026-12-04T07:52:00Z", Qt::ISODate));
        QStringList targets;
        for (const auto &l : reply.links())
            targets << l.toMap()["target"].toString();
        QCOMPARE(targets, QStringList({"/tmp/x.md", "https://example.com"}));
        // The panel shows the linked text, like card briefings.
        QVERIFY(reply.linked().contains("](" + Links::href("/tmp/x.md") + ")"));
        QVERIFY(reply.linked().contains("](" + Links::href("https://example.com") + ")"));

        // Master working: a turn in progress changes nothing; when it ends
        // the new reply shows (appended bytes only, written in two pieces).
        QFile f(file);
        QVERIFY(f.open(QIODevice::Append));
        const QByteArray next = turn("New reply", "2026-12-04T08:52:00Z");
        f.write(next.left(next.size() - 30));
        f.flush();
        QTest::qWait(200);
        QCOMPARE(reply.text(), QString("See /tmp/x.md and https://example.com"));
        f.write(next.mid(next.size() - 30));
        f.close();
        reply.setAgent("w0:p1", "idle", true);
        QTRY_COMPARE(reply.text(), QString("New reply"));

        // Rewritten shorter: read again from the start.
        write(file, turn("Fresh", "2026-12-04T09:00:00Z"));
        QTRY_COMPARE(reply.text(), QString("Fresh"));

        // /clear: same pid, a new session and transcript.
        write(dir.filePath("projects/-home-me/sid-3.jsonl"), turn("After clear", "2026-12-04T09:30:00Z"));
        write(dir.filePath("sessions/4242.json"), R"({"pid":4242,"sessionId":"sid-3","cwd":"/home/me"})");
        reply.resolve();
        QTRY_COMPARE(reply.text(), QString("After clear"));
        // A new conversation with no reply yet: the old one's reply goes.
        write(dir.filePath("projects/-home-me/sid-4.jsonl"), "");
        write(dir.filePath("sessions/4242.json"), R"({"pid":4242,"sessionId":"sid-4","cwd":"/home/me"})");
        reply.resolve();
        QTRY_VERIFY(reply.text().isEmpty());
        QVERIFY(reply.problem().contains("hasn't finished a reply"));
        write(dir.filePath("sessions/4242.json"), R"({"pid":4242,"sessionId":"sid-1","cwd":"/home/me"})");
        reply.resolve();
        QTRY_COMPARE(reply.text(), QString("Fresh"));
        QVERIFY(reply.problem().isEmpty());
        // Master gone: the reply stays, with a notice why it may be old.
        reply.setAgent("", "", true);
        QCOMPARE(reply.text(), QString("Fresh"));
        QVERIFY(reply.problem().contains("isn't running"));
        reply.setAgent("w0:p1", "idle", true);
        QTRY_VERIFY(reply.problem().isEmpty());

        // Can't be found: a notice, never a crash.
        MasterReply gone(herdr, dir.filePath("sessions"), dir.filePath("nowhere"));
        gone.setAgent("w0:p1", "idle", true);
        QTRY_VERIFY(gone.problem().contains("can't be read"));
        QVERIFY(gone.text().isEmpty());
        MasterReply notRunning(herdr, dir.filePath("sessions"), dir.filePath("projects"));
        notRunning.setAgent("", "", true);
        QVERIFY(notRunning.problem().contains("isn't running"));
        notRunning.setAgent("", "", false);
        QVERIFY(notRunning.problem().contains("can't be reached"));
        write(dir.filePath("noclaude"), "");
        MasterReply noClaude(herdr, dir.filePath("sessions"), dir.filePath("projects"));
        noClaude.setAgent("w0:p1", "idle", true);
        QTRY_VERIFY(noClaude.problem().contains("No Claude process"));
        QFile::remove(dir.filePath("noclaude"));
        QDir(dir.filePath("sessions")).remove("4242.json");
        MasterReply noSession(herdr, dir.filePath("sessions"), dir.filePath("projects"));
        noSession.setAgent("w0:p1", "idle", true);
        QTRY_VERIFY(noSession.problem().contains("isn't in"));
        // An empty transcript: nothing yet, said so.
        write(dir.filePath("sessions/4242.json"), R"({"pid":4242,"sessionId":"sid-2","cwd":"/home/me"})");
        write(dir.filePath("projects/-home-me/sid-2.jsonl"), "");
        MasterReply empty(herdr, dir.filePath("sessions"), dir.filePath("projects"));
        empty.setAgent("w0:p1", "idle", true);
        QTRY_VERIFY(empty.problem().contains("hasn't finished a reply"));
    }

    void liveStatusFromTheSocketUpdatesCardsAtOnce()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/alpha.json"), card("alpha", "needs_you", "2026-01-01T10:00:00+01:00"));
        // herdr's list calls, answered by a stand-in.
        write(dir.filePath("herdr"),
              "#!/bin/sh\n"
              "case \"$1 $2\" in\n"
              "  'pane list') echo '{\"result\":{\"panes\":[{\"pane_id\":\"w1:p1\",\"agent_status\":\"idle\"},{\"pane_id\":\"w0:p1\",\"agent_status\":\"idle\"}]}}' ;;\n"
              "  'agent list') if [ -e \"$(dirname \"$0\")/alpha-gone\" ]; then echo '{\"result\":{\"agents\":[{\"name\":\"master\",\"pane_id\":\"w0:p1\"}]}}'; else echo '{\"result\":{\"agents\":[{\"name\":\"alpha\",\"pane_id\":\"w1:p1\"},{\"name\":\"master\",\"pane_id\":\"w0:p1\"}]}}'; fi ;;\n"
              "  *) echo '{\"result\":{}}' ;;\n"
              "esac\n");
        QFile::setPermissions(dir.filePath("herdr"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

        // herdr's socket, played by a local server.
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("herdr.sock")));
        BackendConfig config{dir.path(), "master", dir.filePath("herdr"), dir.filePath("herdr.sock")};
        Backend backend(config);
        backend.start();
        QTRY_VERIFY(server.hasPendingConnections() || backend.herdrAvailable());
        QLocalSocket *client = server.nextPendingConnection();
        QVERIFY(client);
        QTRY_VERIFY(backend.herdrAvailable());
        QTRY_VERIFY(client->bytesAvailable() > 0 || client->waitForReadyRead(50));
        const QByteArray subscription = client->readAll();
        QVERIFY(subscription.contains("events.subscribe"));
        QVERIFY(subscription.contains("w1:p1"));

        CardModel *cards = backend.cards();
        QCOMPARE(cards->data(cards->index(0), CardModel::LiveStatusRole).toString(), QString("idle"));
        QCOMPARE(backend.masterStatus(), QString("idle"));

        // One status event: the card's role changes and the view is told,
        // with no reload or polling in between.
        QSignalSpy changed(cards, &CardModel::dataChanged);
        auto send = [&](const char *pane, const char *status) {
            client->write(QByteArray("{\"event\":\"pane.agent_status_changed\",\"data\":{\"pane_id\":\"")
                          + pane + "\",\"agent_status\":\"" + status + "\"}}\n");
            client->flush();
        };
        send("w1:p1", "working");
        QTRY_COMPARE(cards->data(cards->index(0), CardModel::LiveStatusRole).toString(), QString("working"));
        QVERIFY(!changed.isEmpty());
        QVERIFY((changed.last().at(2).value<QList<int>>().isEmpty() || changed.last().at(2).value<QList<int>>().contains(CardModel::LiveStatusRole)));
        // The card's own state field is untouched: it still needs you.
        QCOMPARE(cards->data(cards->index(0), CardModel::StateRole).toString(), QString("needs_you"));

        send("w1:p1", "blocked");
        QTRY_COMPARE(cards->data(cards->index(0), CardModel::LiveStatusRole).toString(), QString("blocked"));
        send("w0:p1", "working");
        QTRY_COMPARE(backend.masterStatus(), QString("working"));

        // A whole workspace closing (no pane.closed for its panes) makes the
        // link look again, on a fresh connection, and alpha drops out.
        write(dir.filePath("alpha-gone"), "");
        client->write("{\"event\":\"workspace.closed\",\"data\":{\"workspace_id\":\"w1\"}}\n");
        client->flush();
        QTRY_VERIFY(server.hasPendingConnections());
        QLocalSocket *again = server.nextPendingConnection();
        QTRY_VERIFY(again->bytesAvailable() > 0 || again->waitForReadyRead(50));
        const QByteArray resubscription = again->readAll();
        QVERIFY(resubscription.contains("workspace.closed"));
        QTRY_VERIFY(backend.herdrAvailable());
        QTRY_COMPARE(cards->data(cards->index(0), CardModel::GoneRole).toBool(), true);

        // A named agent's status dropping to "unknown" (its process exiting)
        // also triggers a fresh look.
        QFile::remove(dir.filePath("alpha-gone"));
        backend.sessions()->setLive({}, false); // no effect on the link itself
        again->write("{\"event\":\"pane.agent_status_changed\",\"data\":{\"pane_id\":\"w0:p1\",\"agent_status\":\"unknown\"}}\n");
        again->flush();
        QTRY_VERIFY(server.hasPendingConnections());
        QTRY_COMPARE(cards->data(cards->index(0), CardModel::GoneRole).toBool(), false);
    }

    void themeFallsBack()
    {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.green(), QString("#9ece6a"));
        QCOMPARE(theme.red(), QString("#f7768e"));
        QCOMPARE(theme.accent(), QString("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QString("black"));
    }

    void themeReadsPalette()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("theme");
        write(dir.path() + "/theme/colors.toml", "accent = \"#112233\"\nred = \"#aa0000\"\n");
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QString("#112233"));
        QCOMPARE(theme.red(), QString("#aa0000"));
        QCOMPARE(theme.green(), Theme::fallbackColors().value("green"));
        QCOMPARE(theme.accentForeground(), QString("white"));
    }

    void translatorFallsBackToEnglish()
    {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Send").isNull());
    }

    // v0.9 ---------------------------------------------------------------

    void promptIsReadFromClaudesDialog()
    {
        // The newer rule-topped dialog.
        const QString bash =
            "⏺ Bash(rm -rf build)\n"
            "  ⎿  Running…\n"
            "\n"
            "────────────────────────────────────────────────\n"
            " Bash command\n"
            "\n"
            "   rm -rf build\n"
            "   Remove the build directory\n"
            "\n"
            " Do you want to proceed?\n"
            " ❯ 1. Yes\n"
            "   2. Yes, and don't ask again for rm commands in /home/user/work\n"
            "   3. No, and tell Claude what to do differently (esc)\n"
            "\n"
            " Esc to cancel · Tab to amend · ctrl+e to explain\n";
        const auto p = AgentScreens::parsePrompt(bash);
        QVERIFY(p.found);
        QCOMPARE(p.title, QString("Bash command"));
        QCOMPARE(p.body, QString("rm -rf build\nRemove the build directory"));
        QCOMPARE(p.question, QString("Do you want to proceed?"));
        QCOMPARE(p.options.size(), 3);
        QCOMPARE(p.options[0], QString("1. Yes"));
        QCOMPARE(p.approveLabel, QString("Yes"));
        // Something else changing on screen keeps the fingerprint; the command doesn't.
        QString spun = bash;
        spun.replace("Running…", "Running… 3s");
        QCOMPARE(AgentScreens::parsePrompt(spun).fingerprint, p.fingerprint);
        QString other = bash;
        other.replace("rm -rf build\n   Remove", "rm -rf src\n   Remove");
        QVERIFY(AgentScreens::parsePrompt(other).fingerprint != p.fingerprint);

        // The older boxed dialog: no footer, but a No option.
        const QString boxed =
            "╭──────────────────────────────────────╮\n"
            "│ Edit file                            │\n"
            "│   src/main.cpp                       │\n"
            "│ Do you want to make this edit to main.cpp? │\n"
            "│ ❯ 1. Yes                             │\n"
            "│   2. No, and tell Claude what to do differently (esc) │\n"
            "╰──────────────────────────────────────╯\n";
        const auto b = AgentScreens::parsePrompt(boxed);
        QVERIFY(b.found);
        QCOMPARE(b.title, QString("Edit file"));
        QCOMPARE(b.body, QString("src/main.cpp"));
        QCOMPARE(b.options.size(), 2);

        // A question form (AskUserQuestion) isn't a yes/no prompt: not answered here.
        const QString form =
            "────────────────\n"
            " Which database?\n"
            " ❯ 1. Postgres\n"
            "   2. SQLite\n"
            " Enter to select · ↑/↓ to navigate · Esc to cancel\n";
        QVERIFY(!AgentScreens::parsePrompt(form).found);
        // First option not a plain Yes: not answered here either.
        QString notYes = bash;
        notYes.replace("❯ 1. Yes\n", "❯ 1. Yes, allow all edits during this session\n");
        QVERIFY(!AgentScreens::parsePrompt(notYes).found);
        // An answered dialog further up, then other text: not the live prompt.
        QVERIFY(!AgentScreens::parsePrompt(bash + "\n⏺ Bash(rm -rf build)\n  ⎿  done\n\n Something else asks: pick a plan\n").found);
        // Options must follow the question in a row.
        QString gap = bash;
        gap.replace(" ❯ 1. Yes\n", " ❯ 1. Yes\n\n Some prose here\n");
        QVERIFY(!AgentScreens::parsePrompt(gap).found);
        // The top of the dialog scrolled off: cut off, not answered here.
        QVERIFY(!AgentScreens::parsePrompt(bash.mid(bash.indexOf(" Bash command"))).found);
        // No dialog at all.
        const auto none = AgentScreens::parsePrompt("> \n  ? for shortcuts\n");
        QVERIFY(!none.found);
        QVERIFY(none.question.isEmpty());
        QVERIFY(!none.excerpt.isEmpty());
    }

    void activityLineComesFromTheSpinner()
    {
        auto a = AgentScreens::parseActivity("⏺ Reading…\n\n✢ Discombobulating… (8s · ↓ 693 tokens · thought for 1s)\n\n> \n  esc to interrupt\n");
        QCOMPARE(a["text"].toString(), QString("✢ Discombobulating… · ↓ 693 tokens · thought for 1s"));
        QCOMPARE(a["elapsed"].toString(), QString("8s"));
        a = AgentScreens::parseActivity("✻ Baking… (1m 12s · esc to interrupt)\n");
        QCOMPARE(a["text"].toString(), QString("✻ Baking…"));
        QCOMPARE(a["elapsed"].toString(), QString("1m 12s"));
        QVERIFY(AgentScreens::parseActivity("> hello\n").isEmpty());
    }

    void approveSendsKeysOnlyToTheSamePrompt()
    {
        QTemporaryDir dir;
        const QString screen =
            "────────\n Bash command\n\n   make test\n\n Do you want to proceed?\n ❯ 1. Yes\n"
            "   2. No, and tell Claude what to do differently (esc)\n Esc to cancel\n";
        write(dir.filePath("screen"), screen.toUtf8());
        write(dir.filePath("herdr"), QString(
              "#!/bin/sh\n"
              "echo \"$*\" >> '%1/calls'\n"
              "case \"$1 $2\" in\n"
              "  'agent read') if [ -e '%1/readfail' ]; then echo '{\"error\":{\"message\":\"gone\"}}'; exit 1; fi; cat '%1/screen' ;;\n"
              "  *) echo '{\"result\":{}}' ;;\n"
              "esac\n").arg(dir.path()).toUtf8());
        QFile::setPermissions(dir.filePath("herdr"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        AgentScreens screens(dir.filePath("herdr"));
        QSignalSpy notices(&screens, &AgentScreens::notice);
        auto calls = [&] { QFile f(dir.filePath("calls")); f.open(QIODevice::ReadOnly); return QString::fromUtf8(f.readAll()); };

        // Not blocked: nothing is read, nothing can be answered.
        screens.setLive({{"design", "idle"}}, true);
        screens.approve("design", "x");
        QTest::qWait(300);
        QVERIFY(!calls().contains("send-keys"));

        screens.setLive({{"design", "blocked"}}, true);
        QTRY_VERIFY(screens.prompt("design")["found"].toBool());
        const QString fp = screens.prompt("design")["fingerprint"].toString();
        QCOMPARE(screens.prompt("design")["body"].toString(), QString("make test"));

        // A stale fingerprint: read again, nothing sent.
        screens.approve("design", "stale");
        QTRY_COMPARE(notices.size(), 1);
        QVERIFY(notices.last()[0].toString().contains("prompt changed"));
        QVERIFY(!calls().contains("send-keys"));

        // The screen can't be read: nothing sent.
        write(dir.filePath("readfail"), "");
        screens.approve("design", fp);
        QTRY_COMPARE(notices.size(), 2);
        QVERIFY(notices.last()[0].toString().contains("couldn't be read"));
        QVERIFY(!calls().contains("send-keys"));
        QFile::remove(dir.filePath("readfail"));
        // After an answer, Approve waits for a fresh read of the screen.

        // The same prompt: "1" goes to that agent only.
        screens.approve("design", fp);
        QTRY_COMPARE(notices.size(), 3);
        QVERIFY(calls().contains("agent send-keys design 1\n"));
        QVERIFY(notices.last()[0].toString().startsWith("Approved for design"));
        QVERIFY(!screens.prompt("design")["found"].toBool());
        // A second click on the same prompt right away presses nothing.
        screens.approve("design", fp);
        QCOMPARE(notices.size(), 4);
        QVERIFY(notices.last()[0].toString().startsWith("Already answered"));
        QCOMPARE(calls().count("send-keys"), 1);
        QTRY_VERIFY(screens.prompt("design")["found"].toBool());

        // Deny is Esc (the same prompt shown again, a while later).
        QTest::qWait(1600);
        screens.deny("design", fp);
        QTRY_COMPARE(notices.size(), 5);
        QVERIFY(calls().contains("agent send-keys design esc\n"));

        // Not blocked any more: the prompt is forgotten and can't be answered.
        screens.setLive({{"design", "working"}}, true);
        QVERIFY(screens.prompt("design").isEmpty());
        const int sends = calls().count("send-keys");
        screens.approve("design", fp);
        QTest::qWait(300);
        QCOMPARE(calls().count("send-keys"), sends);
    }

    void activityAndPeekAreReadWhileNeeded()
    {
        QTemporaryDir dir;
        write(dir.filePath("herdr"), QString(
              "#!/bin/sh\n"
              "echo \"$*\" >> '%1/calls'\n"
              "printf '✶ Compiling… (4s · ↓ 10 tokens)\\nline two\\n'\n").arg(dir.path()).toUtf8());
        QFile::setPermissions(dir.filePath("herdr"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        AgentScreens screens(dir.filePath("herdr"));
        screens.setIntervals(100, 100, 100);
        screens.setLive({{"tests", "working"}, {"docs", "idle"}}, true);
        QTRY_COMPARE(screens.activity("tests")["text"].toString(), QString("✶ Compiling… · ↓ 10 tokens"));
        QVERIFY(screens.activity("tests").contains("since"));
        QVERIFY(screens.activity("docs").isEmpty());
        screens.openPeek("docs");
        QTRY_VERIFY(screens.peekText().contains("line two"));
        QCOMPARE(screens.peekAgent(), QString("docs"));
        screens.closePeek();
        QVERIFY(screens.peekText().isEmpty());
        // Done working: the line goes, and reading stops.
        screens.setLive({{"tests", "done"}}, true);
        QVERIFY(screens.activity("tests").isEmpty());
        QTest::qWait(250);
        QFile f(dir.filePath("calls"));
        f.open(QIODevice::ReadOnly);
        const int before = QString::fromUtf8(f.readAll()).count('\n');
        QTest::qWait(400);
        f.seek(0);
        QCOMPARE(QString::fromUtf8(f.readAll()).count('\n'), before);
    }

    // 0.18.1: Peek on a working agent. herdr refuses the history ("recent")
    // while it works; Peek shows the live screen and says so, never the raw JSON.
    void peekOnAWorkingAgentShowsTheLiveScreen()
    {
        QTemporaryDir dir;
        // Like herdr: "recent" refused for a working agent (JSON on stderr, exit 1).
        write(dir.filePath("herdr"), QString(
              "#!/bin/sh\n"
              "echo \"$*\" >> '%1/calls'\n"
              "case \"$*\" in\n"
              "  *'--source recent'*) if [ -e '%1/busy' ]; then\n"
              "    echo '{\"error\":{\"code\":\"agent_not_idle\",\"message\":\"cannot read 40 lines while x is working; use --source visible\"}}' >&2; exit 1; fi\n"
              "    printf 'history line\\n'; exit 0 ;;\n"
              "  *'--source visible'*) printf 'live line\\n'; exit 0 ;;\n"
              "esac\n").arg(dir.path()).toUtf8());
        QFile::setPermissions(dir.filePath("herdr"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        AgentScreens screens(dir.filePath("herdr"));
        screens.setIntervals(60000, 60000, 100);
        // Idle: the history.
        screens.setLive({{"docs", "idle"}}, true);
        screens.openPeek("docs");
        QTRY_VERIFY(screens.peekText().contains("history line"));
        QCOMPARE(screens.peekSource(), QString("recent"));
        QVERIFY(screens.peekError().isEmpty());
        // Working, and herdr says so: the live screen, no error.
        write(dir.filePath("busy"), "");
        screens.setLive({{"docs", "working"}}, true);
        QTRY_VERIFY(screens.peekText().contains("live line"));
        QCOMPARE(screens.peekSource(), QString("visible"));
        QVERIFY(screens.peekError().isEmpty());
        // Working before the status says so: "recent" refused, then "visible" at once.
        screens.closePeek();
        screens.setLive({{"docs", "idle"}}, true);
        QFile::remove(dir.filePath("calls"));
        screens.openPeek("docs");
        QTRY_VERIFY(screens.peekText().contains("live line"));
        QCOMPARE(screens.peekSource(), QString("visible"));
        QVERIFY(screens.peekError().isEmpty());
        QFile calls(dir.filePath("calls"));
        QVERIFY(calls.open(QIODevice::ReadOnly));
        const QString log = QString::fromUtf8(calls.readAll());
        QVERIFY(log.indexOf("--source recent") >= 0 && log.indexOf("--source visible") > log.indexOf("--source recent"));
        screens.closePeek();
        // Any other refusal: a plain sentence, never the JSON.
        QCOMPARE(AgentScreens::plainError(QJsonObject{{"error", QJsonObject{{"code", "agent_not_idle"}}}}, "x"),
                 QString("herdr won't show its screen while it works; try again in a moment."));
        QCOMPARE(AgentScreens::plainError({}, "{\"error\":{\"code\":\"boom\"}}"), QString("herdr couldn't read it."));
        QCOMPARE(AgentScreens::plainError(QJsonObject{{"error", QJsonObject{{"code", "boom"}}}}, ""), QString("herdr couldn't read it (boom)."));
        QCOMPARE(AgentScreens::plainError({}, "pane is gone"), QString("pane is gone"));
    }

    void costsComeFromTranscriptUsage()
    {
        double in = 0, out = 0, rd = 0;
        QVERIFY(Costs::price("claude-opus-5-5", &in, &out, &rd));
        QCOMPARE(in, 4.0);
        QVERIFY(Costs::price("claude-opus-5", &in, &out, &rd));
        QCOMPARE(in, 5.0);
        QVERIFY(Costs::price("claude-opus-5-5[1m]", &in, &out, &rd));
        QCOMPARE(in, 4.0);
        QVERIFY(Costs::price("claude-haiku-4-5-20251001", &in, &out, &rd));
        QCOMPARE(in, 1.0);
        QVERIFY(!Costs::price("claude-opus-5-55", &in, &out, &rd));
        QVERIFY(!Costs::price("gpt-5", &in, &out, &rd));

        QTemporaryDir dir;
        const QString today = QDateTime::currentDateTime().toString(Qt::ISODate);
        const QString yesterday = QDateTime::currentDateTime().addDays(-1).toString(Qt::ISODate);
        auto line = [](const QString &id, const QString &model, const QString &at, const QString &usage) {
            return QString(R"({"type":"assistant","requestId":"r%1","timestamp":"%3","message":{"id":"m%1","model":"%2","usage":%4}})")
                .arg(id, model, at, usage) + "\n";
        };
        QString text;
        // 1M input at $4 + 1M output at $20 = $24, yesterday.
        text += line("1", "claude-opus-5-5", yesterday, R"({"input_tokens":1000000,"output_tokens":1000000})");
        // Today: 1M 5-minute writes ($5) and 1M 1-hour writes ($8) and 1M reads ($0.20).
        text += line("2", "claude-opus-5-5", today,
                     R"({"input_tokens":0,"output_tokens":0,"cache_read_input_tokens":1000000,"cache_creation_input_tokens":2000000,"cache_creation":{"ephemeral_5m_input_tokens":1000000,"ephemeral_1h_input_tokens":1000000}})");
        // The same message again (another block of it): counted once.
        text += line("2", "claude-opus-5-5", today,
                     R"({"input_tokens":0,"output_tokens":0,"cache_read_input_tokens":1000000,"cache_creation_input_tokens":2000000,"cache_creation":{"ephemeral_5m_input_tokens":1000000,"ephemeral_1h_input_tokens":1000000}})");
        // No API call behind it.
        text += line("3", "<synthetic>", today, R"({"input_tokens":5,"output_tokens":5})");
        // A model without a price: tokens kept apart.
        text += line("4", "claude-future-9", today, R"({"input_tokens":100,"output_tokens":0})");
        text += "{\"type\":\"user\",\"message\":{\"content\":\"usage\"}}\nnot json with \"usage\"\n";
        write(dir.filePath("t.jsonl"), text.toUtf8());
        Costs::File file;
        Costs::readFile(dir.filePath("t.jsonl"), &file);
        QVERIFY(qAbs(file.total.cost - 37.2) < 1e-9);
        QVERIFY(qAbs(file.days.value(QDate::currentDate()).cost - 13.2) < 1e-9);
        QCOMPARE(file.total.unpriced, qint64(100));
        QCOMPARE(file.unknownModels, QSet<QString>{"claude-future-9"});

        // Appended later, half a line at a time: read on from where it stopped.
        QFile f(dir.filePath("t.jsonl"));
        QVERIFY(f.open(QIODevice::Append));
        const QString more = line("5", "claude-sonnet-5-5", today, R"({"input_tokens":1000000,"output_tokens":0})");
        f.write(more.left(30).toUtf8());
        f.flush();
        Costs::readFile(dir.filePath("t.jsonl"), &file);
        QVERIFY(qAbs(file.total.cost - 37.2) < 1e-9);
        f.write(more.mid(30).toUtf8());
        f.close();
        Costs::readFile(dir.filePath("t.jsonl"), &file);
        QVERIFY(qAbs(file.total.cost - 39.2) < 1e-9);
        // Rewritten shorter: from the start.
        write(dir.filePath("t.jsonl"), line("6", "claude-sonnet-5-5", today, R"({"input_tokens":1000000,"output_tokens":0})").toUtf8());
        Costs::readFile(dir.filePath("t.jsonl"), &file);
        QVERIFY(qAbs(file.total.cost - 2.0) < 1e-9);
    }

    void costsFollowEachAgentsSession()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("sessions");
        QDir(dir.path()).mkpath("projects/-home-user-work/s1/subagents");
        write(dir.filePath("sessions/4242.json"), R"({"pid":4242,"sessionId":"s1","cwd":"/home/user/work"})");
        const QString now = QDateTime::currentDateTime().toString(Qt::ISODate);
        write(dir.filePath("projects/-home-user-work/s1.jsonl"),
              QString(R"({"type":"assistant","timestamp":"%1","message":{"id":"a","model":"claude-sonnet-5-5","usage":{"input_tokens":1000000,"output_tokens":0}}})" "\n").arg(now).toUtf8());
        write(dir.filePath("projects/-home-user-work/s1/subagents/agent-x.jsonl"),
              QString(R"({"type":"assistant","timestamp":"%1","message":{"id":"b","model":"claude-haiku-5-5","usage":{"input_tokens":0,"output_tokens":1000000}}})" "\n").arg(now).toUtf8());
        write(dir.filePath("herdr"),
              "#!/bin/sh\n"
              "case \"$4\" in\n"
              "  w1:p1) echo '{\"result\":{\"process_info\":{\"foreground_processes\":[{\"name\":\"claude\",\"pid\":4242}]}}}' ;;\n"
              "  w2:p1) echo '{\"result\":{\"process_info\":{\"foreground_processes\":[{\"name\":\"bash\",\"pid\":1}]}}}' ;;\n"
              "  *) echo '{\"error\":{\"message\":\"no such pane\"}}'; exit 1 ;;\n"
              "esac\n");
        QFile::setPermissions(dir.filePath("herdr"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        Costs costs(dir.filePath("herdr"), dir.filePath("sessions"), dir.filePath("projects"));
        QSignalSpy changed(&costs, &Costs::changed);
        costs.setAgents({{"w1:p1", "tests"}, {"w2:p1", "shell"}, {"w9:p1", "lost"}}, true);
        QTRY_VERIFY(costs.cost("tests").contains("sessionCost"));
        // $2 for Sonnet's input and $0.50 for Haiku's output, in a subagent.
        QVERIFY(qAbs(costs.cost("tests")["sessionCost"].toDouble() - 2.5) < 1e-9);
        QVERIFY(qAbs(costs.todayTotal() - 2.5) < 1e-9);
        // Not Claude: no cost, no error. Unreadable: the error says so.
        QVERIFY(costs.cost("shell").isEmpty());
        QVERIFY(costs.cost("lost")["error"].toString().contains("no such pane"));
        // herdr away: what's known stays.
        costs.setAgents({}, false);
        QVERIFY(qAbs(costs.todayTotal() - 2.5) < 1e-9);
    }

    void awayDigestSumsUpWhatHappened()
    {
        Away away;
        away.setIdle(150);
        away.setTick(50);
        away.waitingNow = [] { return QVariantList{QVariantMap{{"agent", "docs"}, {"what", "Which title?"}}}; };
        QSignalSpy digest(&away, &Away::digestChanged);
        // Busy user: nothing.
        away.record("tests", "finished");
        away.touched();
        QCOMPARE(digest.size(), 0);
        // Idle: events while away go into one digest on the next input.
        QTest::qWait(250);
        QVERIFY(away.away());
        away.record("deploy", "finished");
        away.record("deploy", "finished");
        away.record("design", "failed", "stopped");
        away.touched();
        QCOMPARE(digest.size(), 1);
        const QVariantMap d = away.digest();
        QCOMPARE(d["finished"].toStringList(), QStringList{"deploy"});
        QCOMPARE(d["failed"].toList().size(), 1);
        QCOMPARE(d["waiting"].toList().size(), 1);
        away.dismiss();
        QVERIFY(away.digest().isEmpty());
        // Back and away again with nothing new and nothing waiting: no card.
        away.waitingNow = [] { return QVariantList(); };
        QTest::qWait(250);
        away.touched();
        QCOMPARE(digest.size(), 2);
        QVERIFY(away.digest().isEmpty());
    }

    void tailscaleIsCheckedBeforeThePhoneGetsAnything()
    {
        const QByteArray loggedOut = R"({"BackendState":"NeedsLogin","Self":{"DNSName":"","UserID":0},"User":null})";
        const QByteArray running = R"({"BackendState":"Running","Self":{"DNSName":"box.tail1.ts.net.","UserID":42},
            "User":{"42":{"LoginName":"Me@Example.com"}}})";
        const QByteArray served = R"({"TCP":{"8443":{"HTTPS":true}},"Web":{"box.tail1.ts.net:8443":
            {"Handlers":{"/":{"Proxy":"http://127.0.0.1:47615"}}}}})";
        auto r = TailscaleCheck::parse(loggedOut, "{}", 47615, 8443);
        QVERIFY(!r.loggedIn);
        QVERIFY(!r.ok());
        r = TailscaleCheck::parse(running, "{}", 47615, 8443);
        QVERIFY(r.loggedIn);
        QCOMPARE(r.host, QString("box.tail1.ts.net"));
        QCOMPARE(r.login, QString("Me@Example.com"));
        QVERIFY(!r.served);
        QVERIFY(!r.ok());
        r = TailscaleCheck::parse(running, served, 47615, 8443);
        QVERIFY(r.served && !r.funnel && r.ok());
        // Another port, or another local target, isn't ours.
        QVERIFY(!TailscaleCheck::parse(running, served, 47616, 8443).served);
        QVERIFY(!TailscaleCheck::parse(running, served, 47615, 443).served);
        // Funnel on it: everything is refused.
        QByteArray funnel = served;
        funnel.chop(1);
        funnel += R"(,"AllowFunnel":{"box.tail1.ts.net:8443":true}})";
        r = TailscaleCheck::parse(running, funnel, 47615, 8443);
        QVERIFY(r.served && r.funnel && !r.ok());
        // ...also when it's set up in the foreground (tailscale serve without --bg).
        const QByteArray fg = R"({"Foreground":{"s1":{"Web":{"box.tail1.ts.net:8443":{"Handlers":{"/":{"Proxy":"localhost:47615"}}}},
            "AllowFunnel":{"box.tail1.ts.net:8443":true}}}})";
        r = TailscaleCheck::parse(running, fg, 47615, 8443);
        QVERIFY(r.served && r.funnel && !r.ok());
        QVERIFY(!TailscaleCheck::parse("not json", served, 47615, 8443).ok());
        QVERIFY(!TailscaleCheck::parse(running, "{", 47615, 8443).ok());

        // The real check runs the tailscale binary given (a fake here).
        QTemporaryDir dir;
        const QString fake = dir.filePath("tailscale");
        write(fake, QString("#!/bin/sh\nif [ \"$1\" = status ]; then cat '%1/status'; exit 0; fi\ncat '%1/serve'\n").arg(dir.path()).toUtf8());
        QFile::setPermissions(fake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(dir.filePath("status"), running);
        write(dir.filePath("serve"), served);
        TailscaleCheck check(fake);
        check.setPorts(47615, 8443);
        QVERIFY(!check.result().ok());
        QVERIFY(check.url().isEmpty());
        check.start(60000);
        QTRY_VERIFY(check.result().ok());
        QCOMPARE(check.url(), QString("https://box.tail1.ts.net:8443"));
        QVERIFY(check.problem().isEmpty());
        write(dir.filePath("serve"), funnel);
        check.check();
        QTRY_VERIFY(check.result().funnel);
        QVERIFY(check.problem().contains("Funnel"));
        check.stop();
        QVERIFY(!check.result().ok());
    }

    void phonesPairOnceWithACode()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath("phone-devices.json");
        PhoneAuth auth(file);
        QVERIFY(auth.load());
        QString why;
        QVERIFY(auth.pair("ANYTHING", "x", &why, 1000).isEmpty());  // no code open
        const qint64 t = 1'000'000;
        const QString code = auth.newCode(t);
        QCOMPARE(code.size(), 10);
        // Too late.
        QVERIFY(auth.pair(code, "Pixel", &why, t + PhoneAuth::kCodeLifeMs + 1).isEmpty());
        // Five wrong tries drop the code.
        const QString code2 = auth.newCode(t);
        for (int i = 0; i < PhoneAuth::kCodeTries; ++i)
            QVERIFY(auth.pair("WRONGWRONG", "Pixel", &why, t).isEmpty());
        QVERIFY(auth.pair(code2, "Pixel", &why, t).isEmpty());
        // A good code, once (lower case is fine).
        const QString code3 = auth.newCode(t);
        const QString token = auth.pair(code3.toLower(), "  My\nPixel  ", &why, t);
        QVERIFY2(!token.isEmpty(), qPrintable(why));
        QVERIFY(token.size() >= 43);
        QVERIFY(auth.pair(code3, "again", &why, t).isEmpty());
        QCOMPARE(auth.count(), 1);
        QCOMPARE(auth.devices().first().toMap()["name"].toString(), QString("My Pixel"));
        // Only the hash is on disk, readable by this user only.
        const QByteArray onDisk = [&] { QFile f(file); f.open(QIODevice::ReadOnly); return f.readAll(); }();
        QVERIFY(!onDisk.contains(token.toLatin1()));
        QVERIFY(onDisk.contains(PhoneAuth::hashToken(token.toLatin1())));
        QCOMPARE(QFile::permissions(file) & (QFile::ReadGroup | QFile::ReadOther | QFile::WriteGroup | QFile::WriteOther),
                 QFile::Permissions());
        QVERIFY(auth.find(token.toLatin1(), t + 1000));
        QVERIFY(!auth.find("nope", t));
        QVERIFY(!auth.find(QByteArray(), t));
        // Unused for 30 days: no longer works.
        QVERIFY(!auth.find(token.toLatin1(), t + 1000 + PhoneAuth::kTokenLifeMs + 1));
        // Survives a restart; revoked, it's gone.
        PhoneAuth again(file);
        QVERIFY(again.load());
        PhoneAuth::Device *d = again.find(token.toLatin1(), t + 2000);
        QVERIFY(d);
        QVERIFY(again.revoke(d->id));
        QVERIFY(!again.find(token.toLatin1(), t + 3000));
        // A broken file pairs nothing and says so.
        write(file, "{nope");
        PhoneAuth broken(file);
        QVERIFY(!broken.load());
        QVERIFY(broken.error().contains("phone-devices.json"));
        // ...and nothing writes over it.
        broken.newCode(t);
        QVERIFY(broken.pair(broken.code(), "x", &why, t).isEmpty());
        QCOMPARE([&] { QFile f(file); f.open(QIODevice::ReadOnly); return f.readAll(); }(), QByteArray("{nope"));
    }

    void phoneApiNeedsEveryLock()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        QDir().mkpath(d + "/cards");
        const QString qs = R"([{"id":"q1","text":"Ship it?","kind":"single","allow_text":true,"options":[{"id":"yes","label":"Yes"},{"id":"no","label":"No"}]},
                               {"id":"q2","text":"Which?","kind":"multi","options":[{"id":"a","label":"A"},{"id":"b","label":"B"},{"id":"c","label":"C"}]},
                               {"id":"q3","text":"Why?","kind":"text"}])";
        write(d + "/cards/gpu.json", card("gpu", "needs_you", "2026-12-04T10:00:00Z", qs));
        BackendConfig config{d, "test-pane", fakeHerdr(d), d + "/no.sock"};
        config.tailscale = "/bin/false";
        Backend backend(config);
        backend.start();
        Phone *phone = backend.phone();
        PhoneApi *api = phone->api();
        g_phoneNow = QDateTime::currentMSecsSinceEpoch();
        api->setClock([] { return g_phoneNow; });
        QSignalSpy notices(&backend, &Backend::notice);

        auto request = [](const QByteArray &method, const QString &path, const QByteArray &body = {}) {
            PhoneRequest r;
            r.method = method;
            r.path = path;
            r.body = body;
            r.fromLoopback = true;
            r.headers = {{"host", "box.tail1.ts.net:8443"}, {"tailscale-user-login", "me@example.com"},
                         {"origin", "https://box.tail1.ts.net:8443"}, {"x-herdr-master", "1"},
                         {"content-type", "application/json"}};
            return r;
        };
        auto body = [](const PhoneResponse &r) { return QJsonDocument::fromJson(r.body).object(); };
        auto header = [](const PhoneResponse &r, const QByteArray &name) {
            for (const auto &[n, v] : r.headers)
                if (n == name)
                    return v;
            return QByteArray();
        };

        // Off (or Tailscale not checked out): nothing at all, not even the page.
        QCOMPARE(api->handle(request("GET", "/")).status, 503);
        PhoneScope scope;
        scope.logins = {"me@example.com"};
        api->setScope(scope);
        api->setGate(true, "box.tail1.ts.net", 8443, 47615);

        // The page itself, with the security headers.
        PhoneResponse page = api->handle(request("GET", "/"));
        QCOMPARE(page.status, 200);
        QVERIFY(page.type.startsWith("text/html"));
        QVERIFY(page.body.contains("app.js"));
        QVERIFY(header(page, "Content-Security-Policy").contains("script-src 'self'"));
        QCOMPARE(header(page, "X-Frame-Options"), QByteArray("DENY"));
        QCOMPARE(api->handle(request("GET", "/app.js")).status, 200);

        // Who: loopback only, the served host only, an allowed login only.
        PhoneRequest r = request("GET", "/");
        r.fromLoopback = false;
        QCOMPARE(api->handle(r).status, 403);
        r = request("GET", "/");
        r.headers["host"] = "evil.example:47615";
        QCOMPARE(api->handle(r).status, 403);
        r = request("GET", "/");
        r.headers.remove("tailscale-user-login");
        QCOMPARE(api->handle(r).status, 403);
        r = request("GET", "/");
        r.headers["tailscale-user-login"] = "someone@else.com";
        QCOMPARE(api->handle(r).status, 403);
        r = request("GET", "/");
        r.repeatedHeader = true;  // e.g. two Tailscale-User-Login headers
        QCOMPARE(api->handle(r).status, 400);
        r = request("GET", "/");
        r.headers["tailscale-user-login"] = "ME@example.com";  // case doesn't matter
        QCOMPARE(api->handle(r).status, 200);

        // Nothing outside the list of routes.
        for (const auto &[m, p] : QList<QPair<QByteArray, QString>>{{"GET", "/api/peek"}, {"POST", "/api/close"},
                                                                    {"GET", "/api/submit"}, {"POST", "/api/answer"}, {"OTHER", "/api/state"},
                                                                    {"GET", "/../etc/passwd"}, {"POST", "/api/run"}})
            QCOMPARE(api->handle(request(m, p)).status, 404);

        // Which device: not paired yet.
        QCOMPARE(api->handle(request("GET", "/api/state")).status, 401);
        // Pairing needs the code and this page's Origin and header.
        QVERIFY(api->handle(request("POST", "/api/pair", R"({"code":"WRONG"})")).status == 403);
        const QString code = phone->auth()->newCode();
        r = request("POST", "/api/pair", QJsonDocument(QJsonObject{{"code", code}, {"name", "Pixel"}}).toJson());
        r.headers["origin"] = "https://evil.example";
        QCOMPARE(api->handle(r).status, 403);
        r = request("POST", "/api/pair", QJsonDocument(QJsonObject{{"code", code}, {"name", "Pixel"}}).toJson());
        PhoneResponse paired = api->handle(r);
        QCOMPARE(paired.status, 200);
        const QByteArray cookie = header(paired, "Set-Cookie");
        QVERIFY(cookie.startsWith(PhoneApi::kCookie + "="));
        QVERIFY(cookie.contains("HttpOnly") && cookie.contains("Secure") && cookie.contains("SameSite=Strict"));
        const QByteArray token = cookie.mid(PhoneApi::kCookie.size() + 1, cookie.indexOf(';') - PhoneApi::kCookie.size() - 1);
        QVERIFY(notices.last().at(0).toString().contains("Paired: Pixel"));
        QCOMPARE(api->handle(r).status, 403);  // the code is used up

        auto withToken = [&](PhoneRequest req, const QByteArray &csrf = {}) {
            req.headers["cookie"] = "other=1; " + PhoneApi::kCookie + "=" + token;
            if (!csrf.isEmpty())
                req.headers["x-csrf-token"] = csrf;
            return req;
        };
        PhoneResponse state = api->handle(withToken(request("GET", "/api/state")));
        QCOMPARE(state.status, 200);
        const QJsonObject s = body(state);
        const QByteArray csrf = s["csrf"].toString().toLatin1();
        QVERIFY(csrf.size() >= 20);
        QCOMPARE(s["device"].toString(), QString("Pixel"));
        QCOMPARE(s["cards"].toArray().size(), 1);
        const QJsonObject gpu = s["cards"].toArray().first().toObject();
        QCOMPARE(gpu["agent"].toString(), QString("gpu"));
        QCOMPARE(gpu["questions"].toArray().size(), 3);
        QCOMPARE(gpu["questions"].toArray().first().toObject()["options"].toArray().size(), 2);
        QVERIFY(!s.contains("reply"));  // not without the opt-in

        // Answering: CSRF, Origin, the custom header and a request id, all needed.
        // One question, as a Submit of one answer.
        auto answer = [&](const QJsonObject &o) {
            QJsonObject one;
            for (const char *k : {"question", "options", "labels", "text"})
                if (o.contains(k))
                    one[k] = o[k];
            QJsonObject submit{{"card", o["card"]}, {"answers", QJsonArray{one}}};
            if (o.contains("requestId"))
                submit["requestId"] = o["requestId"];
            return request("POST", "/api/submit", QJsonDocument(submit).toJson(QJsonDocument::Compact));
        };
        auto submit = [&](const QJsonArray &answers, const QString &id) {
            return request("POST", "/api/submit", QJsonDocument(QJsonObject{{"card", "gpu"}, {"answers", answers},
                                                                            {"requestId", id}}).toJson(QJsonDocument::Compact));
        };
        const QJsonObject yes{{"card", "gpu"}, {"question", "q1"}, {"options", QJsonArray{"yes"}},
                              {"labels", QJsonArray{"Yes"}}, {"text", " ship  "}, {"requestId", "req-00000001"}};
        QCOMPARE(api->handle(withToken(answer(yes))).status, 403);                // no CSRF token
        QCOMPARE(api->handle(withToken(answer(yes), "wrong-token-wrong-token")).status, 403);
        r = withToken(answer(yes), csrf);
        r.headers.remove("x-herdr-master");
        QCOMPARE(api->handle(r).status, 403);
        r = withToken(answer(yes), csrf);
        r.headers["origin"] = "https://box.tail1.ts.net";  // another port is another origin
        QCOMPARE(api->handle(r).status, 403);
        QJsonObject noId = yes;
        noId.remove("requestId");
        QCOMPARE(api->handle(withToken(answer(noId), csrf)).status, 400);
        QVERIFY(!QFile::exists(d + "/outbox.jsonl") || lines(d + "/outbox.jsonl").isEmpty());

        // Words changed since the phone showed them: refused, nothing sent.
        QJsonObject stale = yes;
        stale["labels"] = QJsonArray{"Yes please"};
        stale["requestId"] = "req-00000002";
        PhoneResponse refused = api->handle(withToken(answer(stale), csrf));
        QCOMPARE(refused.status, 409);
        QVERIFY(body(refused)["error"].toString().contains("changed"));
        // Two picks on a one-pick question, an id it doesn't have, a note
        // where none is taken, options on a text question: refused.
        for (const QJsonObject &bad : {
                 QJsonObject{{"card", "gpu"}, {"question", "q1"}, {"options", QJsonArray{"yes", "no"}}, {"labels", QJsonArray{"Yes", "No"}}},
                 QJsonObject{{"card", "gpu"}, {"question", "q2"}, {"options", QJsonArray{"z"}}, {"labels", QJsonArray{"Z"}}},
                 QJsonObject{{"card", "gpu"}, {"question", "q2"}, {"options", QJsonArray{"a"}}, {"labels", QJsonArray{"A"}}, {"text", "hm"}},
                 QJsonObject{{"card", "gpu"}, {"question", "q3"}, {"options", QJsonArray{"a"}}, {"labels", QJsonArray{"A"}}},
                 QJsonObject{{"card", "gpu"}, {"question", "q9"}, {"options", QJsonArray{"a"}}, {"labels", QJsonArray{"A"}}},
                 QJsonObject{{"card", "nope"}, {"question", "q1"}, {"options", QJsonArray{"yes"}}, {"labels", QJsonArray{"Yes"}}},
                 QJsonObject{{"card", "gpu"}, {"question", "q1"}}}) {
            QJsonObject o = bad;
            o["requestId"] = "req-bad-" + QString::number(qHash(QJsonDocument(bad).toJson()));
            QCOMPARE(api->handle(withToken(answer(o), csrf)).status, 409);
        }
        QVERIFY(!QFile::exists(d + "/outbox.jsonl") || lines(d + "/outbox.jsonl").isEmpty());

        // The answer: exactly the line the card's Submit writes.
        QCOMPARE(api->handle(withToken(answer(yes), csrf)).status, 200);
        Protocol::Answer a;
        a.question = "q1";
        a.answer = QStringList{"yes"};
        a.text = "ship";
        auto out = lines(d + "/outbox.jsonl");
        QCOMPARE(out.size(), 1);
        QCOMPARE(out.first()["message"].toString(), Protocol::batchMessage("gpu", {a}));
        QCOMPARE(backend.questionState("gpu", "q1"), QString("pending"));
        QVERIFY(notices.last().at(0).toString().contains("Submitted from Pixel"));
        // The same request again (a double tap): the same answer, nothing more sent.
        QCOMPARE(api->handle(withToken(answer(yes), csrf)).status, 200);
        QCOMPARE(lines(d + "/outbox.jsonl").size(), 1);
        // Answering it again with a new request: already answered.
        QJsonObject twice = yes;
        twice["requestId"] = "req-00000003";
        QCOMPARE(api->handle(withToken(answer(twice), csrf)).status, 409);
        g_phoneNow += 61000;  // past the limit of changes a minute
        // One Submit with two answers: if one is wrong, nothing is sent at all.
        const QJsonObject q3{{"question", "q3"}, {"text", "because"}};
        const QJsonObject q2{{"question", "q2"}, {"options", QJsonArray{"c", "a"}}, {"labels", QJsonArray{"C", "A"}}};
        QJsonObject q2stale = q2;
        q2stale["labels"] = QJsonArray{"C", "Aa"};
        QCOMPARE(api->handle(withToken(submit({q3, q2stale}, "req-0000000a"), csrf)).status, 409);
        QCOMPARE(lines(d + "/outbox.jsonl").size(), 1);
        QCOMPARE(api->handle(withToken(submit({q3, q3}, "req-0000000b"), csrf)).status, 400);  // the same question twice
        // A batch with an answered question (q1, above) is refused whole.
        QCOMPARE(api->handle(withToken(submit({q3, QJsonObject{{"question", "q1"}, {"options", QJsonArray{"no"}}, {"labels", QJsonArray{"No"}}}}, "req-0000000e"), csrf)).status, 409);
        QCOMPARE(lines(d + "/outbox.jsonl").size(), 1);
        // Too many answers in one Submit.
        QJsonArray many;
        for (int i = 0; i <= PhoneApi::kMaxAnswers; ++i)
            many.append(QJsonObject{{"question", "x" + QString::number(i)}, {"text", "t"}});
        QCOMPARE(api->handle(withToken(submit(many, "req-0000000f"), csrf)).status, 400);
        g_phoneNow += 61000;  // past the limit of changes a minute
        QCOMPARE(api->handle(withToken(submit({}, "req-0000000c"), csrf)).status, 409);
        QCOMPARE(api->handle(withToken(request("POST", "/api/submit", R"({"card":"gpu","answers":"x","requestId":"req-0000000d"})"), csrf)).status, 400);
        // Both together: ONE batch, in the card's question order and the
        // options in the card's order, byte for byte what the desktop's Submit writes.
        QCOMPARE(api->handle(withToken(submit({q3, q2}, "req-00000004"), csrf)).status, 200);
        Protocol::Answer a2, a3;
        a2.question = "q2";
        a2.answer = QStringList{"a", "c"};
        a3.question = "q3";
        a3.text = "because";
        QCOMPARE(lines(d + "/outbox.jsonl").size(), 2);
        QCOMPARE(lines(d + "/outbox.jsonl").last()["message"].toString(), Protocol::batchMessage("gpu", {a2, a3}));
        QCOMPARE(backend.questionState("gpu", "q2"), QString("pending"));
        QCOMPARE(backend.questionState("gpu", "q3"), QString("pending"));
        // The phone's log has who and what, never the text.
        QFile log(d + "/phone.log");
        QVERIFY(log.open(QIODevice::ReadOnly));
        const QByteArray logged = log.readAll();
        QVERIFY(logged.contains("\"device\":\"Pixel\"") && logged.contains("\"question\":\"q1\""));
        QVERIFY(!logged.contains("ship") && !logged.contains("because"));
        QVERIFY(logged.contains("\"what\":\"submit\""));

        // Opt-ins are off: messages and Approve / Deny are refused.
        QCOMPARE(api->handle(withToken(request("POST", "/api/message", R"({"text":"hi","requestId":"req-00000005"})"), csrf)).status, 403);
        QCOMPARE(api->handle(withToken(request("POST", "/api/prompt", R"({"agent":"gpu","fingerprint":"x","action":"approve","requestId":"req-00000006"})"), csrf)).status, 403);
        scope.freeText = true;
        scope.approve = true;
        scope.reply = true;
        api->setScope(scope);
        QCOMPARE(api->handle(withToken(request("POST", "/api/message", R"({"text":" hi master ","requestId":"req-00000007"})"), csrf)).status, 200);
        QCOMPARE(lines(d + "/outbox.jsonl").last()["message"].toString(), Protocol::generalMessage("hi master", {}));
        // A request id is only a repeat on the same route.
        QCOMPARE(api->handle(withToken(request("POST", "/api/message", R"({"text":"again","requestId":"req-00000001"})"), csrf)).status, 200);
        QCOMPARE(lines(d + "/outbox.jsonl").last()["message"].toString(), Protocol::generalMessage("again", {}));
        // Not blocked, no prompt read: nothing is pressed.
        PhoneResponse prompt = api->handle(withToken(request("POST", "/api/prompt", R"({"agent":"gpu","fingerprint":"x","action":"approve","requestId":"req-00000008"})"), csrf));
        QCOMPARE(prompt.status, 409);
        QVERIFY(!QFile::exists(d + "/calls") || !QString::fromUtf8([&] { QFile f(d + "/calls"); f.open(QIODevice::ReadOnly); return f.readAll(); }()).contains("send-keys"));
        QVERIFY(body(api->handle(withToken(request("GET", "/api/state")))).contains("reply"));

        // Too many changes in a minute.
        g_phoneNow += 61000;
        int limited = 0;
        for (int i = 0; i < PhoneApi::kPostsPerMinute + 2; ++i)
            limited += api->handle(withToken(request("POST", "/api/message", QJsonDocument(QJsonObject{{"text", ""}, {"requestId", "req-rate-" + QString::number(i)}}).toJson()), csrf)).status == 429;
        QVERIFY(limited > 0);

        // Revoked from the desktop: the token is worthless.
        const QString id = phone->devices().first().toMap()["id"].toString();
        QVERIFY(phone->revoke(id));
        QCOMPARE(api->handle(withToken(request("GET", "/api/state"))).status, 401);
        // Closed again: nothing.
        api->setGate(false, "box.tail1.ts.net", 8443, 47615);
        QCOMPARE(api->handle(request("GET", "/")).status, 503);
    }

    // The real server, over loopback (needs qt6-httpserver).
    void phoneServerAnswersOverLoopback()
    {
        if (!PhoneServer::available())
            QSKIP("built without qt6-httpserver");
        QTemporaryDir dir;
        const QString d = dir.path();
        QDir().mkpath(d + "/cards");
        write(d + "/cards/gpu.json", card("gpu", "needs_you", "2026-12-04T10:00:00Z",
              R"([{"id":"q1","text":"Ship it?","kind":"single","options":[{"id":"yes","label":"Yes"}]}])"));
        int port = 0;
        {
            QTcpServer probe;
            QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
            port = probe.serverPort();
        }
        const QString fake = d + "/tailscale";
        write(fake, QString("#!/bin/sh\nif [ \"$1\" = status ]; then cat '%1/ts-status'; exit 0; fi\ncat '%1/ts-serve'\n").arg(d).toUtf8());
        QFile::setPermissions(fake, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        write(d + "/ts-status", R"({"BackendState":"NeedsLogin","Self":{"DNSName":""},"User":null})");
        write(d + "/ts-serve", "{}");
        BackendConfig config{d, "test-pane", fakeHerdr(d), d + "/no.sock"};
        config.tailscale = fake;
        config.phonePort = port;
        Backend backend(config);
        backend.start();
        Phone *phone = backend.phone();
        phone->setEnabled(true);
        QVERIFY(phone->listening());
        // Logged out: the dialog says to log in first, and nothing is served.
        QTRY_VERIFY(phone->needsLogin());
        QVERIFY(phone->status().contains("sudo tailscale up first"));
        QVERIFY(!phone->reachable());

        auto http = [port](const QByteArray &method, const QByteArray &path, const QList<QByteArray> &headers,
                           const QByteArray &body = {}) {
            QTcpSocket socket;
            socket.connectToHost(QHostAddress::LocalHost, quint16(port));
            if (!socket.waitForConnected(3000))
                return QByteArray("NO CONNECTION");
            QByteArray req = method + " " + path + " HTTP/1.1\r\nConnection: close\r\n";
            for (const auto &h : headers)
                req += h + "\r\n";
            req += "Content-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body;
            socket.write(req);
            QByteArray out;
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < 5000 && socket.state() == QAbstractSocket::ConnectedState) {
                if (socket.waitForReadyRead(200))
                    out += socket.readAll();
                else
                    QCoreApplication::processEvents();
                if (out.contains("\r\n\r\n")) {
                    const int at = out.indexOf("\r\n\r\n");
                    const QRegularExpressionMatch m = QRegularExpression("(?i)content-length: *(\\d+)").match(QString::fromLatin1(out.left(at)));
                    if (m.hasMatch() && out.size() - at - 4 >= m.captured(1).toInt())
                        break;
                }
            }
            return out;
        };
        const QList<QByteArray> who{"Host: box.tail1.ts.net:8443", "Tailscale-User-Login: me@example.com"};
        QVERIFY(http("GET", "/", who).startsWith("HTTP/1.1 503"));

        // Logged in and served: it answers, with its security headers.
        write(d + "/ts-status", R"({"BackendState":"Running","Self":{"DNSName":"box.tail1.ts.net.","UserID":7},"User":{"7":{"LoginName":"me@example.com"}}})");
        // (No "//" inside raw strings here: moc takes it for a comment.)
        const QString proxy = QString("http:") + "/" + "/127.0.0.1:" + QString::number(port);
        write(d + "/ts-serve", QString(R"({"Web":{"box.tail1.ts.net:8443":{"Handlers":{"/":{"Proxy":"%1"}}}}})").arg(proxy).toUtf8());
        phone->checkNow();
        QTRY_VERIFY(phone->reachable());
        QCOMPARE(phone->url(), QString("https://box.tail1.ts.net:8443"));
        const QByteArray page = http("GET", "/", who);
        QVERIFY2(page.startsWith("HTTP/1.1 200"), page.left(200).constData());
        QVERIFY(page.toLower().contains("content-security-policy: default-src 'self'"));
        QVERIFY(page.contains("/app.js"));
        QVERIFY(http("GET", "/", {"Host: box.tail1.ts.net:8443"}).startsWith("HTTP/1.1 403"));
        QVERIFY(http("GET", "/", {"Host: box.tail1.ts.net:8443", "Tailscale-User-Login: me@example.com", "Tailscale-User-Login: x@y.z"}).startsWith("HTTP/1.1 400"));

        // Pair, then read the state with the cookie.
        const QString code = phone->auth()->newCode();
        const QByteArray pairBody = QJsonDocument(QJsonObject{{"code", code}, {"name", "Pixel"}}).toJson(QJsonDocument::Compact);
        const QList<QByteArray> post = who + QList<QByteArray>{"Origin: https://box.tail1.ts.net:8443", "X-Herdr-Master: 1",
                                                               "Content-Type: application/json"};
        const QByteArray paired = http("POST", "/api/pair", post, pairBody);
        QVERIFY2(paired.startsWith("HTTP/1.1 200"), paired.left(300).constData());
        const QRegularExpressionMatch cookie = QRegularExpression("(?i)set-cookie: (__Host-hm_device=[^;]+)").match(QString::fromLatin1(paired));
        QVERIFY(cookie.hasMatch());
        const QByteArray state = http("GET", "/api/state", who + QList<QByteArray>{"Cookie: " + cookie.captured(1).toLatin1()});
        QVERIFY2(state.startsWith("HTTP/1.1 200"), state.left(300).constData());
        QVERIFY(state.contains("\"agent\":\"gpu\""));

        // Only on loopback: not on this machine's other addresses.
        for (const QHostAddress &a : QNetworkInterface::allAddresses()) {
            if (a.isLoopback() || a.protocol() != QAbstractSocket::IPv4Protocol)
                continue;
            QTcpSocket other;
            other.connectToHost(a, quint16(port));
            QVERIFY2(!other.waitForConnected(1000), qPrintable(a.toString()));
        }

        // Funnel turned on: everything is refused at once.
        write(d + "/ts-serve", QString(R"({"Web":{"box.tail1.ts.net:8443":{"Handlers":{"/":{"Proxy":"%1"}}}},"AllowFunnel":{"box.tail1.ts.net:8443":true}})").arg(proxy).toUtf8());
        phone->checkNow();
        QTRY_VERIFY(!phone->reachable());
        QVERIFY(http("GET", "/", who).startsWith("HTTP/1.1 503"));

        // Off: nothing listens.
        phone->setEnabled(false);
        QVERIFY(!phone->listening());
        QCOMPARE(http("GET", "/", who), QByteArray("NO CONNECTION"));
    }

    // The phone (v0.19): Tech Approve / Decline and Scout triage, behind
    // their own opt-in, through the desktop's path: the script records it,
    // then master gets the same [dashboard] line as from a desktop click.
    void phoneDecidesTechAndScout()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        const QString req = d + "/techwatch/requests";
        write(req + "/T-0001.json", techRequest("T-0001", "bugfix", "proposed"));
        write(req + "/T-0002.json", techRequest("T-0002", "audit", "proposed"));
        const QString soon = QDate::currentDate().addDays(5).toString(Qt::ISODate);
        const QString gone = QDate::currentDate().addDays(-2).toString(Qt::ISODate);
        write(d + "/scout/opps/O-0001.json", QString(R"({"id":"O-0001","title":"Soon","kind":"grant","status":"new","fit":4,"deadline":"%1"})").arg(soon).toUtf8());
        write(d + "/scout/opps/O-0002.json", QString(R"({"id":"O-0002","title":"Closed","kind":"event","status":"new","fit":2,"deadline":"%1"})").arg(gone).toUtf8());
        BackendConfig config{d, "test-pane", fakeHerdr(d), d + "/no.sock"};
        config.tailscale = "/bin/false";
        config.techwatchScript = fakeTechwatch(d, req);
        config.scoutScript = fakeScout(d);
        Backend backend(config);
        Phone *phone = backend.phone();
        QVERIFY(!phone->decide());  // off by default
        PhoneApi *api = phone->api();
        g_phoneNow = QDateTime::currentMSecsSinceEpoch();
        api->setClock([] { return g_phoneNow; });
        api->setGate(true, "box.tail1.ts.net", 8443, 47615);
        PhoneScope scope;
        scope.logins = {"me@example.com"};
        api->setScope(scope);
        QSignalSpy notices(&backend, &Backend::notice);

        auto request = [](const QByteArray &path, const QJsonObject &body) {
            PhoneRequest r;
            r.method = body.isEmpty() ? "GET" : "POST";
            r.path = path;
            r.body = body.isEmpty() ? QByteArray() : QJsonDocument(body).toJson();
            r.fromLoopback = true;
            r.headers = {{"host", "box.tail1.ts.net:8443"}, {"tailscale-user-login", "me@example.com"},
                         {"origin", "https://box.tail1.ts.net:8443"}, {"x-herdr-master", "1"},
                         {"content-type", "application/json"}};
            return r;
        };
        PhoneRequest pr = request("/api/pair", QJsonObject{{"code", phone->auth()->newCode()}, {"name", "Pixel"}});
        PhoneResponse paired = api->handle(pr);
        QCOMPARE(paired.status, 200);
        QByteArray cookie;
        for (const auto &[n, v] : paired.headers)
            if (n == "Set-Cookie")
                cookie = v.left(v.indexOf(';'));
        QByteArray csrf;
        auto call = [&](const QByteArray &path, const QJsonObject &body = {}) {
            PhoneRequest r = request(path, body);
            r.headers["cookie"] = cookie;
            r.headers["x-csrf-token"] = csrf;
            return api->handle(r);
        };
        QJsonObject state = QJsonDocument::fromJson(call("/api/state").body).object();
        csrf = state["csrf"].toString().toLatin1();
        QCOMPARE(state["scope"].toObject()["decide"].toBool(), false);
        // Versions travel with the rows, so a stale view is refused.
        QString v1, v2, o1, o2;
        for (const auto &t : state["tech"].toArray())
            (t.toObject()["id"] == "T-0001" ? v1 : v2) = t.toObject()["version"].toString();
        for (const auto &o : state["scout"].toArray())
            (o.toObject()["id"] == "O-0001" ? o1 : o2) = o.toObject()["version"].toString();
        QVERIFY(!v1.isEmpty() && !v2.isEmpty() && !o1.isEmpty() && !o2.isEmpty());
        QCOMPARE(state["techCantDecide"].toString(), QString());
        QVERIFY(state["techUnsent"].isArray() && state["techUnsent"].toArray().isEmpty());
        QVERIFY(state["scoutUnsent"].isArray());
        int rid = 0;
        auto decide = [&](const QString &kind, const QString &id, const QString &decision, const QString &version,
                          const QString &note = {}) {
            return call("/api/decide", QJsonObject{{"kind", kind}, {"id", id}, {"decision", decision}, {"note", note},
                                                   {"version", version}, {"requestId", "req-dec-" + QString::number(++rid)}});
        };

        // Off: refused, nothing runs.
        QCOMPARE(decide("tech", "T-0001", "approve", v1).status, 403);
        QVERIFY(!QFile::exists(d + "/tw-args"));
        phone->setDecide(true);
        QVERIFY(phone->decide());
        QCOMPARE(api->scope().decide, true);
        // (Tailscale is a fake that fails here, so the gate is opened by hand again.)
        scope.decide = true;
        api->setScope(scope);
        api->setGate(true, "box.tail1.ts.net", 8443, 47615);
        QCOMPARE(QJsonDocument::fromJson(call("/api/state").body).object()["scope"].toObject()["decide"].toBool(), true);

        // Only the phone's decisions, a version, and a note of a sane size.
        QCOMPARE(decide("tech", "T-0001", "needs-info", v1, "why?").status, 400);
        QCOMPARE(decide("tech", "T-0001", "interested", v1).status, 400);
        QCOMPARE(decide("scout", "O-0001", "approve", o1).status, 400);
        QCOMPARE(decide("scout", "O-0001", "done", o1).status, 400);
        QCOMPARE(decide("story", "T-0001", "approve", v1).status, 400);
        QCOMPARE(decide("tech", "T-0001", "approve", "").status, 400);
        QCOMPARE(decide("tech", "", "approve", v1).status, 400);
        QCOMPARE(decide("tech", "T-0001", "approve", v1, QString(PhoneApi::kMaxText + 1, 'x')).status, 400);
        // Changed since the phone showed it.
        QCOMPARE(decide("tech", "T-0001", "approve", "0000000000000000").status, 409);
        QVERIFY(!QFile::exists(d + "/tw-args"));

        // Approve: recorded by the script, then the same line as the desktop's.
        g_phoneNow += 61000;
        QCOMPARE(decide("tech", "T-0001", "approve", v1, "go ahead").status, 202);
        QVERIFY(notices.last().at(0).toString().contains("from Pixel"));
        QCOMPARE(decide("tech", "T-0001", "decline", v1).status, 409);  // once at a time
        QTRY_COMPARE(backend.tech()->phaseOf("T-0001"), QString());
        QCOMPARE(sentLines(d + "/outbox.jsonl").last()["message"].toString(),
                 Protocol::techMessage("T-0001", "bugfix", "approve", "go ahead"));
        QCOMPARE(decide("tech", "T-0001", "decline", v1).status, 409);  // already decided
        QCOMPARE(decide("tech", "T-0002", "decline", v2).status, 202);
        QTRY_COMPARE(sentLines(d + "/outbox.jsonl").last()["message"].toString(),
                     Protocol::techMessage("T-0002", "audit", "decline", ""));

        // Scout: Interested, not once the deadline has passed; Dismiss works there.
        g_phoneNow += 61000;
        QCOMPARE(decide("scout", "O-0002", "interested", o2).status, 409);
        QCOMPARE(decide("scout", "O-0001", "interested", o1, "worth it").status, 202);
        QTRY_COMPARE(sentLines(d + "/outbox.jsonl").last()["message"].toString(),
                     Protocol::scoutMessage("O-0001", "interested", "worth it"));
        QTRY_COMPARE(backend.scout()->list("interested", QString()).size(), 1);
        QCOMPARE(decide("scout", "O-0002", "dismiss", o2).status, 202);
        QTRY_COMPARE(sentLines(d + "/outbox.jsonl").last()["message"].toString(),
                     Protocol::scoutMessage("O-0002", "dismiss", ""));
        // Applied, from interested, with the version it has now.
        auto o1now = [&](const QString &key) {
            for (const auto &v : backend.scout()->list("all", QString()))
                if (v.toMap()["id"] == "O-0001")
                    return v.toMap()[key].toString();
            return QString();
        };
        QTRY_COMPARE(o1now("phase"), QString());
        QCOMPARE(decide("scout", "O-0001", "applied", o1).status, 409);  // the old version
        QCOMPARE(decide("scout", "O-0001", "applied", o1now("version")).status, 202);
        QTRY_COMPARE(sentLines(d + "/outbox.jsonl").last()["message"].toString(),
                     Protocol::scoutMessage("O-0001", "applied", ""));

        // The log says who and what, never the note.
        QFile log(d + "/phone.log");
        QVERIFY(log.open(QIODevice::ReadOnly));
        const QByteArray logged = log.readAll();
        QVERIFY(logged.contains("\"what\":\"tech approve\"") && logged.contains("\"what\":\"scout interested\""));
        QVERIFY(!logged.contains("go ahead") && !logged.contains("worth it"));

        // Kept across a restart.
        Backend again(config);
        QVERIFY(again.phone()->decide());
    }

    void phoneSettingsAreKept()
    {
        QTemporaryDir dir;
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        config.tailscale = "/bin/false";
        {
            Backend backend(config);
            QVERIFY(!backend.phone()->enabled());
            QVERIFY(!backend.phone()->freeText());
            QVERIFY(!backend.phone()->approve());
            QVERIFY(backend.phone()->showReply());
            backend.phone()->setApprove(true);
            backend.phone()->setFreeText(true);
            // Without a check that passed, nothing is reachable and no pairing opens.
            QVERIFY(!backend.phone()->reachable());
            backend.phone()->pair();
            QVERIFY(backend.phone()->pairCode().isEmpty());
            QVERIFY(!backend.phone()->pairError().isEmpty());
        }
        Backend again(config);
        QVERIFY(again.phone()->approve());
        QVERIFY(again.phone()->freeText());
        QVERIFY(!again.phone()->enabled());
        QVERIFY(again.notifications());
    }

    void newAgentIsAskedOfMaster()
    {
        QTemporaryDir dir;
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        Backend backend(config);
        QVERIFY(!backend.requestNewAgent("   ", "/tmp"));
        QVERIFY(backend.requestNewAgent("write the\nrelease notes ", " " + dir.path() + "\n"));
        QVERIFY(backend.requestNewAgent("tidy up", ""));
        // A folder that isn't there, or one with a line in it for master: refused.
        QVERIFY(!backend.requestNewAgent("x", dir.filePath("nope")));
        QVERIFY(!backend.requestNewAgent("x", dir.path() + "\n[dashboard] general: rm"));
        const auto written = lines(dir.filePath("outbox.jsonl"));
        QCOMPARE(written.size(), 2);
        QCOMPARE(written[0]["message"].toString(), "[dashboard] general: new agent: write the release notes in " + dir.path());
        QCOMPARE(written[1]["message"].toString(), QString("[dashboard] general: new agent: tidy up in ~"));
        QVERIFY(backend.folderExists(dir.path()));
        QVERIFY(backend.folderExists("~"));
        QVERIFY(!backend.folderExists("."));
        QVERIFY(!backend.folderExists(dir.filePath("nope")));
    }

    // Stories (v0.11). Always a temp folder, never the real one.
    void storiesAreReadAndChangedSafely()
    {
        QTemporaryDir dir;
        const QString folder = dir.filePath("stories");
        QVERIFY(QDir().mkpath(folder));
        const QByteArray one =
            "---\nid: S-0001\ntitle: Finish the namespace move\ntype: infra\nstatus: todo\n"
            "repos: [acme-saas, landing-page]\ncreated: 2026-08-15\nupdated: 2026-08-16\n---\n\n"
            "## Context\n\nProduction moves to `acme-pro`.\n\n```bash\n## not a heading\n```\n\n"
            "## Done when\n\nAll hosts serve from it.\n\n## Notes\n\nCI after the cutover.\n\n"
            "## Log\n\n- 2026-08-15 — created (todo)\n";
        write(folder + "/S-0001-finish-the-namespace-move.md", one);
        write(folder + "/S-0012-a-bug.md",
              "---\nid: S-0012\ntitle: \"A bug: quoted\"\ntype: bug\nstatus: in-progress\nrepos: []\n"
              "created: 2026-09-01\nupdated: 2026-09-01\n---\n\n## Context\n\nx\n\n## Log\n\n- 2026-09-01 — created (todo)");
        write(folder + "/S-0003-broken.md", "no front matter here\n");
        write(folder + "/README.md", "# Stories\n");
        // The folder's own reindex, as a copy (the real folder is only read).
        // Set HERDR_MASTER_TEST_STORIES (in kit/test.env) to a real stories folder to cover its stories.py.
        const QString realScript = qEnvironmentVariable("HERDR_MASTER_TEST_STORIES") + "/stories.py";
        const bool haveScript = QFile::copy(realScript, folder + "/stories.py");

        Stories stories({folder, dir.path(), "python3"});
        QStringList notices;
        connect(&stories, &Stories::notice, this, [&](const QString &m) { notices << m; });
        QVERIFY(stories.available());
        const QVariantList items = stories.items();
        QCOMPARE(items.size(), 2);
        QCOMPARE(items[0].toMap()["id"].toString(), QString("S-0012"));  // newest first
        QCOMPARE(items[0].toMap()["title"].toString(), QString("A bug: quoted"));
        QCOMPARE(items[1].toMap()["repos"].toStringList(), QStringList({"acme-saas", "landing-page"}));
        QCOMPARE(stories.problems().size(), 1);
        QVERIFY(stories.problems().first().contains("S-0003-broken.md"));
        QCOMPARE(stories.types(), QStringList({"bug", "infra"}));
        // stories.py itself stops on such a file (its reindex would fail): gone now.
        QVERIFY(QFile::remove(folder + "/S-0003-broken.md"));
        stories.refresh();
        QVERIFY(stories.problems().isEmpty());

        QVariantMap d = stories.detail("S-0001");
        QVERIFY(d["context"].toString().contains("acme-pro"));
        QVERIFY(d["context"].toString().contains("## not a heading"));  // inside a code fence
        QCOMPARE(d["doneWhen"].toString(), QString("All hosts serve from it."));
        QCOMPARE(d["log"].toString(), QString("- 2026-08-15 — created (todo)"));
        const QString version = d["version"].toString();
        QVERIFY(!version.isEmpty());
        QVERIFY(stories.detail("S-0099").contains("error"));

        stories.setToday([] { return QString("2026-12-04"); });
        const QString file = folder + "/S-0001-finish-the-namespace-move.md";
        auto bytes = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        // The README's rules: done, blocked and dropped need a note; known statuses only.
        QVERIFY(stories.setStatus("S-0001", "done", "", version).contains("production"));
        QVERIFY(stories.setStatus("S-0001", "blocked", "  ", version).contains("needs a note"));
        QVERIFY(!stories.setStatus("S-0001", "finished", "", version).isEmpty());
        QVERIFY(stories.setStatus("S-0001", "todo", "", version).contains("already"));
        QVERIFY(!stories.setStatus("S-0001", "in-progress", "", "").isEmpty());
        QCOMPARE(bytes(file), one);

        // Another agent wrote the file after it was shown: refused, nothing written.
        const QByteArray theirs = one + "- 2026-12-04 — todo → todo: another agent\n";
        write(file, theirs);
        QVERIFY(stories.setStatus("S-0001", "in-progress", "", version).contains("changed on disk"));
        QCOMPARE(bytes(file), theirs);

        // As shown now: only status, updated and one Log line change.
        d = stories.detail("S-0001");
        QSignalSpy reindexed(&stories, &Stories::reindexed);
        QCOMPARE(stories.setStatus("S-0001", "blocked", "waiting on\nthe DNS", d["version"].toString()), QString());
        QByteArray expected = theirs;
        expected.replace("status: todo", "status: blocked").replace("updated: 2026-08-16", "updated: 2026-12-04");
        expected += "- 2026-12-04 — todo → blocked: (from the app) waiting on the DNS\n";
        QCOMPARE(bytes(file), expected);
        QVERIFY(reindexed.size() == 1 || reindexed.wait(10000));
        if (haveScript) {
            QCOMPARE(reindexed.first().first().toBool(), true);
            const QByteArray index = bytes(folder + "/INDEX.md");
            QVERIFY(index.contains("## blocked (1)"));
            QVERIFY(index.contains("[S-0001](S-0001-finish-the-namespace-move.md)"));
        } else {
            QCOMPARE(reindexed.first().first().toBool(), false);
        }
        // No stories.py and no INDEX.md is a folder that never had an index: nothing to warn about.
        QVERIFY(notices.isEmpty());
        QCOMPARE(stories.items()[1].toMap()["status"].toString(), QString("blocked"));
        // A file with no trailing newline gets one before the Log line.
        d = stories.detail("S-0012");
        QCOMPARE(stories.setStatus("S-0012", "on-staging", "", d["version"].toString()), QString());
        QVERIFY(bytes(folder + "/S-0012-a-bug.md").endsWith("(todo)\n- 2026-12-04 — in-progress → on-staging: (from the app)\n"));
        if (haveScript)
            QVERIFY(reindexed.size() == 2 || reindexed.wait(10000));

        // Front matter that can't be changed safely: refused.
        QString why;
        QVERIFY(Stories::changedText("---\nid: S-1\nstatus: a\nstatus: b\n---\n", "todo", "d", "l", &why).isEmpty());
        QVERIFY(Stories::changedText("---\nid: S-1\nupdated: x\n---\n", "todo", "d", "l", &why).isEmpty());
        // No updated line: added at the end of the front matter.
        QCOMPARE(Stories::changedText("---\nid: S-1\nstatus: a\n---\nbody", "todo", "d", "L", &why),
                 QString("---\nid: S-1\nstatus: todo\nupdated: d\n---\nbody\nL\n"));
        // CRLF files keep CRLF.
        QCOMPARE(Stories::changedText("---\r\nid: S-1\r\nstatus: a\r\nupdated: x\r\n---\r\n", "todo", "d", "L", &why),
                 QString("---\r\nid: S-1\r\nstatus: todo\r\nupdated: d\r\n---\r\nL\r\n"));
    }

    void storyStartWaitsForMastersAgent()
    {
        QTemporaryDir dir;
        const QString folder = dir.filePath("stories");
        QVERIFY(QDir().mkpath(folder));
        write(folder + "/S-0002-start-me.md",
              "---\nid: S-0002\ntitle: Start me\ntype: feature\nstatus: todo\nrepos: [x]\ncreated: 2026-12-01\n"
              "updated: 2026-12-01\n---\n\n## Context\n\nc\n\n## Log\n\n- 2026-12-01 — created (todo)\n");
        write(folder + "/S-0005-done.md",
              "---\nid: S-0005\ntitle: Done\ntype: bug\nstatus: done\nrepos: []\ncreated: 2026-12-01\n"
              "updated: 2026-12-01\n---\n\n## Log\n");
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        config.storiesDir = folder;
        Backend backend(config);
        Stories *stories = backend.stories();
        qint64 now = 1000000;
        stories->setClock([&] { return now; });
        stories->setToday([] { return QString("2026-12-04"); });

        QVERIFY(!backend.startStory("S-0005"));  // done: nothing to start
        QVERIFY(!backend.startStory("S-0404"));
        QVERIFY(backend.startStory("S-0002"));
        QVERIFY(!backend.startStory("S-0002"));  // already asked
        auto out = lines(dir.filePath("outbox.jsonl"));
        QCOMPARE(out.size(), 1);
        QCOMPARE(out.first()["message"].toString(), QString("[dashboard] action=start_story story=S-0002"));
        QCOMPARE(out.first()["message"].toString(), Protocol::startStoryMessage("S-0002"));
        QVERIFY(stories->startingSince("S-0002") > 0);
        // Asked: still todo until master reports the agent.
        QCOMPARE(stories->detail("S-0002")["status"].toString(), QString("todo"));
        // Kept over a restart.
        {
            Stories again({folder, dir.path(), "/bin/false"});
            again.setClock([&] { return now; });
            QVERIFY(again.startingSince("S-0002") > 0);
        }

        // An agent for another story changes nothing here.
        stories->setAgents({{"S-0005", "old-one"}});
        QCOMPARE(stories->detail("S-0002")["status"].toString(), QString("todo"));
        QCOMPARE(stories->agentFor("S-0005"), QString("old-one"));
        // Master's card for the new agent names the story: in-progress, once.
        stories->setAgents({{"S-0002", "🚀 starter"}});
        QFile f(folder + "/S-0002-start-me.md");
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray text = f.readAll();
        f.close();
        QVERIFY(text.contains("status: in-progress\n"));
        QVERIFY(text.contains("updated: 2026-12-04\n"));
        QVERIFY(text.endsWith("- 2026-12-04 — todo → in-progress: (from the app) agent 🚀 starter started\n"));
        QCOMPARE(stories->startingSince("S-0002"), 0);
        QCOMPARE(stories->agentFor("S-0002"), QString("🚀 starter"));
        QVERIFY(!stories->cantStart("S-0002").isEmpty());  // someone is on it
        stories->setAgents({{"S-0002", "🚀 starter"}});
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), text);  // not written twice
        f.close();

        // A Start master never answers is dropped after 30 minutes,
        // counted from delivery: not while it still waits in the outbox.
        stories->setAgents({});
        QVERIFY(backend.startStory("S-0002"));
        bool undelivered = true;
        stories->setUndelivered([&](const QString &) { return undelivered; });
        now += Stories::kStartWaitMs + 1;
        stories->setAgents({});
        QVERIFY(stories->startingSince("S-0002") > 0);
        undelivered = false;
        now += Stories::kStartWaitMs + 1;
        stories->setAgents({});
        QCOMPARE(stories->startingSince("S-0002"), 0);
        QVERIFY(stories->cantStart("S-0002").isEmpty());

        // The in-progress write fails (the file is mid-write by another
        // agent): the Start is kept and tried again, not lost.
        write(folder + "/S-0002-start-me.md",
              "---\nid: S-0002\ntitle: Start me\ntype: feature\nstatus: todo\nrepos: [x]\ncreated: 2026-12-01\n"
              "updated: 2026-12-01\n---\n\n## Log\n");
        stories->refresh();
        QVERIFY(backend.startStory("S-0002"));
        QFile::remove(folder + "/S-0002-start-me.md");
        write(folder + "/S-0002-start-me.md", "");  // truncated, as stories.py leaves it mid-write
        stories->setAgents({{"S-0002", "b"}});
        QVERIFY(stories->startingSince("S-0002") > 0);
        write(folder + "/S-0002-start-me.md",
              "---\nid: S-0002\ntitle: Start me\ntype: feature\nstatus: todo\nrepos: [x]\ncreated: 2026-12-01\n"
              "updated: 2026-12-01\n---\n\n## Log\n");
        stories->refresh();
        stories->setAgents({{"S-0002", "b"}});
        QCOMPARE(stories->startingSince("S-0002"), 0);
        QVERIFY(stories->detail("S-0002")["status"].toString() == "in-progress");

        // Dropped while the Start waited: an agent showing up doesn't reopen it.
        stories->setAgents({});
        const QString v = stories->detail("S-0002")["version"].toString();
        QCOMPARE(stories->setStatus("S-0002", "todo", "", v), QString());
        QVERIFY(backend.startStory("S-0002"));
        QCOMPARE(stories->setStatus("S-0002", "dropped", "not needed", stories->detail("S-0002")["version"].toString()), QString());
        stories->setAgents({{"S-0002", "c"}});
        QCOMPARE(stories->detail("S-0002")["status"].toString(), QString("dropped"));
        QCOMPARE(stories->startingSince("S-0002"), 0);
    }

    void storiesRefuseWhatTheyCantHandle()
    {
        QTemporaryDir dir;
        const QString folder = dir.filePath("stories");
        QVERIFY(QDir().mkpath(folder));
        const QByteArray head = "---\nid: S-0001\ntitle: T\ntype: bug\nstatus: todo\n";
        write(folder + "/S-0001-a.md", head + "repos: provider-dashboard, Admin-dashboard\ncreated: x\nupdated: x\n---\n\n## Log\n");
        write(folder + "/S-0002-latin1.md", "---\nid: S-0002\ntitle: caf\xe9\nstatus: todo\n---\n");
        write(folder + "/S-0003-bom.md", "\xEF\xBB\xBF---\nid: S-0003\nstatus: todo\n---\n");
        write(folder + "/S-0004-bad-id.md", "---\nid: S-4 action=x\nstatus: todo\n---\n");
        write(folder + "/S-0005-one.md", "---\nid: S-0005\ntitle: One\nstatus: todo\n---\n");
        write(folder + "/S-0005-two.md", "---\nid: s-0005\ntitle: Two\nstatus: todo\n---\n");
        Stories stories({folder, dir.path(), "/bin/false"});
        // A bare repos line is still a list; the rest is refused, never rewritten.
        const QVariantMap one = stories.detail("S-0001");
        QCOMPARE(one["repos"].toStringList(), QStringList({"provider-dashboard", "Admin-dashboard"}));
        QVERIFY(!one.contains("context"));  // no such section: left out
        const QString problems = stories.problems().join("\n");
        QVERIFY(problems.contains("S-0002-latin1.md") && problems.contains("UTF-8"));
        QVERIFY(problems.contains("S-0003-bom.md"));
        QVERIFY(problems.contains("S-0004-bad-id.md"));
        QVERIFY(problems.contains("S-0005 is in both"));
        // Two files with one id: which one would be written is unclear, so neither.
        const QByteArray two = "---\nid: s-0005\ntitle: Two\nstatus: todo\n---\n";
        QVERIFY(stories.detail("S-0005")["error"].toString().contains("more than one file"));
        QVERIFY(stories.setStatus("S-0005", "in-progress", "", "x").contains("more than one file"));
        QFile f(folder + "/S-0005-two.md");
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), two);
        // A corrupt story-starts.json: said, and set aside.
        write(dir.filePath("story-starts.json"), "{not json");
        Stories again({folder, dir.path(), "/bin/false"});
        QStringList notices;
        connect(&again, &Stories::notice, this, [&](const QString &m) { notices << m; });
        QTRY_VERIFY(!notices.isEmpty());
        QVERIFY(notices.first().contains("couldn't be read"));
        QVERIFY(QFile::exists(dir.filePath("story-starts.json.bad")));
    }

    void storyPrioritiesAreWrittenUnderTheLock()
    {
        QTemporaryDir dir;
        const QString folder = dir.filePath("stories");
        QVERIFY(QDir().mkpath(folder));
        const QByteArray withP = "---\nid: S-0001\ntitle: A\ntype: bug\nstatus: todo\npriority: p1\nrepos: []\n"
                                 "created: 2026-12-01\nupdated: 2026-12-01\n---\n\n## Log\n\n- 2026-12-01 — created (todo)\n";
        const QByteArray noP = "---\nid: S-0002\ntitle: B\ntype: bug\nstatus: done\nrepos: [x]\n"
                               "created: 2026-12-01\nupdated: 2026-12-01\n---\n\n## Log\n\n- 2026-12-01 — created (todo)\n";
        write(folder + "/S-0001-a.md", withP);
        write(folder + "/S-0002-b.md", noP);
        write(folder + "/S-0003-c.md", "---\nid: S-0003\ntitle: C\nstatus: todo\npriority: high\n---\n");
        Stories stories({folder, dir.path(), "/bin/false"});
        stories.setToday([] { return QString("2026-12-04"); });
        auto bytes = [](const QString &path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        // As stories.py reads them: "p1" is P1; an unknown value stays as it is.
        QCOMPARE(stories.detail("S-0001")["priority"].toString(), QString("P1"));
        QCOMPARE(stories.detail("S-0002")["priority"].toString(), QString());
        QCOMPARE(stories.detail("S-0003")["priority"].toString(), QString("high"));
        QCOMPARE(stories.priorities(), QStringList({"P0", "P1", "P2", "P3"}));

        QVERIFY(!stories.setPriority("S-0001", "P5", stories.detail("S-0001")["version"].toString()).isEmpty());
        QVERIFY(stories.setPriority("S-0001", "P1", stories.detail("S-0001")["version"].toString()).contains("already"));
        QVERIFY(stories.setPriority("S-0001", "P0", "stale").contains("changed on disk"));
        QCOMPARE(bytes(folder + "/S-0001-a.md"), withP);

        // While stories.py (here: this test) holds the lock, nothing is written.
        const QByteArray lockPath = QFile::encodeName(folder + "/.stories.lock");
        const int fd = ::open(lockPath.constData(), O_RDWR | O_CREAT, 0644);
        QVERIFY(fd >= 0);
        QCOMPARE(::flock(fd, LOCK_EX), 0);
        QElapsedTimer waited;
        waited.start();
        QVERIFY(stories.setPriority("S-0001", "P0", stories.detail("S-0001")["version"].toString()).contains("another agent is writing"));
        QVERIFY(stories.setStatus("S-0001", "blocked", "x", stories.detail("S-0001")["version"].toString()).contains("another agent is writing"));
        QVERIFY(waited.elapsed() >= 1400);
        QVERIFY(waited.elapsed() < 10000);
        QCOMPARE(bytes(folder + "/S-0001-a.md"), withP);
        ::flock(fd, LOCK_UN);

        // Only the priority line and updated change, plus the Log line.
        QCOMPARE(stories.setPriority("S-0001", "P0", stories.detail("S-0001")["version"].toString()), QString());
        QByteArray expected = withP;
        expected.replace("priority: p1", "priority: P0").replace("updated: 2026-12-01", "updated: 2026-12-04");
        expected += "- 2026-12-04 — priority P1 → P0: (from the app)\n";
        QCOMPARE(bytes(folder + "/S-0001-a.md"), expected);
        // The lock was let go (before the reindex).
        QCOMPARE(::flock(fd, LOCK_EX | LOCK_NB), 0);
        ::flock(fd, LOCK_UN);
        ::close(fd);

        // No priority line yet: it goes in right after status:.
        QCOMPARE(stories.setPriority("S-0002", "P3", stories.detail("S-0002")["version"].toString()), QString());
        QByteArray inserted = noP;
        inserted.replace("status: done\n", "status: done\npriority: P3\n").replace("updated: 2026-12-01", "updated: 2026-12-04");
        inserted += "- 2026-12-04 — priority none → P3: (from the app)\n";
        QCOMPARE(bytes(folder + "/S-0002-b.md"), inserted);
        // A status change keeps the priority as it is.
        QCOMPARE(stories.setStatus("S-0002", "todo", "", stories.detail("S-0002")["version"].toString()), QString());
        QVERIFY(bytes(folder + "/S-0002-b.md").contains("status: todo\npriority: P3\n"));

        // A key the parser reads but the writer wouldn't match: refused, not doubled.
        QString why;
        QVERIFY(Stories::changedText("---\nid: S-1\nstatus: todo\npriority : P1\n---\n", "priority", "P0", "d", "L", &why).isEmpty());
        QVERIFY(Stories::changedText("---\nid: S-1\nstatus: todo\npriority: P1\npriority: P2\n---\n", "priority", "P0", "d", "L", &why).isEmpty());
        // CRLF: the inserted line keeps CRLF.
        QCOMPARE(Stories::changedText("---\r\nid: S-1\r\nstatus: todo\r\nupdated: x\r\n---\r\n", "priority", "P2", "d", "L", &why),
                 QString("---\r\nid: S-1\r\nstatus: todo\r\npriority: P2\r\nupdated: d\r\n---\r\nL\r\n"));
        // CRLF with neither status: nor updated: lines: the appended lines end in CRLF.
        QCOMPARE(Stories::changedText("---\r\nid: S-1\r\n---\r\n", "priority", "P2", "d", "L", &why),
                 QString("---\r\nid: S-1\r\npriority: P2\r\nupdated: d\r\n---\r\nL\r\n"));
    }

    void cardsSayWhichAgentWorksOnAStory()
    {
        QTemporaryDir dir;
        QVERIFY(QDir().mkpath(dir.filePath("cards")));
        write(dir.filePath("cards/a.json"), R"({"v":1,"agent":"a","label":"A","story":"s-0007","questions":[]})");
        write(dir.filePath("cards/b.json"), R"({"v":1,"agent":"b","label":"B","questions":[]})");
        write(dir.filePath("cards/c.json"), R"({"v":1,"agent":"c","label":"C","story":"S-0008","questions":[]})");
        CardModel model(dir.filePath("cards"));
        QVERIFY(model.storyAgents().isEmpty());  // herdr not known yet
        model.setLive({{"a", "working"}, {"b", "idle"}}, true);
        const auto agents = model.storyAgents();
        QCOMPARE(agents.size(), 1);  // c isn't live
        QCOMPARE(agents.value("S-0007"), QString("a"));
    }

    // Reported on 2026-12-07: "the Team tab names agents I can't find on
    // the board". Every live agent with a card is on the board, whatever its
    // pane id looks like (w17, w1A...), with closed sessions of other agents
    // and a card written after the board was up; Team reads the same status.
    void everyLiveAgentWithACardIsOnTheBoard()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        const QString q = R"([{"id":"q1","kind":"single","text":"ok?","options":[{"id":"yes","label":"Yes"}]}])";
        const QList<std::tuple<QString, QString, QString, QString>> agents = {
            {"finance", "wA:p1", "done", "done"}, {"sim", "wF:p1", "needs_you", "done"},
            {"bugfix", "wP:p1", "working", "done"}, {"dashboard", "wR:p1", "working", "working"},
            {"expo", "w14:p1", "needs_you", "done"}, {"e2e-tester", "w15:p1", "needs_you", "done"},
            {"social", "w17:p1", "done", "done"}, {"audit", "w18:p1", "needs_you", "idle"},
            {"resume", "w19:p1", "needs_you", "done"}, {"reviewer", "w1A:p1", "needs_you", "done"},
            {"devops", "w1B:p1", "needs_you", "done"}};
        QHash<QString, QString> live;
        for (const auto &[agent, pane, state, status] : agents) {
            QString json = QString::fromUtf8(card(agent, state, "2026-12-07T10:00:00Z", state == "needs_you" ? q : "[]"));
            json.replace(R"("seq":1,)", QString(R"("seq":1,"pane_id":"%1",)").arg(pane));
            write(dir.filePath("cards/" + agent + ".json"), json.toUtf8());
            live.insert(agent, status);
        }
        live.insert("product", "done");
        live.insert("master", "done");
        CardModel cards(dir.filePath("cards"));
        // Closed sessions of other agents don't hide anyone else.
        cards.setHidden({"stand", "ecc", "gpu", "demos", "namer", "logo", "acme"});
        SectionModel needs("needs", &cards), running("running", &cards), background("background", &cards), idle("idle", &cards);
        cards.setLive(live, true);
        // product's card arrives while the board is up.
        write(dir.filePath("cards/product.json"), card("product", "needs_you", "2026-12-07T11:00:00Z", q));
        QTRY_COMPARE_WITH_TIMEOUT(cards.rowCount(), int(agents.size()) + 1, 5000);
        QStringList shown = needs.agents() + running.agents() + background.agents() + idle.agents();
        shown.sort();
        QStringList expected{"product"};
        for (const auto &a : agents)
            expected << std::get<0>(a);
        expected.sort();
        QCOMPARE(shown, expected);
        for (const QString &agent : {"reviewer", "devops", "product", "audit", "resume"})
            QVERIFY2(needs.agents().contains(agent), qPrintable(agent));

        QTemporaryDir teamDir;
        write(teamDir.filePath("team.json"), R"({"v":1,"roles":[{"id":"bf","title":"Bug Fixer","dept":"E","agent":"bugfix"},
            {"id":"qa","title":"QA","dept":"Q","agent":"e2e-tester"},{"id":"rv","title":"Reviewer","dept":"Q","agent":"reviewer"},
            {"id":"lg","title":"Designer","dept":"D","agent":"logo"}]})");
        Team team(teamDir.filePath("team.json"));
        team.setLive(live, true);
        QCOMPARE(team.statusOf("bugfix"), QString("done"));
        QCOMPARE(team.statusOf("e2e-tester"), QString("done"));
        QCOMPARE(team.statusOf("reviewer"), QString("done"));
        QCOMPARE(team.statusOf("logo"), QString("stopped"));  // really not running
    }

    // The team (v0.13): team.json read into departments, roles by agent,
    // and each role's status from herdr; bad entries left out.
    void teamIsReadFromTeamJson()
    {
        QTemporaryDir dir;
        QDir().mkpath(dir.filePath("roles"));
        write(dir.filePath("roles/lead.md"), "# Lead\n");
        write(dir.filePath("team.json"), R"({"v":1,"roles":[
            {"id":"lead","emoji":"🎩","title":"Chief","dept":"Leadership","agent":"master"},
            {"id":"dev","emoji":"⚙️","title":"Developer","dept":"Engineering","agent":null},
            {"id":"tools","emoji":"🛠","title":"Tools","dept":"Engineering","agent":"dashboard"},
            {"id":"ops","title":"Ops","agent":"master"},
            {"id":"../evil","title":"Escape","dept":"X","agent":"x"},
            {"id":"lead","title":"Twice","dept":"X","agent":"y"},
            {"id":"untitled","title":"","dept":"X","agent":"z"},
            {"id":"odd","title":"Odd","dept":"X","agent":42}]})");
        Team team(dir.filePath("team.json"));
        QVERIFY(team.available());
        QCOMPARE(team.total(), 4);
        QCOMPARE(team.staffed(), 3);
        QVERIFY(team.error().contains("4 roles"));
        QVERIFY(team.error().contains("5 (../evil)"));
        QVERIFY(team.error().contains("8 (odd)"));
        const QVariantList depts = team.departments();
        QCOMPARE(depts.size(), 3);  // in the file's order, "Other" for none
        QCOMPARE(depts[0].toMap()["dept"].toString(), QString("Leadership"));
        QCOMPARE(depts[1].toMap()["dept"].toString(), QString("Engineering"));
        QCOMPARE(depts[2].toMap()["dept"].toString(), QString("Other"));
        const QVariantList eng = depts[1].toMap()["roles"].toList();
        QCOMPARE(eng.size(), 2);
        QCOMPARE(eng[0].toMap()["status"].toString(), QString("open"));
        QCOMPARE(eng[1].toMap()["status"].toString(), QString("unknown"));  // herdr not known yet
        QCOMPARE(eng[1].toMap()["roleFile"].toString(), QString());         // no roles/tools.md
        QCOMPARE(depts[0].toMap()["roles"].toList()[0].toMap()["roleFile"].toString(), dir.filePath("roles/lead.md"));
        // master holds two roles: the first names it.
        QCOMPARE(team.roleOf("master")["title"].toString(), QString("Chief"));
        QCOMPARE(team.roleOf("master")["dept"].toString(), QString("Leadership"));
        QVERIFY(team.roleOf("x").isEmpty());
        QVERIFY(team.roleOf("nobody").isEmpty());

        // Live changes don't rebuild the chart: liveRevision is bumped.
        QSignalSpy changed(&team, &Team::changed);
        QSignalSpy live(&team, &Team::liveChanged);
        team.setLive({{"master", "working"}, {"other", "idle"}}, true);
        QCOMPARE(live.size(), 1);
        team.setLive({{"master", "working"}, {"other", "blocked"}}, true);
        QCOMPARE(live.size(), 1);  // nobody in the team changed
        QCOMPARE(changed.size(), 0);
        QCOMPARE(team.liveRevision(), 1);
        QCOMPARE(team.statusOf("master"), QString("working"));
        QCOMPARE(team.statusOf("dashboard"), QString("stopped"));
        QCOMPARE(team.statusOf(""), QString("open"));
        const QVariantList after = team.departments();
        QCOMPARE(after[0].toMap()["roles"].toList()[0].toMap()["status"].toString(), QString("working"));
        QCOMPARE(after[1].toMap()["roles"].toList()[1].toMap()["status"].toString(), QString("stopped"));

        // The left-out roles were said once, after loading.
        QSignalSpy first(&team, &Team::notice);
        QTRY_COMPARE(first.size(), 1);
        QVERIFY(first[0][0].toString().contains("left out"));
        // A broken file keeps the team as it was, and says so once.
        QSignalSpy notices(&team, &Team::notice);
        write(dir.filePath("team.json"), "{ not json");
        team.reload();
        team.reload();
        QTRY_COMPARE(notices.size(), 1);
        QTest::qWait(50);
        QCOMPARE(notices.size(), 1);
        QVERIFY(notices[0][0].toString().contains("showing it as it was"));
        QVERIFY(team.available());
        QCOMPARE(team.total(), 4);
        // Taken away: no team (a friend's install), and no error.
        QFile::remove(dir.filePath("team.json"));
        team.reload();
        QVERIFY(!team.available());
        QCOMPARE(team.error(), QString());
        QCOMPARE(team.departments(), QVariantList());
    }

    // Without team.json nothing shows; one that appears later is picked up,
    // and its path comes from settings.json.
    void teamIsOptionalAndWatched()
    {
        QTemporaryDir dir;
        const QString file = dir.filePath("later/team/team.json");
        Team team(file);
        QVERIFY(!team.available());
        QCOMPARE(team.error(), QString());
        QSignalSpy roles(&team, &Team::rolesChanged);
        QDir().mkpath(dir.filePath("later/team"));
        write(file, R"({"v":1,"roles":[{"id":"a","title":"A","dept":"D","agent":"a"}]})");
        QTRY_VERIFY_WITH_TIMEOUT(team.available(), 5000);
        QCOMPARE(roles.size(), 1);
        write(file, R"({"v":1,"roles":[{"id":"a","title":"B","dept":"D","agent":"a"}]})");
        QTRY_COMPARE_WITH_TIMEOUT(team.roleOf("a")["title"].toString(), QString("B"), 5000);

        QCOMPARE(Team::savedFile(dir.filePath("none.json")), QDir::homePath() + "/herdr-master/team/team.json");
        write(dir.filePath("settings.json"), R"({"storiesDir":"/x","teamFile":"~/elsewhere/team.json"})");
        QCOMPARE(Team::savedFile(dir.filePath("settings.json")), QDir::homePath() + "/elsewhere/team.json");
        write(dir.filePath("settings.json"), R"({"teamFile":"/a/b/../team.json"})");
        QCOMPARE(Team::savedFile(dir.filePath("settings.json")), QString("/a/team.json"));
        write(dir.filePath("settings.json"), R"({"teamFile":"rel/team.json"})");
        bool configured = false;
        QCOMPARE(Team::savedFile(dir.filePath("settings.json"), &configured), QDir::homePath() + "/rel/team.json");
        QVERIFY(configured);
        Team::savedFile(dir.filePath("none.json"), &configured);
        QVERIFY(!configured);
        Team none{QString()};
        QVERIFY(!none.available());

        // A file the user named that isn't there is said (once), unlike the default.
        Team named(dir.filePath("typo/team.json"), true);
        QSignalSpy said(&named, &Team::notice);
        QVERIFY(!named.available());
        QVERIFY(named.error().contains("no team file"));
        QTRY_COMPARE(said.size(), 1);
        named.reload();
        QTest::qWait(50);
        QCOMPARE(said.size(), 1);
    }

    // A team.json broken at startup is said: the notice isn't lost while
    // Backend is still connecting to it.
    void teamProblemAtStartupIsSaid()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        QDir().mkpath(d + "/cards");
        write(d + "/team.json", "{ broken");
        BackendConfig config{d, "test-pane", fakeHerdr(d), d + "/no.sock"};
        config.tailscale = "/bin/false";
        config.teamFile = d + "/team.json";
        Backend backend(config);
        QSignalSpy notices(&backend, &Backend::notice);
        backend.start();
        QTRY_VERIFY(std::any_of(notices.begin(), notices.end(),
                                [](const QList<QVariant> &n) { return n[0].toString().contains("team.json couldn't be read"); }));
        QVERIFY(!backend.team()->available());
    }

    // Cards and the phone show the role; the phone gets the chart without
    // the role files' paths. Without a team, neither has any of it.
    void cardsAndPhoneShowTheTeam()
    {
        for (const bool withTeam : {true, false}) {
            QTemporaryDir dir;
            const QString d = dir.path();
            QDir().mkpath(d + "/cards");
            QDir().mkpath(d + "/team/roles");
            write(d + "/cards/gpu.json", card("gpu", "working", "2026-12-04T10:00:00Z"));
            write(d + "/team/roles/sim.md", "# Sim\n");
            write(d + "/team/team.json", R"({"v":1,"roles":[{"id":"sim","emoji":"🧪","title":"Simulation Engineer","dept":"Quality","agent":"gpu"},
                                                          {"id":"qa","emoji":"🎯","title":"QA","dept":"Quality","agent":null}]})");
            BackendConfig config{d, "test-pane", fakeHerdr(d), d + "/no.sock"};
            config.tailscale = "/bin/false";
            if (withTeam)
                config.teamFile = d + "/team/team.json";
            Backend backend(config);
            backend.start();
            QCOMPARE(backend.team()->available(), withTeam);
            QTRY_COMPARE(backend.cards()->rowCount(), 1);
            const QVariantMap role = backend.cards()->data(backend.cards()->index(0), CardModel::TeamRoleRole).toMap();
            QCOMPARE(role.value("title").toString(), withTeam ? QString("Simulation Engineer") : QString());
            QCOMPARE(role.value("dept").toString(), withTeam ? QString("Quality") : QString());
            const QJsonObject state = backend.phone()->phoneState(false, false);
            const QJsonObject c = state["cards"].toArray()[0].toObject();
            QCOMPARE(c["role"].toObject()["emoji"].toString(), withTeam ? QString("🧪") : QString());
            QCOMPARE(state.contains("team"), withTeam);
            if (withTeam) {
                const QJsonArray roles = state["team"].toArray()[0].toObject()["roles"].toArray();
                QCOMPARE(roles.size(), 2);
                QCOMPARE(roles[1].toObject()["status"].toString(), QString("open"));
                QVERIFY(!QJsonDocument(state).toJson().contains(d.toUtf8()));  // no paths
            }
        }
    }

    // Reads (a copy of) the real stories folder, if there is one: every story parses.
    void theRealStoriesFolderParses()
    {
        const QString real = qEnvironmentVariable("HERDR_MASTER_TEST_STORIES");
        if (real.isEmpty() || !QFileInfo::exists(real))
            QSKIP("no stories folder on this machine");
        QTemporaryDir dir;
        const QStringList files = QDir(real).entryList({"S-*.md"}, QDir::Files);
        for (const QString &name : files)
            QVERIFY(QFile::copy(real + "/" + name, dir.filePath(name)));
        Stories stories({dir.path(), dir.path(), "/bin/false"});
        QCOMPARE(stories.problems(), QStringList());
        QCOMPARE(stories.items().size(), files.size());
        for (const QVariant &v : stories.items()) {
            const QVariantMap m = v.toMap();
            QVERIFY2(Stories::kStatuses.contains(m["status"].toString()), qPrintable(m["id"].toString()));
            QVERIFY(!m["title"].toString().isEmpty());
        }
    }

    // Tech watch (v0.14): requests are read, checked and grouped by agent;
    // bad files are said, not shown; evidence gets a kind.
    void techRequestsAreReadAndGrouped()
    {
        QTemporaryDir dir;
        const QString req = dir.filePath("techwatch/requests");
        // Nothing there and no script: no Tech view (a friend's install).
        {
            TechWatch none({req, dir.filePath("missing.py")});
            QVERIFY(!none.available());
            QVERIFY(!none.canDecide());
        }
        write(req + "/T-0001.json", techRequest("T-0001", "bugfix", "proposed", "Old idea"));
        write(req + "/T-0003.json", techRequest("T-0003", "bugfix", "needs-info", "Newer idea"));
        write(req + "/T-0002.json", techRequest("T-0002", "audit", "approved"));
        write(req + "/T-0004.json", techRequest("T-0004", "audit", "declined"));
        write(req + "/T-0005.json", techRequest("T-0099", "audit", "proposed"));        // id isn't the file's
        write(req + "/T-0006.json", techRequest("T-0006", "a b", "proposed"));          // not an agent name
        write(req + "/T-0007.json", techRequest("T-0007", "audit", "maybe"));           // unknown status
        write(req + "/T-0008.json", "{ broken");
        write(req + "/notes.json", techRequest("notes", "audit", "proposed"));          // not T-*: ignored
        TechWatch tech({req, QString()});
        QVERIFY(tech.available());  // requests, even without the script
        QVERIFY(!tech.canDecide());
        QCOMPARE(tech.proposedCount(), 1);  // needs-info isn't counted on the badge
        QCOMPARE(tech.problems().size(), 4);
        QVERIFY(tech.problems().join("|").contains("T-0005.json"));
        QVERIFY(tech.problems().join("|").contains("T-0008.json"));

        // Proposed shows what's undecided (needs-info too), by agent, newest first.
        QVariantList groups = tech.groups("proposed");
        QCOMPARE(groups.size(), 1);
        QVariantMap bugfix = groups[0].toMap();
        QCOMPARE(bugfix["agent"].toString(), QString("bugfix"));
        QCOMPARE(bugfix["roleTitle"].toString(), QString("Role of bugfix"));
        QCOMPARE(bugfix["emoji"].toString(), QString("🧪"));
        QVariantList rs = bugfix["requests"].toList();
        QCOMPARE(rs.size(), 2);
        QCOMPARE(rs[0].toMap()["id"].toString(), QString("T-0003"));
        QVariantMap r = rs[1].toMap();
        QCOMPARE(r["why"].toString(), QString("Faster runs.\nLine two."));  // in full
        QCOMPARE(r["current"].toString(), QString("Jest 29"));
        QCOMPARE(r["effort"].toString(), QString("S"));
        const QVariantList ev = r["evidence"].toList();
        QCOMPARE(ev.size(), 4);
        QCOMPARE(ev[0].toMap()["kind"].toString(), QString("url"));
        QCOMPARE(ev[1].toMap()["kind"].toString(), QString("file"));
        QCOMPARE(ev[2].toMap()["kind"].toString(), QString("text"));  // relative: not clickable
        QCOMPARE(ev[3].toMap()["target"].toString(), QString("/etc"));
        QCOMPARE(ev[3].toMap()["kind"].toString(), QString("dir"));

        QCOMPARE(tech.groups("approved").size(), 1);
        QCOMPARE(tech.groups("approved")[0].toMap()["agent"].toString(), QString("audit"));
        QCOMPARE(tech.groups("declined")[0].toMap()["requests"].toList().size(), 1);
        QCOMPARE(tech.groups("all").size(), 2);
        // Decided while the view is open: still listed under Proposed.
        groups = tech.groups("proposed", {"T-0002"});
        QCOMPARE(groups.size(), 2);

        // A request written later is picked up by the watcher.
        QSignalSpy changed(&tech, &TechWatch::changed);
        write(req + "/T-0010.json", techRequest("T-0010", "devops", "proposed"));
        QTRY_COMPARE(tech.proposedCount(), 2);
    }

    // A decision runs techwatch.py with an argument list (the note can't
    // inject), then tells master; the request shows it was sent.
    void techDecisionRunsTheScriptThenTellsMaster()
    {
        QTemporaryDir dir;
        const QString req = dir.filePath("techwatch/requests");
        write(req + "/T-0001.json", techRequest("T-0001", "bugfix", "proposed"));
        write(req + "/T-0002.json", techRequest("T-0002", "bugfix", "proposed"));
        write(req + "/T-0003.json", techRequest("T-0003", "audit", "approved"));
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        config.techwatchScript = fakeTechwatch(dir.path(), req);
        Backend backend(config);
        TechWatch &tech = *backend.tech();
        QVERIFY(tech.canDecide());
        QSignalSpy notices(&backend, &Backend::notice);

        // Refused before anything runs: no note to ask with, already decided,
        // unknown, a decision that isn't one.
        QVERIFY(!backend.decideTech("T-0001", "needs-info", "  \n "));
        QVERIFY(!backend.decideTech("T-0003", "decline", ""));
        QVERIFY(!backend.decideTech("T-0042", "approve", ""));
        QVERIFY(!backend.decideTech("T-0001", "maybe", ""));
        QVERIFY(!backend.decideTech("--x", "approve", ""));
        QCOMPARE(notices.size(), 5);
        QVERIFY(!QFile::exists(dir.filePath("tw-args")));

        const QString note = "-x \"yes\" $(touch " + dir.filePath("pwned") + ");\nsecond line";
        QVERIFY(backend.decideTech("T-0001", "approve", note));
        QCOMPARE(tech.phaseOf("T-0001"), QString("deciding"));
        QVERIFY(!backend.decideTech("T-0001", "decline", ""));  // once at a time
        QTRY_COMPARE(tech.phaseOf("T-0001"), QString());
        QFile args(dir.filePath("tw-args"));
        QVERIFY(args.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(args.readAll()),
                 "decide\nT-0001\napprove\n--note=-x \"yes\" $(touch " + dir.filePath("pwned") + "); second line\n--\n");
        QVERIFY(!QFile::exists(dir.filePath("pwned")));
        QCOMPARE(tech.groups("approved").size(), 2);  // audit's and now bugfix's
        QCOMPARE(tech.groups("approved")[1].toMap()["requests"].toList()[0].toMap()["userNote"].toString(),
                 "-x \"yes\" $(touch " + dir.filePath("pwned") + "); second line");
        const auto out = sentLines(dir.filePath("outbox.jsonl"));
        QCOMPARE(out.size(), 1);
        QCOMPARE(out[0]["message"].toString(),
                 "[dashboard] tech=T-0001 agent=bugfix decision=approve note=\"-x \\\"yes\\\" $(touch "
                     + dir.filePath("pwned") + "); second line\"");
        QTRY_COMPARE(backend.techDelivery("T-0001"), QString("delivered"));
        QCOMPARE(backend.techDelivery("T-0002"), QString());

        // The script says it's done but the file doesn't show it: "sent"
        // until it does.
        write(dir.filePath("tw-mode"), "quiet");
        QVERIFY(backend.decideTech("T-0002", "decline", ""));
        QTRY_COMPARE(tech.phaseOf("T-0002"), QString("sent"));
        QVERIFY(!backend.decideTech("T-0002", "approve", ""));  // not twice while "sent"
        QCOMPARE(sentLines(dir.filePath("outbox.jsonl")).last()["message"].toString(),
                 QString("[dashboard] tech=T-0002 agent=bugfix decision=decline note=\"\""));
        write(req + "/T-0002.json", techRequest("T-0002", "bugfix", "declined"));
        tech.refresh();
        QCOMPARE(tech.phaseOf("T-0002"), QString());
        QTRY_COMPARE(backend.techDelivery("T-0002", "declined"), QString("delivered"));  // the outbox delivers on its own time
        // Asked about, then proposed again: the old message isn't this decision's.
        QCOMPARE(backend.techDelivery("T-0002", "proposed"), QString());
    }

    // Review fixes: what the user saw is what's decided; a decision the
    // outbox couldn't take stays on the request with a way to send it; a
    // run reading another state folder can't decide; stale notes and errors go.
    void techDecisionEdgeCases()
    {
        QTemporaryDir dir;
        const QString req = dir.filePath("techwatch/requests");
        write(req + "/T-0001.json", techRequest("T-0001", "bugfix", "proposed"));
        write(req + "/T-0002.json", techRequest("T-0002", "bugfix", "proposed"));
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        config.techwatchScript = fakeTechwatch(dir.path(), req);
        {
            BackendConfig other = config;
            other.techwatchStoreMatches = false;
            Backend b(other);
            QVERIFY(!b.tech()->canDecide());
            QVERIFY(b.tech()->whyNoDecisions().contains("state folder"));
            QVERIFY(!b.decideTech("T-0001", "approve", ""));
        }
        Backend backend(config);
        TechWatch &tech = *backend.tech();
        // Rewritten by the agent after it was shown: refused, said on the request.
        const QString seen = tech.groups("all")[0].toMap()["requests"].toList()[1].toMap()["version"].toString();
        QVERIFY(!seen.isEmpty());
        write(req + "/T-0001.json", techRequest("T-0001", "bugfix", "proposed", "Move to Vitest 5"));
        QVERIFY(!backend.decideTech("T-0001", "approve", "", seen));
        QVERIFY(tech.errorOf("T-0001").contains("changed since"));
        QVERIFY(!QFile::exists(dir.filePath("tw-args")));
        // Decided elsewhere since: the error no longer applies.
        write(req + "/T-0001.json", techRequest("T-0001", "bugfix", "declined"));
        tech.refresh();
        QCOMPARE(tech.errorOf("T-0001"), QString());

        // A note for a request decided elsewhere is dropped.
        backend.setDraft("tech#T-0001", "old note");
        backend.setDraft("tech#T-0002", "keep me");
        tech.refresh();
        write(req + "/T-0001.json", techRequest("T-0001", "bugfix", "approved"));
        tech.refresh();
        QCOMPARE(backend.draft("tech#T-0001"), QString());
        QCOMPARE(backend.draft("tech#T-0002"), QString("keep me"));

        // The outbox can't be written: recorded, not sent, said on the request.
        const QString outbox = dir.filePath("outbox.jsonl");
        write(outbox, "");
        QFile::setPermissions(outbox, QFile::ReadOwner);
        QVERIFY(backend.decideTech("T-0002", "decline", "no"));
        QTRY_COMPARE(backend.techDelivery("T-0002"), QString("unsent"));
        QVERIFY(backend.techUnsentError("T-0002").contains("couldn't be told"));
        QCOMPARE(backend.draft("tech#T-0002"), QString());  // decided: the file shows it
        QFile::setPermissions(outbox, QFile::ReadOwner | QFile::WriteOwner);
        QVERIFY(backend.resendTech("T-0002"));
        QCOMPARE(sentLines(outbox).last()["message"].toString(),
                 QString("[dashboard] tech=T-0002 agent=bugfix decision=decline note=\"no\""));
        QCOMPARE(sentLines(outbox).size(), 1);
        QVERIFY(backend.techDelivery("T-0002") != "unsent");
    }

    // A script that fails: its error is shown, nothing is sent.
    void techDecisionThatFailsSendsNothing()
    {
        QTemporaryDir dir;
        const QString req = dir.filePath("techwatch/requests");
        write(req + "/T-0009.json", techRequest("T-0009", "bugfix", "proposed"));
        write(dir.filePath("tw-mode"), "fail");
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        config.techwatchScript = fakeTechwatch(dir.path(), req);
        Backend backend(config);
        QSignalSpy notices(&backend, &Backend::notice);
        QVERIFY(backend.decideTech("T-0009", "needs-info", "which version?"));
        QTRY_VERIFY(!backend.tech()->errorOf("T-0009").isEmpty());
        QVERIFY(backend.tech()->errorOf("T-0009").contains("KeyError"));
        QCOMPARE(backend.tech()->phaseOf("T-0009"), QString());
        QVERIFY(sentLines(dir.filePath("outbox.jsonl")).isEmpty());
        QVERIFY(!notices.isEmpty());
        QVERIFY(notices.last()[0].toString().contains("nothing was sent"));
        // Decided elsewhere meanwhile: techwatch.py's refusal is shown as it said it.
        write(dir.filePath("tw-mode"), "race");
        write(req + "/T-0010.json", techRequest("T-0010", "bugfix", "proposed"));
        backend.tech()->refresh();
        QVERIFY(backend.decideTech("T-0010", "approve", ""));
        QTRY_VERIFY(!backend.tech()->errorOf("T-0010").isEmpty());
        QCOMPARE(backend.tech()->errorOf("T-0010"), QString("T-0010 is already approved; pass --force to change it"));
        QVERIFY(sentLines(dir.filePath("outbox.jsonl")).isEmpty());
        // A python that isn't there: said too.
        BackendConfig broken = config;
        QTemporaryDir dir2;
        broken.stateDir = dir2.path();
        broken.python = dir2.filePath("no-python");
        write(dir2.filePath("techwatch/requests/T-0009.json"), techRequest("T-0009", "bugfix", "proposed"));
        Backend other(broken);
        QVERIFY(other.decideTech("T-0009", "approve", ""));
        QTRY_VERIFY(other.tech()->errorOf("T-0009").contains("couldn't be started"));
        QVERIFY(sentLines(dir2.filePath("outbox.jsonl")).isEmpty());
    }

    // With master's real techwatch.py, under a made-up home: approve
    // rewrites the request and adds the technology to the role file.
    void techDecisionWithTheRealScript()
    {
        const QString script = QDir::homePath() + "/herdr-master/team/techwatch.py";
        if (!QFile::exists(script))
            QSKIP("techwatch.py isn't on this machine");
        QTemporaryDir home;
        const QByteArray realHome = qgetenv("HOME");
        qputenv("HOME", home.path().toUtf8());
        auto restore = qScopeGuard([&] { qputenv("HOME", realHome); });
        QFile::copy(script, home.filePath("techwatch.py"));
        write(home.filePath("herdr-master/team/team.json"),
              R"({"v":1,"roles":[{"id":"tester","emoji":"🧪","title":"Tester","dept":"QA","agent":"bugfix"}]})");
        write(home.filePath("herdr-master/team/roles/tester.md"), "# Tester\n\n## House rules\n- be kind\n");
        const QString state = home.filePath(".local/state/herdr-master");
        QProcess make;
        make.start("python3", {home.filePath("techwatch.py"), "new", "--agent", "bugfix", "--title", "Faster tests",
                               "--tech", "Vitest 4", "--kind", "upgrade", "--current", "Jest 29", "--why", "speed",
                               "--benefit", "CI time", "--evidence", "https://vitest.dev", "--maturity", "stable",
                               "--risk", "low", "--effort", "S"});
        QVERIFY(make.waitForFinished(10000));
        QCOMPARE(make.exitCode(), 0);
        QCOMPARE(QString::fromUtf8(make.readAllStandardOutput()).trimmed(), QString("T-0001"));

        BackendConfig config{state, "test-pane", fakeHerdr(home.path()), home.filePath("no.sock")};
        config.techwatchScript = home.filePath("techwatch.py");
        Backend backend(config);
        QCOMPARE(backend.tech()->proposedCount(), 1);
        QVERIFY(backend.decideTech("T-0001", "approve", "go, \"carefully\""));
        QTRY_COMPARE(backend.tech()->proposedCount(), 0);
        QCOMPARE(backend.tech()->phaseOf("T-0001"), QString());
        const QVariantMap r = backend.tech()->groups("approved")[0].toMap()["requests"].toList()[0].toMap();
        QCOMPARE(r["userNote"].toString(), QString("go, \"carefully\""));
        QFile role(home.filePath("herdr-master/team/roles/tester.md"));
        QVERIFY(role.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(role.readAll());
        QVERIFY(text.contains("## Approved stack"));
        QVERIFY(text.contains("- Vitest 4 (upgrade, replaces Jest 29)"));
        QCOMPARE(sentLines(state + "/outbox.jsonl").last()["message"].toString(),
                 QString("[dashboard] tech=T-0001 agent=bugfix decision=approve note=\"go, \\\"carefully\\\"\""));
    }

    // Research run (v0.14.1) with master's real techwatch-daily.py, a made-up
    // home and a fake herdr on PATH: idle agents are prompted, busy ones
    // queued (here it gives up at once: --max-hours 0), absent ones said.
    void researchRunWithTheRealScript()
    {
        const QString script = QDir::homePath() + "/herdr-master/team/techwatch-daily.py";
        if (!QFile::exists(script))
            QSKIP("techwatch-daily.py isn't on this machine");
        QTemporaryDir home;
        const QByteArray realHome = qgetenv("HOME"), realPath = qgetenv("PATH");
        qputenv("HOME", home.path().toUtf8());
        qputenv("PATH", (home.filePath("bin") + ":" + QString::fromUtf8(realPath)).toUtf8());
        auto restore = qScopeGuard([&] { qputenv("HOME", realHome); qputenv("PATH", realPath); });
        QFile::copy(script, home.filePath("techwatch-daily.py"));
        write(home.filePath("herdr-master/team/team.json"), R"({"v":1,"roles":[
            {"id":"lead","emoji":"🎩","title":"Chief","dept":"L","agent":"master"},
            {"id":"a","emoji":"🅰","title":"Alpha role","dept":"D","agent":"alpha"},
            {"id":"b","title":"Beta role","dept":"D","agent":"beta"},
            {"id":"c","title":"Gamma role","dept":"D","agent":"gamma"},
            {"id":"open","title":"Open","dept":"D","agent":null}]})");
        // herdr: alpha idle, beta working, gamma not running; prompts logged.
        write(home.filePath("bin/herdr"), QString(R"SH(#!/bin/sh
if [ "$1 $2" = "agent list" ]; then
  echo '{"result":{"agents":[{"name":"master","agent_status":"idle"},{"name":"alpha","agent_status":"idle"},{"name":"beta","agent_status":"working"},{"name":"other","agent_status":"idle"}]}}'
  exit 0
fi
if [ "$1 $2" = "agent prompt" ]; then echo "$3" >> '%1/prompts'; echo '{"result":{}}'; exit 0; fi
echo '{"error":{"code":"x","message":"unexpected"}}'; exit 1
)SH").arg(home.path()).toUtf8());
        QFile::setPermissions(home.filePath("bin/herdr"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QString state = home.filePath(".local/state/herdr-master");
        QDir().mkpath(state);

        BackendConfig config{state, "test-pane", fakeHerdr(home.path()), home.filePath("no.sock")};
        config.researchScript = home.filePath("techwatch-daily.py");
        config.researchMaxHours = 0;
        // The app's team file has delta too; techwatch's team.json doesn't.
        write(home.filePath("app-team.json"), R"({"v":1,"roles":[
            {"id":"lead","title":"Chief","dept":"L","agent":"master"},
            {"id":"a","emoji":"🅰","title":"Alpha role","dept":"D","agent":"alpha"},
            {"id":"b","title":"Beta role","dept":"D","agent":"beta"},
            {"id":"c","title":"Gamma role","dept":"D","agent":"gamma"},
            {"id":"d","title":"Delta role","dept":"D","agent":"delta"}]})");
        config.teamFile = home.filePath("app-team.json");
        Backend backend(config);
        ResearchRun &research = *backend.research();
        QVERIFY(research.available());
        QCOMPARE(research.state(), QString());
        QStringList agents;
        for (const QVariant &a : backend.researchAgents())
            agents << a.toMap()["agent"].toString();
        QCOMPARE(agents, QStringList({"alpha", "beta", "delta", "gamma"}));  // not master

        QVERIFY(backend.startResearch({}));
        QVERIFY(research.starting());
        QVERIFY(!backend.startResearch({}));  // one at a time
        QTRY_COMPARE_WITH_TIMEOUT(research.state(), QString("gave-up"), 15000);
        QVERIFY(!research.starting());
        QCOMPARE(research.error(), QString());
        const QVariantMap run = research.run();
        QCOMPARE(run["requested"].toStringList(), QStringList({"alpha", "beta", "gamma"}));
        QCOMPARE(run["notAsked"].toStringList(), QStringList({"delta"}));  // said, not silently dropped
        QCOMPARE(run["queued"].toStringList(), QStringList({"beta"}));
        QCOMPARE(run["gone"].toStringList(), QStringList({"gamma"}));
        const QVariantList sent = run["sent"].toList();
        QCOMPARE(sent.size(), 1);
        QCOMPARE(sent[0].toMap()["agent"].toString(), QString("alpha"));
        QVERIFY(QRegularExpression("^\\d\\d:\\d\\d$").match(sent[0].toMap()["at"].toString()).hasMatch());
        QFile prompts(home.filePath("prompts"));
        QVERIFY(prompts.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(prompts.readAll()), QString("alpha\n"));  // only alpha was prompted
        // A chosen few: --agents.
        QVERIFY(backend.startResearch({"beta", "nobody"}));
        QTRY_COMPARE_WITH_TIMEOUT(research.run()["requested"].toStringList(), QStringList({"beta"}), 15000);
        QCOMPARE(research.run()["notAsked"].toStringList(), QStringList());
        QTRY_COMPARE_WITH_TIMEOUT(research.state(), QString("gave-up"), 15000);
        QVERIFY(!backend.startResearch({"nobody"}));
    }

    // A run that can't start says why; "already in progress" on exit 3; a
    // run.json left "running" by a dead script frees the button.
    void researchRunProblemsAreSaid()
    {
        QTemporaryDir dir;
        const QString tw = dir.filePath("techwatch");
        QDir().mkpath(tw);
        const QString script = dir.filePath("daily.py");
        write(script, QString(R"PY(import os, sys
mode = open("%1/mode").read().strip()
if mode == "slow":
    import time
    open("%1/sid", "w").write("%d %d" % (os.getsid(0), os.getsid(os.getppid())))
    time.sleep(1); open("%1/done", "w").write("yes"); sys.exit(0)
if mode == "three":
    print("a research run is already in progress", file=sys.stderr); sys.exit(3)
print("herdr agent list failed", file=sys.stderr); sys.exit(1)
)PY").arg(dir.path()).toUtf8());
        {
            ResearchRun off({dir.filePath("missing.py"), "python3", tw});
            QVERIFY(!off.available());
            QString why;
            QVERIFY(!off.start({}, &why));
            QVERIFY(why.contains("techwatch-daily.py"));
            ResearchRun other({script, "python3", tw, false});
            QVERIFY(other.whyNot().contains("state folder"));
        }
        ResearchRun research({script, "python3", tw});
        QSignalSpy notices(&research, &ResearchRun::notice);
        write(dir.filePath("mode"), "three");
        QVERIFY(research.start({}, nullptr));
        QTRY_COMPARE(research.error(), QString("A research run is already in progress."));
        QVERIFY(!research.starting());
        write(dir.filePath("mode"), "fail");
        QVERIFY(research.start({"a"}, nullptr));
        QTRY_VERIFY(research.error().startsWith("The research run didn't start"));
        QVERIFY(research.error().contains("herdr agent list failed"));
        QCOMPARE(notices.size(), 2);
        // The run outlives this object (the app quitting), in its own session.
        write(dir.filePath("mode"), "slow");
        {
            ResearchRun quitting({script, "python3", tw});
            QVERIFY(quitting.start({}, nullptr));
            QTRY_VERIFY(QFile::exists(dir.filePath("sid")));
        }
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(dir.filePath("done")), 5000);
        QFile sid(dir.filePath("sid"));
        QVERIFY(sid.open(QIODevice::ReadOnly));
        const QStringList sids = QString::fromUtf8(sid.readAll()).split(' ');
        QVERIFY(sids[0] != QString::number(::getsid(0)));  // not the app's session
        // Python itself missing.
        ResearchRun noPython({script, dir.filePath("no-python"), tw});
        QVERIFY(noPython.start({}, nullptr));
        QTRY_VERIFY(noPython.error().contains("didn't start"));

        // run.json says running: with its lock held it is; without, it stopped.
        write(tw + "/run.json", R"({"id":"R-1","started_at":"2026-12-07T09:00:00Z","ended_at":null,"state":"running",
            "requested":["a","b","c"],"queued":["b"],"sent":[{"agent":"a","at":"2026-12-07T09:01:00Z"}],"gone":["c"]})");
        const int fd = ::open(QFile::encodeName(tw + "/.run.lock").constData(), O_CREAT | O_RDWR, 0600);
        QVERIFY(fd >= 0);
        QCOMPARE(::flock(fd, LOCK_EX | LOCK_NB), 0);
        research.refresh();
        QCOMPARE(research.state(), QString("running"));
        QCOMPARE(research.run()["queued"].toStringList(), QStringList({"b"}));
        QString why;
        QVERIFY(!research.start({}, &why));
        QCOMPARE(why, QString("A research run is already in progress."));
        ::flock(fd, LOCK_UN);
        ::close(fd);
        research.refresh();
        QCOMPARE(research.state(), QString("stopped"));
        QVERIFY(!research.busy());

        // Names the script would misread are refused before anything runs.
        QString why2;
        QVERIFY(!research.start({"a,b"}, &why2));
        QVERIFY(why2.contains("agent name"));
        QVERIFY(!research.start({"--max-hours"}, &why2));
        // A run elsewhere holds the lock, its run.json not written yet: going.
        write(tw + "/run.json", R"({"id":"R-1","state":"done","requested":["a"],"queued":[],"sent":[],"gone":[]})");
        const int fd2 = ::open(QFile::encodeName(tw + "/.run.lock").constData(), O_RDWR);
        QCOMPARE(::flock(fd2, LOCK_EX | LOCK_NB), 0);
        research.refresh();
        QCOMPARE(research.state(), QString("locked"));
        QVERIFY(research.busy());
        // Its run.json comes: an earlier start's error no longer shows.
        QVERIFY(!research.error().isEmpty());
        write(tw + "/run.json", R"({"id":"R-2","state":"running","requested":["a"],"queued":["a"],"sent":[],"gone":[]})");
        research.refresh();
        QCOMPARE(research.state(), QString("running"));
        QCOMPARE(research.error(), QString());
        ::flock(fd2, LOCK_UN);
        ::close(fd2);
        write(tw + "/run.json", R"({"id":"R-2","state":"done","requested":["a"],"queued":[],"sent":[],"gone":[]})");
        research.refresh();
        QCOMPARE(research.state(), QString("done"));
        QCOMPARE(research.run()["failed"].toStringList(), QStringList());
        QCOMPARE(research.run()["errors"].toMap(), QVariantMap());  // an older run.json without them

        // Prompts that failed (techwatch-daily.py, 2026-12-07): the last
        // error of a queued agent, and the agents given up on.
        write(tw + "/run.json", R"({"id":"R-3","state":"running","requested":["a","b","c"],"queued":["b"],
            "sent":[],"gone":[],"failed":["c"],"errors":{
              "b":{"reason":"agent_blocked:\n  blocked","attempts":1,"at":"2026-12-07T09:01:00Z"},
              "c":{"reason":"timed out after 30 s","attempts":3,"at":"2026-12-07T09:03:00Z"},
              "d":{"attempts":2}}})");
        const int fd3 = ::open(QFile::encodeName(tw + "/.run.lock").constData(), O_RDWR);
        QCOMPARE(::flock(fd3, LOCK_EX | LOCK_NB), 0);
        research.refresh();
        QCOMPARE(research.state(), QString("running"));
        QCOMPARE(research.run()["failed"].toStringList(), QStringList({"c"}));
        const QVariantMap errors = research.run()["errors"].toMap();
        QCOMPARE(errors["b"].toMap()["reason"].toString(), QString("agent_blocked: blocked"));  // one line
        QCOMPARE(errors["c"].toMap()["attempts"].toInt(), 3);
        QCOMPARE(errors["d"].toMap()["reason"].toString(), QString("unknown"));
        ::flock(fd3, LOCK_UN);
        ::close(fd3);

    }

    // Scout (v0.15) with master's real scout.py and scout-daily.py, a
    // made-up home, and fakes on PATH: herdr (scout idle or busy; prompts
    // logged) and notify-send (scout.py's alerts never reach the desktop).
    void scoutWithTheRealScripts()
    {
        const QString team = QDir::homePath() + "/herdr-master/team";
        if (!QFile::exists(team + "/scout.py") || !QFile::exists(team + "/scout-daily.py"))
            QSKIP("scout.py or scout-daily.py isn't on this machine");
        QTemporaryDir home;
        const QByteArray realHome = qgetenv("HOME"), realPath = qgetenv("PATH");
        qputenv("HOME", home.path().toUtf8());
        qputenv("PATH", (home.filePath("bin") + ":" + QString::fromUtf8(realPath)).toUtf8());
        auto restore = qScopeGuard([&] { qputenv("HOME", realHome); qputenv("PATH", realPath); });
        QFile::copy(team + "/scout.py", home.filePath("scout.py"));
        QFile::copy(team + "/scout-daily.py", home.filePath("scout-daily.py"));
        write(home.filePath("bin/notify-send"), QString("#!/bin/sh\necho notified >> '%1/notified'\n").arg(home.path()).toUtf8());
        write(home.filePath("scout-status"), "idle");
        write(home.filePath("bin/herdr"), QString(R"SH(#!/bin/sh
if [ "$1 $2" = "agent list" ]; then
  printf '{"result":{"agents":[{"name":"scout","agent_status":"%s"}]}}\n' "$(cat '%1/scout-status')"
  exit 0
fi
if [ "$1 $2" = "agent prompt" ]; then echo "$3" >> '%1/prompts'; echo '{"result":{}}'; exit 0; fi
exit 1
)SH").arg(home.path()).toUtf8());
        for (const QString &b : {"bin/herdr", "bin/notify-send"})
            QFile::setPermissions(home.filePath(b), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QString state = home.filePath(".local/state/herdr-master");
        const auto day = [](int n) { return QDate::currentDate().addDays(n).toString(Qt::ISODate); };
        const auto file = [&](const QStringList &args) {
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("SCOUT_STATE", state + "/scout");
            p.setProcessEnvironment(env);
            p.start("python3", QStringList{home.filePath("scout.py"), "new", "--url"} + args);
            p.waitForFinished(10000);
            return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
        };
        QCOMPARE(file({"https://a.example/e", "--title", "Demo day", "--kind", "event", "--source", "S", "--summary", "s",
                       "--why", "w", "--fit", "2", "--deadline", day(3), "--location", "online", "--cost", "free",
                       "--evidence", "https://a.example/news", "--evidence", "a note", "--country", "Online"}), QString("O-0001 ALERT"));
        QCOMPARE(file({"https://b.example", "--title", "Seed grant", "--kind", "grant", "--source", "S", "--summary", "s",
                       "--why", "w", "--fit", "5", "--deadline", day(30), "--org", "Fund", "--country", "Algeria"}), QString("O-0002 ALERT"));
        QCOMPARE(file({"https://c.example", "--title", "Cloud credits", "--kind", "perk", "--source", "S", "--summary", "s",
                       "--why", "w", "--fit", "3", "--country", "Online"}), QString("O-0003"));
        QCOMPARE(file({"https://d.example", "--title", "Pitch contest", "--kind", "competition", "--source", "S",
                       "--summary", "s", "--why", "w", "--fit", "1", "--deadline", day(10), "--country", "Rwanda"}), QString("O-0004 ALERT"));

        BackendConfig config{state, "test-pane", fakeHerdr(home.path()), home.filePath("no.sock")};
        config.scoutScript = home.filePath("scout.py");
        config.scoutDailyScript = home.filePath("scout-daily.py");
        config.scoutMaxHours = 0;
        auto backend = std::make_unique<Backend>(config);
        Scout *scout = backend->scout();
        QVERIFY(scout->available());
        QVERIFY(scout->canDecide());
        QVERIFY(scout->scanAvailable());
        QCOMPARE(scout->problems(), QStringList());
        QCOMPARE(scout->newCount(), 4);

        // Soonest deadline first, none last; filters by status and kind.
        auto ids = [](const QVariantList &l) { QStringList o; for (const auto &v : l) o << v.toMap()["id"].toString(); return o; };
        QCOMPARE(ids(scout->list("open", "")), QStringList({"O-0001", "O-0004", "O-0002", "O-0003"}));
        QCOMPARE(ids(scout->list("open", "grant")), QStringList({"O-0002"}));
        QCOMPARE(scout->kinds(), QStringList({"event", "competition", "grant", "perk"}));
        const QVariantMap first = scout->list("open", "")[0].toMap();
        QCOMPARE(first["daysLeft"].toInt(), 3);
        QVERIFY(scout->list("open", "")[3].toMap()["daysLeft"].isNull());
        QCOMPARE(first["fit"].toInt(), 2);
        QCOMPARE(first["url"].toString(), QString("https://a.example/e"));
        const QVariantList evidence = first["evidence"].toList();
        QCOMPARE(evidence.size(), 2);
        QVERIFY(evidence[0].toMap()["url"].toBool());
        QVERIFY(!evidence[1].toMap()["url"].toBool());  // shown as text, never opened

        // Alerts: three unread; opening the tab shows them (newest first)
        // and counts them as seen, also after a restart.
        QCOMPARE(scout->unreadCount(), 3);
        scout->setWatching(true);
        QCOMPARE(scout->unreadCount(), 0);
        QCOMPARE(scout->banner().size(), 3);
        QCOMPARE(scout->banner()[0].toMap()["id"].toString(), QString("O-0004"));
        QVERIFY(scout->banner()[1].toMap()["reason"].toString().startsWith("strong fit (5/5)"));
        // One arriving while it's open joins the banner, seen.
        QCOMPARE(file({"https://e.example", "--title", "Accelerator", "--kind", "accelerator", "--source", "S",
                       "--summary", "s", "--why", "w", "--fit", "4", "--country", "Tunisia"}), QString("O-0005 ALERT"));
        QTRY_COMPARE(scout->banner().size(), 4);
        QCOMPARE(scout->unreadCount(), 0);
        scout->setWatching(false);
        QCOMPARE(scout->banner().size(), 0);
        backend = std::make_unique<Backend>(config);
        scout = backend->scout();
        QCOMPARE(scout->unreadCount(), 0);
        QFile notified(home.filePath("notified"));
        QVERIFY(notified.open(QIODevice::ReadOnly));
        QCOMPARE(notified.readAll().count('\n'), 4);  // the fake, not the desktop

        // Triage: scout.py records it (in this store, SCOUT_STATE), then master is told.
        QSignalSpy notices(backend.get(), &Backend::notice);
        const QString version = scout->list("open", "grant")[0].toMap()["version"].toString();
        const QString note = "-x \"yes\" $(touch " + home.filePath("pwned") + ");\nsecond line";
        QVERIFY(backend->decideScout("O-0002", "interested", note, version));
        QVERIFY(!backend->decideScout("O-0002", "applied", ""));  // once at a time
        QTRY_COMPARE(scout->list("interested", "").size(), 1);
        QVERIFY(!QFile::exists(home.filePath("pwned")));
        const QVariantMap grant = scout->list("interested", "")[0].toMap();
        QCOMPARE(grant["userNote"].toString(), "-x \"yes\" $(touch " + home.filePath("pwned") + "); second line");
        QTRY_COMPARE(grant["phase"].toString(), QString());
        QCOMPARE(sentLines(state + "/outbox.jsonl").last()["message"].toString(),
                 "[dashboard] scout=O-0002 decision=interested note=\"-x \\\"yes\\\" $(touch " + home.filePath("pwned")
                     + "); second line\"");
        QTRY_COMPARE(backend->scoutDelivery("O-0002", "interested"), QString("delivered"));
        QCOMPARE(ids(scout->list("open", "")), QStringList({"O-0001", "O-0004", "O-0002", "O-0005", "O-0003"}));
        // Refused before anything runs: the status it has, a stale view, nonsense.
        QVERIFY(!backend->decideScout("O-0002", "interested", ""));
        QVERIFY(!backend->decideScout("O-0002", "applied", "", version));  // changed since shown
        QVERIFY(!backend->decideScout("O-0002", "maybe", ""));
        QVERIFY(!backend->decideScout("O-0099", "done", ""));
        QVERIFY(scout->list("all", "")[2].toMap()["error"].toString().contains("changed since it was shown"));
        QVERIFY(backend->decideScout("O-0003", "dismiss", ""));
        QTRY_COMPARE(ids(scout->list("dismissed", "")), QStringList({"O-0003"}));
        QCOMPARE(sentLines(state + "/outbox.jsonl").last()["message"].toString(),
                 QString("[dashboard] scout=O-0003 decision=dismiss note=\"\""));
        QVERIFY(!ids(scout->list("open", "")).contains("O-0003"));
        QCOMPARE(ids(scout->list("open", "", {"O-0003"})).size(), 5);  // kept in place while open

        // Scan now: scout idle, so sent at once; the daily date is set.
        QCOMPARE(scout->scanState(), QString());
        QVERIFY(backend->startScoutScan());
        QVERIFY(scout->scanStarting());
        QTRY_COMPARE_WITH_TIMEOUT(scout->scanState(), QString("sent"), 15000);
        QTRY_VERIFY(!scout->scanStarting());
        QCOMPARE(scout->scanError(), QString());
        QVERIFY(!scout->scan()["lastDate"].toString().isEmpty());
        QVERIFY(QRegularExpression("^\\d\\d:\\d\\d$").match(scout->scan()["sentAt"].toString()).hasMatch());
        QFile prompts(home.filePath("prompts"));
        QVERIFY(prompts.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(prompts.readAll()), QString("scout\n"));
        // Busy: queued, and with --max-hours 0 it gives up at once.
        write(home.filePath("scout-status"), "working");
        QVERIFY(backend->startScoutScan());
        QTRY_COMPARE_WITH_TIMEOUT(scout->scanState(), QString("gave-up"), 15000);
        QVERIFY(scout->scan()["error"].toString().contains("busy"));
    }

    // What can go wrong is said: unreadable files (read again first), a
    // half-written alert line, a scan that's already queued or fails, a
    // scan.json left "queued" by a dead script, a decision scout.py refuses.
    // The Country filter (v0.17): opportunities filed by the real scout.py
    // in a scratch store (SCOUT_STATE), one with several countries and an
    // older one without the field.
    void scoutCountries()
    {
        const QString team = QDir::homePath() + "/herdr-master/team";
        if (!QFile::exists(team + "/scout.py"))
            QSKIP("scout.py isn't on this machine");
        QTemporaryDir home;
        const QByteArray realPath = qgetenv("PATH");
        qputenv("PATH", (home.filePath("bin") + ":" + QString::fromUtf8(realPath)).toUtf8());
        auto restore = qScopeGuard([&] { qputenv("PATH", realPath); });
        for (const QString &b : {"bin/notify-send", "bin/herdr"}) {
            write(home.filePath(b), "#!/bin/sh\nexit 0\n");
            QFile::setPermissions(home.filePath(b), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        }
        const QString store = home.filePath("scout");
        const auto file = [&](const QString &title, const QString &kind, const QStringList &countries) {
            QStringList args{team + "/scout.py", "new", "--url", "https://x.example/" + QString::number(qHash(title)),
                             "--title", title, "--kind", kind, "--source", "S", "--summary", "s", "--why", "w", "--fit", "3"};
            for (const QString &c : countries)
                args << "--country" << c;
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("SCOUT_STATE", store);
            p.setProcessEnvironment(env);
            p.start("python3", args);
            p.waitForFinished(10000);
            return p.exitCode();
        };
        QCOMPARE(file("Tech week", "event", {"Rwanda", "Online"}), 0);    // several countries
        QCOMPARE(file("Startup grant", "grant", {"Algeria"}), 0);
        QCOMPARE(file("Pitch night", "event", {"Morocco"}), 0);
        QCOMPARE(file("Remote program", "program", {"remote"}), 0);       // scout.py says Online
        QCOMPARE(file("Algiers meetup", "event", {"Algeria"}), 0);
        // An older file, before countries were asked for.
        write(store + "/opps/O-0006.json", R"({"id":"O-0006","title":"Old one","kind":"event","status":"new","fit":2})");
        // Hand-edited: a lower-case name and an entry that isn't one.
        write(store + "/opps/O-0007.json", R"({"id":"O-0007","title":"Edited","kind":"event","status":"dismissed","fit":2,"countries":[7,"morocco"]})");
        Scout::Config config{store, QString(), QString(), "python3", home.filePath("seen.json"), false, 0};
        Scout scout(config);
        QCOMPARE(scout.list("all", "").size(), 7);
        // The entry that isn't a name is said; the rest of it is still read.
        QCOMPARE(scout.problems().size(), 1);
        QVERIFY(scout.problems()[0].startsWith("O-0007.json: a country entry can't be read"));

        // Algeria first, then A to Z, then Online, then Unknown; counts per country.
        QStringList order;
        for (const auto &c : scout.countries("all", ""))
            order << QString("%1 (%2)").arg(c.toMap()["name"].toString()).arg(c.toMap()["count"].toInt());
        QCOMPARE(order, QStringList({"Algeria (2)", "Morocco (2)", "Rwanda (1)", "Online (2)", "Unknown (1)"}));
        const QVariantMap algeria = scout.countries("all", "")[0].toMap();
        QCOMPARE(algeria["flag"].toString(), QString::fromUtf8("\xF0\x9F\x87\xA9\xF0\x9F\x87\xBF"));  // 🇩🇿

        // The row: its countries and their flags; missing is none.
        QVariantMap week, old;
        for (const auto &o : scout.list("all", "")) {
            if (o.toMap()["title"] == "Tech week") week = o.toMap();
            if (o.toMap()["id"] == "O-0006") old = o.toMap();
        }
        QCOMPARE(week["countries"].toStringList(), QStringList({"Rwanda", "Online"}));
        QCOMPARE(week["flags"].toStringList(), QStringList({QString::fromUtf8("\xF0\x9F\x87\xB7\xF0\x9F\x87\xBC"), QString::fromUtf8("\xF0\x9F\x8C\x90")}));
        QVERIFY(old["countries"].toStringList().isEmpty());

        // Multi-select: any of the picked; "Unknown" picks the ones without.
        const auto titles = [&](const QString &kind, const QStringList &countries) {
            QStringList t;
            for (const auto &o : scout.list("all", kind, {}, countries))
                t << o.toMap()["title"].toString();
            t.sort();
            return t;
        };
        QCOMPARE(titles("", {}).size(), 7);  // none picked: all
        QCOMPARE(titles("", {"Morocco", "Rwanda"}), QStringList({"Edited", "Pitch night", "Tech week"}));  // "morocco" too
        QCOMPARE(titles("", {"Online"}), QStringList({"Remote program", "Tech week"}));
        QCOMPARE(titles("", {"Unknown"}), QStringList({"Old one"}));
        // With the kind and status filters.
        QCOMPARE(titles("event", {"Algeria"}), QStringList({"Algiers meetup"}));
        QCOMPARE(scout.list("dismissed", "", {}, {"Algeria"}).size(), 0);
        // Counts follow the kind shown; every country is still offered.
        QStringList events;
        for (const auto &c : scout.countries("open", "event"))
            events << QString("%1 (%2)").arg(c.toMap()["name"].toString()).arg(c.toMap()["count"].toInt());
        QCOMPARE(events, QStringList({"Algeria (1)", "Morocco (1)", "Rwanda (1)", "Online (1)", "Unknown (1)"}));
        QStringList grants;
        for (const auto &c : scout.countries("open", "grant"))
            grants << QString("%1 (%2)").arg(c.toMap()["name"].toString()).arg(c.toMap()["count"].toInt());
        QCOMPARE(grants, QStringList({"Algeria (1)", "Morocco (0)", "Rwanda (0)", "Online (0)", "Unknown (0)"}));
    }

    void scoutProblemsAreSaid()
    {
        QTemporaryDir dir;
        const QString sc = dir.filePath("scout");
        write(sc + "/opps/O-0001.json", QString("{\"id\":\"O-0001\",\"title\":\"Fine\",\"kind\":\"event\",\"status\":\"new\",\"fit\":9,"
              "\"verified\":false,\"deadline\":\"not a date\",\"url\":\"javascript:alert(1)\",\"evidence\":[\"%1\"]}")
                  .arg("file:" "///etc/passwd").toUtf8());
        write(sc + "/opps/O-0002.json", "{\"id\":\"O-0002\",");
        write(sc + "/opps/O-0003.json", R"({"id":"O-0042","title":"Wrong file","status":"new"})");
        write(sc + "/opps/O-0004.json", R"({"id":"O-0004","title":"Odd","status":"maybe"})");
        write(sc + "/alerts.jsonl", "{\"at\":\"2026-12-01T10:00:00Z\",\"id\":\"O-0001\",\"title\":\"Fine\",\"reason\":\"r\",\"url\":\"\"}\n"
                                    "{\"at\":\"2026-12-01T11:00:00Z\",\"id\":\"O-00");
        const QString script = dir.filePath("scout.py");
        write(script, "import sys\nprint('O-0001 not found: the store was moved', file=sys.stderr)\nsys.exit(1)\n");
        Scout::Config config{sc, script, QString(), "python3", dir.filePath("seen.json"), true, 0};
        Scout scout(config);
        QCOMPARE(scout.list("all", "").size(), 1);
        const QVariantMap fine = scout.list("all", "")[0].toMap();
        QCOMPARE(fine["fit"].toInt(), 5);
        QCOMPARE(fine["verified"].toBool(), false);
        QCOMPARE(fine["deadline"].toString(), QString());
        QCOMPARE(fine["badDates"].toString(), QString("deadline \"not a date\""));  // said, not "no deadline"
        QVERIFY(fine["daysLeft"].isNull());
        QCOMPARE(fine["url"].toString(), QString());  // not a web link: not opened
        QVERIFY(!fine["evidence"].toList()[0].toMap()["url"].toBool());
        const QStringList problems = scout.problems();
        QCOMPARE(problems.size(), 3);
        QVERIFY(problems[0].startsWith("O-0002.json can't be read"));
        QVERIFY(problems[1].contains("isn't O-<number> matching"));
        QVERIFY(problems[2].contains("unknown status"));
        // The half-written line isn't an alert yet; finished, it is.
        QCOMPARE(scout.unreadCount(), 1);
        write(sc + "/alerts.jsonl", "{\"at\":\"2026-12-01T10:00:00Z\",\"id\":\"O-0001\",\"title\":\"Fine\",\"reason\":\"r\",\"url\":\"\"}\n"
                                    "{\"at\":\"2026-12-01T11:00:00Z\",\"id\":\"O-0001\",\"title\":\"Fine\",\"reason\":\"again\",\"url\":\"\"}\n");
        write(sc + "/opps/O-0002.json", R"({"id":"O-0002","title":"Fixed","status":"new","deadline":"20261231","fit":"4"})");
        scout.refresh();
        QCOMPARE(scout.unreadCount(), 2);
        QCOMPARE(scout.problems().size(), 2);
        QCOMPARE(scout.list("all", "")[0].toMap()["id"].toString(), QString("O-0002"));  // has a deadline now
        QCOMPARE(scout.list("all", "")[0].toMap()["kind"].toString(), QString("other"));
        QCOMPARE(scout.list("all", "")[0].toMap()["verified"].toBool(), true);  // missing: true
        QCOMPARE(scout.list("all", "")[0].toMap()["deadline"].toString(), QString("2026-12-31"));  // compact form read
        QCOMPARE(scout.list("all", "")[0].toMap()["fit"].toInt(), 4);
        // Broken again: shown as last read, said, and not re-read in a loop.
        write(sc + "/opps/O-0002.json", "{");
        scout.refresh();
        QCOMPARE(scout.list("all", "").size(), 2);
        QVERIFY(scout.problems().join("|").contains("O-0002.json can't be read"));
        QTest::qWait(4000);
        QCOMPARE(scout.list("all", "").size(), 2);
        write(sc + "/opps/O-0002.json", R"({"id":"O-0002","title":"Fixed","status":"new","deadline":"20261231","fit":"4"})");
        // An unreadable scan.json is said.
        write(sc + "/scan.json", "{\"last_date\":");
        scout.refresh();
        QVERIFY(scout.problems().join("|").contains("scan.json can't be read"));
        QFile::remove(sc + "/scan.json");
        scout.refresh();
        scout.setWatching(true);
        scout.setWatching(false);
        QCOMPARE(scout.unreadCount(), 0);
        // Cut (rotated) and a newer one added: by time.
        write(sc + "/alerts.jsonl", "{\"at\":\"2026-12-02T09:00:00Z\",\"id\":\"O-0002\",\"title\":\"Fixed\",\"reason\":\"r\",\"url\":\"\"}\n");
        scout.refresh();
        QCOMPARE(scout.unreadCount(), 1);

        // A decision scout.py refuses: said on the opportunity, nothing sent.
        QSignalSpy decided(&scout, &Scout::decided);
        QVERIFY(scout.decide("O-0001", "done", "", QString(), nullptr));
        QTRY_COMPARE(decided.size(), 1);
        QCOMPARE(decided[0][3].toBool(), false);
        QVariantMap o1;
        for (const QVariant &v : scout.list("all", ""))
            if (v.toMap()["id"] == "O-0001")
                o1 = v.toMap();
        QCOMPARE(o1["error"].toString(), QString("O-0001 not found: the store was moved"));

        // Scan now: no script; another state folder.
        QVERIFY(!scout.scanAvailable());
        Scout::Config other = config;
        other.dailyScript = script;
        other.scanStoreMatches = false;
        QVERIFY(Scout(other).scanWhyNot().contains("off in this run"));

        // A fake scout-daily.py: exit 3, a failure, or a slow queued scan.
        const QString daily = dir.filePath("daily.py");
        write(daily, QString(R"PY(import fcntl, json, os, sys, time
mode = open('%1').read().strip()
sc = '%2'
if mode == 'three':
    print('a scan is already queued', file=sys.stderr); sys.exit(3)
if mode == 'fail':
    print('scout-daily: herdr agent list failed', file=sys.stderr); sys.exit(1)
lk = open(sc + '/.scan.lock', 'w'); fcntl.flock(lk, fcntl.LOCK_EX)
json.dump({'last_date': '2026-12-01', 'manual': {'requested_at': '2026-12-08T09:00:00Z', 'state': 'queued', 'sent_at': None, 'error': 'agent_blocked'}}, open(sc + '/scan.json', 'w'))
time.sleep(3)
json.dump({'last_date': '2026-12-08', 'manual': {'requested_at': '2026-12-08T09:00:00Z', 'state': 'failed', 'sent_at': None, 'error': 'scout agent is not running'}}, open(sc + '/scan.json', 'w'))
)PY").arg(dir.filePath("mode"), sc).toUtf8());
        other.scanStoreMatches = true;
        other.dailyScript = daily;
        Scout scan(other);
        QVERIFY(scan.scanAvailable());
        write(dir.filePath("mode"), "three");
        QString why;
        QVERIFY(scan.startScan(&why));
        QTRY_COMPARE(scan.scanError(), QString("A scan is already queued."));
        write(dir.filePath("mode"), "fail");
        QVERIFY(scan.startScan(&why));
        QTRY_COMPARE(scan.scanError(), QString("The scan didn't start: scout-daily: herdr agent list failed"));
        write(dir.filePath("mode"), "slow");
        QVERIFY(scan.startScan(&why));
        QTRY_COMPARE(scan.scanState(), QString("queued"));
        QCOMPARE(scan.scanError(), QString());  // a later scan: the old error goes
        QCOMPARE(scan.scan()["error"].toString(), QString("agent_blocked"));
        QVERIFY(!scan.startScan(&why));  // one at a time
        QCOMPARE(why, QString("A scan is already queued."));
        QSignalSpy scanNotices(&scan, &Scout::notice);
        QTRY_COMPARE_WITH_TIMEOUT(scan.scanState(), QString("failed"), 10000);
        // It exits 0 after "failed": still said, also with the tab closed.
        QTRY_VERIFY(!scanNotices.isEmpty());
        QCOMPARE(scanNotices.last()[0].toString(), QString("The scout scan failed: scout agent is not running"));
        QCOMPARE(scan.scan()["error"].toString(), QString("scout agent is not running"));
        QVERIFY(!scan.scan()["lastDate"].toString().isEmpty());
        // Left "queued" by a script that's gone: stopped, and a new one can start.
        write(sc + "/scan.json", R"({"manual":{"requested_at":"2026-12-08T10:00:00Z","state":"queued"}})");
        scan.refresh();
        QCOMPARE(scan.scanState(), QString("stopped"));
        QVERIFY(!scan.scanBusy());
        // Held elsewhere, scan.json not showing it yet: locked.
        write(sc + "/scan.json", R"({"manual":{"requested_at":"2026-12-08T10:00:00Z","state":"sent"}})");
        const int fd = ::open(QFile::encodeName(sc + "/.scan.lock").constData(), O_RDWR);
        QCOMPARE(::flock(fd, LOCK_EX | LOCK_NB), 0);
        scan.refresh();
        QCOMPARE(scan.scanState(), QString("locked"));
        QVERIFY(!scan.startScan(&why));
        ::flock(fd, LOCK_UN);
        ::close(fd);
        // No python: said on the row, and the button is free again.
        Scout::Config noPython = other;
        noPython.python = dir.filePath("no-python");
        Scout broken(noPython);
        QSignalSpy brokenChanged(&broken, &Scout::changed);
        broken.startScan(&why);
        QTRY_VERIFY(broken.scanError().startsWith("The scan didn't start"));
        QTRY_VERIFY(!broken.scanStarting());
        QVERIFY(!broken.scanBusy());
        QVERIFY(!brokenChanged.isEmpty());
        // Seen alerts are remembered in the app's own file only.
        QVERIFY(QFile::exists(dir.filePath("seen.json")));
    }

    // Supporters (v0.17.1): other agents back a request with techwatch.py
    // support; shown on the desktop and the phone with their emoji from the
    // team, a bad entry said, not silently dropped; distinct_note shown.
    // Older files without the fields read as empty.
    void techSupporters()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        write(d + "/team.json", R"({"v":1,"roles":[{"id":"ds","emoji":"🎨","title":"Designer","dept":"P","agent":"designer"},
            {"id":"bf","emoji":"🐞","title":"Bug Fixer","dept":"E","agent":"bugfix"}]})");
        write(d + "/techwatch/requests/T-0001.json", techRequest("T-0001", "bugfix", "proposed", "Move to Vitest",
            QString(R"(,"distinct_note":"Only the web package, not the API","supporters":[)"
                    R"({"agent":"designer","at":"2026-12-08T09:00:00Z","note":"Our UI tests are slow too","evidence":["%1","/tmp/x.log"]},)"
                    R"({"agent":"audit","at":"2026-12-08T10:00:00Z","note":"","evidence":[]},)"
                    R"({"agent":"a b","note":"bad"},{"agent":"designer","note":"again"},{"agent":"bugfix","note":"me too"}])").arg("https:" "//example.org/bench")));
        write(d + "/techwatch/requests/T-0002.json", techRequest("T-0002", "audit", "proposed", "Older file"));
        BackendConfig config{d, "test-pane", fakeHerdr(d), d + "/no.sock"};
        config.teamFile = d + "/team.json";
        config.techwatchScript = d + "/none.py";
        Backend backend(config);
        TechWatch *tech = backend.tech();
        // A bad entry, and a repeat and its own agent (shown once, not counted).
        QCOMPARE(tech->problems().size(), 2);
        QVERIFY(tech->problems().join("|").contains("T-0001.json: a supporter can't be read"));
        QVERIFY(tech->problems().join("|").contains("T-0001.json: a supporter is listed twice"));
        QVariantMap t1, t2;
        for (const auto &g : tech->groups("proposed"))
            for (const auto &r : g.toMap()["requests"].toList())
                (r.toMap()["id"] == "T-0001" ? t1 : t2) = r.toMap();
        QCOMPARE(t1["distinctNote"].toString(), QString("Only the web package, not the API"));
        const QVariantList sup = t1["supporters"].toList();
        QCOMPARE(sup.size(), 2);
        QCOMPARE(sup[0].toMap()["agent"].toString(), QString("designer"));
        QCOMPARE(sup[0].toMap()["note"].toString(), QString("Our UI tests are slow too"));
        QCOMPARE(sup[0].toMap()["evidence"].toList().size(), 2);
        QCOMPARE(sup[0].toMap()["evidence"].toList()[0].toMap()["kind"].toString(), QString("url"));
        QVERIFY(t2["supporters"].toList().isEmpty());
        QCOMPARE(t2["distinctNote"].toString(), QString());

        // The phone: emoji from the team (none for an agent without a role),
        // web links only, the rest counted.
        const QJsonArray phoneTech = backend.phone()->phoneState(false, false)["tech"].toArray();
        QJsonObject p1;
        for (const auto &t : phoneTech)
            if (t.toObject()["id"] == "T-0001")
                p1 = t.toObject();
        QCOMPARE(p1["distinctNote"].toString(), QString("Only the web package, not the API"));
        const QJsonArray ps = p1["supporters"].toArray();
        QCOMPARE(ps.size(), 2);
        QCOMPARE(ps[0].toObject()["emoji"].toString(), QString::fromUtf8("🎨"));
        QCOMPARE(ps[0].toObject()["links"].toArray().size(), 1);
        QCOMPARE(ps[0].toObject()["moreEvidence"].toInt(), 1);
        QCOMPARE(ps[1].toObject()["emoji"].toString(), QString());
    }

    // The phone (v0.16): Tech and Scout, read-only, in /api/state; web
    // links only (paths open on the computer); Scout without the
    // dismissed, done and expired ones.
    void phoneStateHasTechAndScout()
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        write(d + "/techwatch/requests/T-0001.json", techRequest("T-0001", "bugfix", "proposed"));
        write(d + "/techwatch/requests/T-0002.json", techRequest("T-0002", "audit", "approved"));
        write(d + "/techwatch/requests/T-0003.json", techRequest("T-0003", "audit", "needs-info"));
        const QString day = QDate::currentDate().addDays(5).toString(Qt::ISODate);
        write(d + "/scout/opps/O-0001.json", QString(R"({"id":"O-0001","title":"Soon","kind":"grant","status":"new","fit":4,"deadline":"%1","verified":false,"evidence":["a note"]})").arg(day).toUtf8());
        write(d + "/scout/opps/O-0002.json", R"({"id":"O-0002","title":"Gone","kind":"event","status":"dismissed","fit":2})");
        write(d + "/scout/opps/O-0003.json", R"({"id":"O-0003","title":"Sent off","kind":"program","status":"applied","fit":3})");
        write(d + "/scout/opps/O-0004.json", "{");
        BackendConfig config{d, "test-pane", fakeHerdr(d), d + "/no.sock"};
        config.techwatchScript = d + "/none.py";
        config.scoutScript = d + "/none.py";
        Backend backend(config);
        const QJsonObject state = backend.phone()->phoneState(false, false);
        const QJsonArray tech = state["tech"].toArray();
        QCOMPARE(tech.size(), 2);  // not the approved one
        QJsonObject t1;
        for (const auto &t : tech)
            if (t.toObject()["id"] == "T-0001")
                t1 = t.toObject();
        QCOMPARE(t1["technology"].toString(), QString("Vitest 4"));
        QCOMPARE(t1["links"].toArray().size(), 1);  // the web link, not the paths
        QVERIFY(t1["links"].toArray()[0].toString().startsWith("https:"));
        QCOMPARE(t1["moreEvidence"].toInt(), 3);  // said as "+3 on the desktop"
        QCOMPARE(state["techProblems"].toArray().size(), 0);
        const QJsonArray scout = state["scout"].toArray();
        QCOMPARE(scout.size(), 2);
        QCOMPARE(scout[0].toObject()["id"].toString(), QString("O-0001"));
        QCOMPARE(scout[0].toObject()["daysLeft"].toInt(), 5);
        QCOMPARE(scout[0].toObject()["verified"].toBool(), false);
        QCOMPARE(scout[0].toObject()["links"].toArray().size(), 0);
        QVERIFY(scout[1].toObject()["daysLeft"].isNull());
        QCOMPARE(scout[1].toObject()["status"].toString(), QString("applied"));
        QCOMPARE(state["scoutNew"].toInt(), 1);
        QCOMPARE(state["scoutTotal"].toInt(), 2);
        // Neither has countries: one "Unknown" entry for the phone's filter.
        QCOMPARE(state["scoutCountries"].toArray().size(), 1);
        QCOMPARE(state["scoutCountries"].toArray()[0].toObject()["name"].toString(), QString("Unknown"));
        QCOMPARE(state["scoutCountries"].toArray()[0].toObject()["count"].toInt(), 2);
        QVERIFY(scout[0].toObject()["countries"].toArray().isEmpty());
        QCOMPARE(scout[0].toObject()["moreEvidence"].toInt(), 1);
        // A file the desktop couldn't read is said on the phone too.
        QCOMPARE(state["scoutProblems"].toArray().size(), 1);
        QVERIFY(state["scoutProblems"].toArray()[0].toString().startsWith("O-0004.json"));
        // Without the stores and scripts: no Tech or Scout tab.
        QTemporaryDir empty;
        BackendConfig none{empty.path(), "test-pane", fakeHerdr(empty.path()), empty.path() + "/no.sock"};
        Backend bare(none);
        QVERIFY(!bare.phone()->phoneState(false, false).contains("tech"));
        QVERIFY(!bare.phone()->phoneState(false, false).contains("scout"));
    }

    // --- v0.18: decisions, reminders, active links ---------------------

    static Decisions::Inputs decisionInputs(const QDateTime &now)
    {
        Decisions::Inputs in;
        const auto iso = [&](int hours) { return now.addSecs(-3600 * hours).toString(Qt::ISODate); };
        in.cards << QVariantMap{{"agent", "lead"}, {"label", "Lead"}, {"updated_at", iso(1)},
                               {"questions", QVariantList{QVariantMap{{"id", "q1"}, {"text", "Names?"}, {"priority", "blocker"},
                                                                      {"asked_at", iso(2)}, {"blocks", "spec 028; lead idle"},
                                                                      {"options", QVariantList{QVariantMap{{"id", "a"}, {"label", "Keep"}, {"recommended", true}},
                                                                                               QVariantMap{{"id", "b"}, {"label", "Rename"}}}}}}}};
        in.cards << QVariantMap{{"agent", "devops"}, {"updated_at", iso(1)},
                               {"questions", QVariantList{QVariantMap{{"id", "q2"}, {"text", "Backups?"}, {"priority", "high"},
                                                                      {"asked_at", iso(5)}, {"blocks", "devops and backend idle; production"}}}}};
        in.cards << QVariantMap{{"agent", "web"}, {"updated_at", iso(1)},
                               {"questions", QVariantList{QVariantMap{{"id", "q3"}, {"text", "Copy?"}},
                                                          QVariantMap{{"id", "q4"}, {"text", "Answered already"}},
                                                          QVariantMap{{"id", "q5"}, {"text", "Odd"}, {"priority", "urgent"}, {"asked_at", "soon"}}}}};
        in.live = {{"lead", "done"}, {"devops", "idle"}, {"backend", "idle"}, {"web", "working"}, {"product", "idle"}};
        in.liveKnown = true;
        in.answered = [](const QString &card, const QString &q) { return card == "web" && q == "q4"; };
        in.tech << QVariantMap{{"id", "T-0001"}, {"agent", "web"}, {"status", "proposed"}, {"title", "Vitest"}, {"createdAt", iso(3)}, {"version", "v1"}};
        in.tech << QVariantMap{{"id", "T-0002"}, {"agent", "web"}, {"status", "approved"}, {"title", "Done"}, {"createdAt", iso(9)}};
        in.tech << QVariantMap{{"id", "T-0003"}, {"agent", "web"}, {"status", "proposed"}, {"title", "Deciding"}, {"phase", "deciding"}};
        in.scout << QVariantMap{{"id", "O-0001"}, {"status", "new"}, {"title", "Demo day"}, {"deadline", now.date().addDays(5).toString(Qt::ISODate)},
                                {"foundAt", iso(10)}, {"version", "s1"}};
        in.scout << QVariantMap{{"id", "O-0002"}, {"status", "new"}, {"title", "Later"}, {"deadline", now.date().addDays(20).toString(Qt::ISODate)}};
        in.scout << QVariantMap{{"id", "O-0003"}, {"status", "applied"}, {"title", "Applied"}, {"deadline", now.date().addDays(2).toString(Qt::ISODate)}};
        in.scout << QVariantMap{{"id", "O-0004"}, {"status", "interested"}, {"title", "No deadline"}};
        in.now = now;
        return in;
    }

    void decisionsOrderAndFields()
    {
        const QDateTime now = QDateTime::fromString("2026-12-08T10:00:00Z", Qt::ISODate);
        QStringList problems;
        const QVariantList items = Decisions::collect(decisionInputs(now), &problems);
        QStringList keys;
        for (const auto &v : items)
            keys << v.toMap()["key"].toString();
        // blocker, then high; among normal: more idle first, then older.
        QCOMPARE(keys, QStringList({"question:lead/q1", "question:devops/q2", "scout:O-0001", "tech:T-0001",
                                    "question:web/q3", "question:web/q5"}));
        const QVariantMap lead = items[0].toMap(), devops = items[1].toMap(), web = items[4].toMap();
        QCOMPARE(lead["idle"].toInt(), 1);
        QCOMPARE(lead["recommended"].toString(), QString("Keep"));
        QCOMPARE(lead["ageSeconds"].toLongLong(), 7200);
        // "backend" is named in blocks and idle; "production" doesn't name "product".
        QCOMPARE(devops["idleAgents"].toStringList(), QStringList({"devops", "backend"}));
        // No asked_at: the card's time; a working agent isn't idle.
        QCOMPARE(web["ageSeconds"].toLongLong(), 3600);
        QCOMPARE(web["idle"].toInt(), 0);
        QCOMPARE(web["priority"].toString(), QString("normal"));
        QCOMPARE(items[2].toMap()["daysLeft"].toInt(), 5);
        // A bad priority and time are read as defaults, and said.
        QCOMPARE(problems.size(), 2);
        QVERIFY(problems[0].contains("“urgent”"));
        QVERIFY(problems[1].contains("asked_at"));
        // herdr unreadable: nobody counts as idle.
        Decisions::Inputs blind = decisionInputs(now);
        blind.liveKnown = false;
        for (const auto &v : Decisions::collect(blind))
            QCOMPARE(v.toMap()["idle"].toInt(), 0);
        // The fingerprint follows the question's words.
        QCOMPARE(Decisions::questionFingerprint({{"text", "A"}, {"options", QVariantList{QVariantMap{{"label", "x"}}}}}),
                 QString::fromLatin1(QCryptographicHash::hash("A\nx", QCryptographicHash::Sha1).toHex().left(16)));
    }

    void decisionsSnoozeAndSettings()
    {
        QTemporaryDir dir;
        QDateTime now = QDateTime::fromString("2026-12-08T10:00:00Z", Qt::ISODate);
        Decisions d(dir.filePath("reminders"));
        d.setClock([&] { return now; });
        // Defaults, before any file.
        QVERIFY(d.remindersOn());
        QCOMPARE(d.intervalMinutes(), 60);
        QCOMPARE(d.activeFrom(), QString("09:00"));
        QCOMPARE(d.activeTo(), QString("22:00"));
        d.setInputs(decisionInputs(now));
        QCOMPARE(d.items().size(), 6);
        QCOMPARE(d.count(), 4);       // the top: one per agent (4 agents here)
        QCOMPARE(d.laterCount(), 2);
        QCOMPARE(d.blockerCount(), 1);
        QVERIFY(!d.items()[0].toMap().contains("ageSeconds"));  // the view computes ages

        QVERIFY(d.snooze("question:lead/q1", "hour"));
        QCOMPARE(d.items().last().toMap()["key"].toString(), QString("question:lead/q1"));  // snoozed ones last
        QCOMPARE(d.snoozeOf("question:lead/q1")["mode"].toString(), QString("hour"));
        now = now.addSecs(3601);
        d.resortNow();
        QCOMPARE(d.items().first().toMap()["key"].toString(), QString("question:lead/q1"));
        QVERIFY(d.snoozeOf("question:lead/q1").isEmpty());

        // Until it changes: the same words stay snoozed, new words wake it.
        QVERIFY(d.snooze("question:devops/q2", "change"));
        QVERIFY(!d.snoozeOf("question:devops/q2").isEmpty());
        Decisions::Inputs changed = decisionInputs(now);
        QVariantMap card = changed.cards[1];
        QVariantList qs = card["questions"].toList();
        QVariantMap q = qs[0].toMap();
        q["text"] = "Backups, now with a budget?";
        qs[0] = q;
        card["questions"] = qs;
        changed.cards[1] = card;
        d.setInputs(changed);
        QVERIFY(d.snoozeOf("question:devops/q2").isEmpty());
        // Today: until midnight.
        QVERIFY(d.snooze("tech:T-0001", "today"));
        QCOMPARE(QDateTime::fromString(d.snoozeOf("tech:T-0001")["until"].toString(), Qt::ISODate),
                 QDateTime(now.date().addDays(1), QTime(0, 0), now.timeZone()));
        QVERIFY(!d.snooze("question:nobody/q", "hour"));
        QVERIFY(!d.snooze("tech:T-0001", "forever"));
        QVERIFY(d.unsnooze("tech:T-0001"));
        const QJsonObject snoozes = QJsonDocument::fromJson([&] { QFile f(dir.filePath("reminders/snooze.json")); f.open(QIODevice::ReadOnly); return f.readAll(); }()).object();
        QVERIFY(snoozes["snoozes"].toObject().contains("question:devops/q2"));
        QVERIFY(!snoozes["snoozes"].toObject().contains("tech:T-0001"));

        // Settings: saved for the script; a bad time is refused.
        QVERIFY(d.setIntervalMinutes(5));  // clamped
        QCOMPARE(d.intervalMinutes(), 15);
        QVERIFY(d.setActiveHours("08:30", "21:00"));
        QVERIFY(!d.setActiveHours("25:00", "21:00"));
        QVERIFY(!d.settingsError().isEmpty());
        // A save that fails is said, and the setting stays what the file says.
        // (A read-only folder; skipped as root, who can write anyway.)
        QFile::setPermissions(dir.filePath("reminders"), QFile::ReadOwner | QFile::ExeOwner);
        if (geteuid() != 0) {
            QVERIFY(!d.setIntervalMinutes(240));
            QCOMPARE(d.intervalMinutes(), 15);
            QVERIFY(d.settingsError().contains("couldn't be saved"));
        }
        QFile::setPermissions(dir.filePath("reminders"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QVERIFY(d.setRemindersOn(false));
        QVERIFY(d.settingsError().isEmpty());
        Decisions again(dir.filePath("reminders"));
        QVERIFY(!again.remindersOn());
        QCOMPARE(again.intervalMinutes(), 15);
        QCOMPARE(again.activeFrom(), QString("08:30"));
        QCOMPARE(again.activeTo(), QString("21:00"));
        // The script's state: missing, then read; old means the timer is off.
        QVERIFY(again.reminderState()["missing"].toBool());
        write(dir.filePath("reminders/state.json"), QJsonDocument(QJsonObject{
            {"last_run", now.addSecs(-3600).toString(Qt::ISODate)}, {"stalled", true},
            {"last_notice", QJsonObject{{"id", "n1"}, {"at", now.toString(Qt::ISODate)}, {"title", "T"}}}}).toJson());
        again.setClock([&] { return now; });
        again.reloadState();
        QVERIFY(again.reminderState()["stale"].toBool());
        QCOMPARE(again.reminderState()["lastNotice"].toMap()["id"].toString(), QString("n1"));
    }

    // The reminder script (tools/reminders.py) on a scratch state folder:
    // the same order as the app, one notice per stall and interval, quiet
    // hours, snoozes, a working agent, a blocker told at once.
    void remindersScript()
    {
        const QString script = QStringLiteral(SRCDIR "/../tools/reminders.py");
        QVERIFY(QFile::exists(script));
        QTemporaryDir home;
        const QString log = home.filePath("notices.log");
        write(home.filePath("bin/notify-send"), QString("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '%1'\n").arg(log).toUtf8());
        write(home.filePath("bin/herdr"), QString("#!/bin/sh\ncat '%1'\n").arg(home.filePath("agents.json")).toUtf8());
        for (const QString &b : {"bin/notify-send", "bin/herdr"})
            QFile::setPermissions(home.filePath(b), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const auto agents = [&](const QString &working) {
            QJsonArray list;
            for (const QString &a : {"lead", "devops", "backend", "web"})
                list.append(QJsonObject{{"name", a}, {"agent_status", a == working ? "working" : "done"}});
            write(home.filePath("agents.json"), QJsonDocument(QJsonObject{{"result", QJsonObject{{"agents", list}}}}).toJson());
        };
        agents("");
        const QDateTime t0 = QDateTime::fromString("2026-12-08T10:00:00Z", Qt::ISODate);
        const auto iso = [&](int minutes) { return t0.addSecs(-60 * minutes).toString(Qt::ISODate); };
        const auto make = [&](const QString &state) {
            write(state + "/cards/lead.json", QJsonDocument(QJsonObject{{"agent", "lead"}, {"updated_at", iso(60)}, {"questions", QJsonArray{
                QJsonObject{{"id", "q1"}, {"text", "Names?"}, {"priority", "blocker"}, {"asked_at", iso(120)}, {"blocks", "lead idle"},
                            {"options", QJsonArray{QJsonObject{{"id", "a"}, {"label", "Keep"}, {"recommended", true}}}}}}}}).toJson());
            write(state + "/cards/devops.json", QJsonDocument(QJsonObject{{"agent", "devops"}, {"updated_at", iso(60)}, {"questions", QJsonArray{
                QJsonObject{{"id", "q2"}, {"text", "Backups?"}, {"priority", "high"}, {"asked_at", iso(300)}, {"blocks", "devops and backend idle"}}}}}).toJson());
            write(state + "/cards/web.json", QJsonDocument(QJsonObject{{"agent", "web"}, {"updated_at", iso(60)}, {"questions", QJsonArray{
                QJsonObject{{"id", "q3"}, {"text", "Copy?"}}, QJsonObject{{"id", "q4"}, {"text", "Answered"}}}}}).toJson());
            write(state + "/outbox.jsonl", "{\"id\":\"1\",\"card\":\"web\",\"answers\":[{\"q\":\"q4\",\"answer\":[\"x\"],\"text\":\"\"}],\"message\":\"m\",\"delivered\":true}" "\n");
            write(state + "/techwatch/requests/T-0001.json", QJsonDocument(QJsonObject{{"id", "T-0001"}, {"agent", "web"}, {"status", "proposed"},
                {"title", "Vitest"}, {"technology", "Vitest"}, {"created_at", iso(180)}}).toJson());
            write(state + "/techwatch/requests/T-0002.json", QJsonDocument(QJsonObject{{"id", "T-0002"}, {"agent", "web"}, {"status", "approved"},
                {"title", "Done"}, {"technology", "x"}, {"created_at", iso(900)}}).toJson());
            write(state + "/scout/opps/O-0001.json", QJsonDocument(QJsonObject{{"id", "O-0001"}, {"title", "Demo day"}, {"kind", "event"},
                {"status", "new"}, {"fit", 3}, {"deadline", t0.date().addDays(5).toString(Qt::ISODate)}, {"found_at", iso(600)}}).toJson());
            write(state + "/scout/opps/O-0002.json", QJsonDocument(QJsonObject{{"id", "O-0002"}, {"title", "Later"}, {"kind", "event"},
                {"status", "new"}, {"fit", 3}, {"deadline", t0.date().addDays(30).toString(Qt::ISODate)}}).toJson());
        };
        const auto run = [&](const QString &state, const QDateTime &at, const QStringList &args = {}, QByteArray *out = nullptr) {
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("HERDR_MASTER_STATE", state);
            env.insert("HERDR_MASTER_HERDR", home.filePath("bin/herdr"));
            env.insert("HERDR_MASTER_NOTIFY", home.filePath("bin/notify-send"));
            env.insert("REMINDERS_NOW", at.toString(Qt::ISODate));
            env.insert("TZ", "UTC");
            p.setProcessEnvironment(env);
            p.start("python3", QStringList{script} + args);
            p.waitForFinished(20000);
            if (out)
                *out = p.readAllStandardOutput();
            const QByteArray err = p.readAllStandardError();
            if (p.exitCode() != 0 && !err.isEmpty())
                qWarning() << err;
            return p.exitCode();
        };
        // One line starting "-a Herdr Master" per notify-send call (bodies span lines).
        const auto notices = [&] {
            QFile f(log);
            if (!f.open(QIODevice::ReadOnly))
                return 0;
            return int(QString::fromUtf8(f.readAll()).count(QRegularExpression("(^|\\n)-a Herdr Master")));
        };
        const auto stateOf = [&](const QString &state) {
            QFile f(state + "/reminders/state.json");
            f.open(QIODevice::ReadOnly);
            return QJsonDocument::fromJson(f.readAll()).object();
        };

        // The same list, in the same order, as the app's.
        const QString a = home.filePath("a");
        make(a);
        QByteArray listed;
        QCOMPARE(run(a, t0, {"list"}, &listed), 0);
        QStringList scriptKeys;
        for (const auto &v : QJsonDocument::fromJson(listed).array())
            scriptKeys << v.toObject()["key"].toString();
        Decisions::Inputs in;
        for (const QString &name : {"devops", "lead", "web"}) {
            QFile f(a + "/cards/" + name + ".json");
            QVERIFY(f.open(QIODevice::ReadOnly));
            in.cards << QJsonDocument::fromJson(f.readAll()).object().toVariantMap();
        }
        in.live = {{"lead", "done"}, {"devops", "done"}, {"backend", "done"}, {"web", "done"}};
        in.liveKnown = true;
        in.answered = [](const QString &card, const QString &q) { return card == "web" && q == "q4"; };
        TechWatch tech(TechWatch::Config{a + "/techwatch/requests", QString(), "python3", false});
        for (const auto &g : tech.groups("all"))
            for (const auto &r : g.toMap()["requests"].toList())
                in.tech << r;
        Scout scout(Scout::Config{a + "/scout", QString(), QString(), "python3", home.filePath("seen.json"), false, 0});
        in.scout = scout.list("all", "");
        in.now = t0;
        QStringList appKeys;
        for (const auto &v : Decisions::collect(in))
            appKeys << v.toMap()["key"].toString();
        QCOMPARE(scriptKeys, appKeys);
        QCOMPARE(appKeys, QStringList({"question:lead/q1", "question:devops/q2", "question:web/q3", "scout:O-0001", "tech:T-0001"}));
        // Their fingerprints agree too (snoozes "until it changes" depend on it).
        for (const auto &v : QJsonDocument::fromJson(listed).array())
            for (const auto &w : Decisions::collect(in))
                if (w.toMap()["key"] == v.toObject()["key"].toString())
                    QCOMPARE(v.toObject()["fingerprint"].toString(), w.toMap()["fingerprint"].toString());
        QVERIFY(!QFile::exists(a + "/reminders/state.json"));  // list writes nothing

        // A forced stall: one notification, not two; again after the interval.
        QCOMPARE(run(a, t0), 0);
        QCOMPARE(notices(), 1);
        QCOMPARE(stateOf(a)["last_notice"].toObject()["kind"].toString(), QString("blocker+stall"));
        QVERIFY(stateOf(a)["stalled"].toBool());
        QCOMPARE(run(a, t0.addSecs(300)), 0);
        QCOMPARE(notices(), 1);
        QCOMPARE(run(a, t0.addSecs(3601)), 0);
        QCOMPARE(notices(), 2);
        QCOMPARE(stateOf(a)["last_notice"].toObject()["kind"].toString(), QString("stall"));
        QVERIFY(stateOf(a)["last_notice"].toObject()["body"].toString().contains("Names?"));

        // Quiet hours: nothing at 23:00 (default 09:00-22:00), then at 09:00.
        QFile::remove(log);
        const QString b = home.filePath("b");
        make(b);
        const QDateTime night = QDateTime::fromString("2026-12-08T23:00:00Z", Qt::ISODate);
        QCOMPARE(run(b, night), 0);
        QCOMPARE(notices(), 0);
        QVERIFY(stateOf(b)["stalled"].toBool());
        // Custom hours from the app's settings.
        write(b + "/reminders/settings.json", "{\"enabled\":true,\"interval_minutes\":60,\"active_from\":\"22:00\",\"active_to\":\"06:00\"}");
        QCOMPARE(run(b, night), 0);
        QCOMPARE(notices(), 1);
        // Off: nothing.
        QFile::remove(log);
        const QString c = home.filePath("c");
        make(c);
        write(c + "/reminders/settings.json", "{\"enabled\":false}");
        QCOMPARE(run(c, t0), 0);
        QCOMPARE(notices(), 0);

        // Snoozed (until it changes): nothing; reworded, the blocker is told.
        const QString e = home.filePath("e");
        make(e);
        QJsonObject sn;
        for (const auto &v : QJsonDocument::fromJson(listed).array())
            sn[v.toObject()["key"].toString()] = QJsonObject{{"mode", "change"}, {"fingerprint", v.toObject()["fingerprint"]}};
        write(e + "/reminders/snooze.json", QJsonDocument(QJsonObject{{"v", 1}, {"snoozes", sn}}).toJson());
        QCOMPARE(run(e, t0), 0);
        QCOMPARE(notices(), 0);
        QVERIFY(!stateOf(e)["stalled"].toBool());
        write(e + "/cards/lead.json", QJsonDocument(QJsonObject{{"agent", "lead"}, {"updated_at", iso(60)}, {"questions", QJsonArray{
            QJsonObject{{"id", "q1"}, {"text", "Names, again?"}, {"priority", "blocker"}, {"asked_at", iso(120)}}}}}).toJson());
        QCOMPARE(run(e, t0), 0);
        QCOMPARE(notices(), 1);

        // An agent working: no stall notice, but a new blocker is told at once, once.
        QFile::remove(log);
        agents("web");
        const QString w = home.filePath("w");
        make(w);
        QCOMPARE(run(w, t0), 0);
        QCOMPARE(notices(), 1);
        QCOMPARE(stateOf(w)["last_notice"].toObject()["kind"].toString(), QString("blocker"));
        QVERIFY(!stateOf(w)["stalled"].toBool());
        QCOMPARE(run(w, t0.addSecs(7200)), 0);
        QCOMPARE(notices(), 1);

        // The app's rules: a closed session's card, a card without "agent", a
        // card claiming master, a Tech request the app is deciding.
        QFile::remove(log);
        agents("");
        const QString r = home.filePath("r");
        make(r);
        // Closed sessions' agents are never listed, running again or not (0.18.1).
        write(r + "/closed.json", QJsonDocument(QJsonArray{QJsonObject{{"agent", "devops"}, {"session_id", "s1"}},
                                                           QJsonObject{{"agent", "old"}, {"session_id", "s2"}}}).toJson());
        write(r + "/cards/old.json", QJsonDocument(QJsonObject{{"agent", "old"}, {"questions", QJsonArray{
            QJsonObject{{"id", "o1"}, {"text", "Old?"}}}}}).toJson());
        write(r + "/cards/noname.json", QJsonDocument(QJsonObject{{"updated_at", iso(60)}, {"questions", QJsonArray{
            QJsonObject{{"id", "n1"}, {"text", "Unnamed?"}}}}}).toJson());
        write(r + "/cards/fake.json", QJsonDocument(QJsonObject{{"agent", "master"}, {"questions", QJsonArray{
            QJsonObject{{"id", "m1"}, {"text", "Impostor?"}}}}}).toJson());
        // A dismissed card (its agent isn't running) is left out too.
        write(r + "/cards/shelved.json", QJsonDocument(QJsonObject{{"agent", "shelved"}, {"questions", QJsonArray{
            QJsonObject{{"id", "s1"}, {"text", "Shelved?"}}}}}).toJson());
        write(r + "/dismissed.json", R"([{"agent":"shelved"}])");
        write(r + "/reminders/app.json", QJsonDocument(QJsonObject{{"at", t0.toString(Qt::ISODate)},
            {"deciding", QJsonArray{"tech:T-0001"}}, {"reopened", QJsonArray{QJsonArray{"web", "q4"}}}}).toJson());
        QByteArray rl;
        QCOMPARE(run(r, t0, {"list"}, &rl), 0);
        QStringList rk;
        for (const auto &v : QJsonDocument::fromJson(rl).array())
            rk << v.toObject()["key"].toString();
        // web's agent is idle (done): first among the normal ones; then oldest first.
        // devops is in closed.json but runs again: back, as on the cards list; "old" isn't.
        QCOMPARE(rk, QStringList({"question:lead/q1", "question:devops/q2", "question:web/q3", "question:web/q4",
                                  "scout:O-0001", "question:noname/n1"}));
        // The app's file, 20 minutes old: the app isn't running, the files alone.
        write(r + "/reminders/app.json", QJsonDocument(QJsonObject{{"at", t0.addSecs(-1200).toString(Qt::ISODate)},
            {"deciding", QJsonArray{"tech:T-0001"}}}).toJson());
        QCOMPARE(run(r, t0, {"list"}, &rl), 0);
        QVERIFY(QString::fromUtf8(rl).contains("tech:T-0001"));

        // A card caught mid-write: its blocker isn't told twice.
        QCOMPARE(run(r, t0), 0);
        QCOMPARE(notices(), 1);
        write(r + "/cards/lead.json", "{\"agent\": \"lead\", \"questi");
        QCOMPARE(run(r, t0.addSecs(60)), 0);
        QVERIFY(stateOf(r)["notified_blockers"].toArray().contains("question:lead/q1"));
        write(r + "/cards/lead.json", QJsonDocument(QJsonObject{{"agent", "lead"}, {"updated_at", iso(60)}, {"questions", QJsonArray{
            QJsonObject{{"id", "q1"}, {"text", "Names?"}, {"priority", "blocker"}, {"asked_at", iso(120)}}}}}).toJson());
        QCOMPARE(run(r, t0.addSecs(120)), 0);
        QCOMPARE(notices(), 1);
        // herdr unreadable for a run: the stall's timing stays as it was.
        const QString lastStall = stateOf(r)["last_stall_notice"].toString();
        QVERIFY(!lastStall.isEmpty());
        write(home.filePath("agents.json"), "not json");
        QCOMPARE(run(r, t0.addSecs(180)), 0);
        QCOMPARE(stateOf(r)["last_stall_notice"].toString(), lastStall);
        QVERIFY(!stateOf(r)["herdr_ok"].toBool());
        agents("");
        QCOMPARE(run(r, t0.addSecs(240)), 0);
        QCOMPARE(notices(), 1);  // not at once: the interval still counts
        // A corrupt snooze file is said, not taken as "nothing snoozed" quietly.
        write(r + "/reminders/snooze.json", "{broken");
        QCOMPARE(run(r, t0.addSecs(300)), 0);
        QVERIFY(!stateOf(r)["error"].toString().isEmpty());
        QVERIFY(QJsonDocument(stateOf(r)["problems"].toArray()).toJson().contains("reminders/snooze.json can't be read"));
        QVERIFY(QJsonDocument(stateOf(r)["problems"].toArray()).toJson().contains("only master.json may speak for master"));

        // notify-send failing: said in state.json, exit 1, tried again next run.
        QFile::remove(log);
        const QString f = home.filePath("f");
        make(f);
        write(home.filePath("bin/notify-send"), "#!/bin/sh\necho 'no server' >&2\nexit 3\n");
        QCOMPARE(run(f, t0), 1);
        QVERIFY(stateOf(f)["error"].toString().contains("no server"));
        QVERIFY(stateOf(f)["notified_blockers"].toArray().isEmpty());
    }

    void activeLinksParsing()
    {
        const QString ss = QStringLiteral(
            "LISTEN 0 4096 127.0.0.1:631 0.0.0.0:*\n"
            "LISTEN 0 512 127.0.0.1:33741 0.0.0.0:* users:((\"claude\",pid=11,fd=23))\n"
            "LISTEN 0 4096 100.64.0.10%tailscale0:64552 0.0.0.0:*\n"
            "LISTEN 0 4096 100.64.0.10%tailscale0:8443 0.0.0.0:*\n"
            "LISTEN 0 4096 0.0.0.0:5433 0.0.0.0:*\n"
            "LISTEN 0 4096 [::]:5433 [::]:*\n"
            "LISTEN 0 5 127.0.0.1:8090 0.0.0.0:* users:((\"python3\",pid=12,fd=3))\n"
            "LISTEN 0 50 127.0.0.1:47615 0.0.0.0:* users:((\"herdr-master\",pid=13,fd=60))\n"
            "LISTEN 0 511 [fd7a::10]%tailscale0:3000 [::]:* users:((\"node\",pid=14,fd=20))\n"
            "garbage line\n");
        const auto listeners = ActiveLinks::parseSs(ss);
        QCOMPARE(listeners.size(), 9);
        QCOMPARE(listeners[8].address, QString("fd7a::10"));
        QCOMPARE(listeners[8].iface, QString("tailscale0"));
        QCOMPARE(listeners[8].process, QString("node"));
        QCOMPARE(listeners[8].pid, 14);
        const QVariantMap status = ActiveLinks::parseStatus("{\"BackendState\":\"Running\",\"MagicDNSSuffix\":\"tail1.ts.net\",\n"
            "            \"Self\":{\"HostName\":\"laptop\",\"DNSName\":\"laptop.tail1.ts.net.\",\"TailscaleIPs\":[\"100.64.0.10\",\"fd7a::10\"],\"Online\":true,\"OS\":\"linux\"},\n"
            "            \"Peer\":{\"k\":{\"HostName\":\"phone\",\"DNSName\":\"phone.tail1.ts.net.\",\"TailscaleIPs\":[\"100.64.0.20\"],\"Online\":false,\"OS\":\"android\",\"LastSeen\":\"2026-12-08T18:30:00Z\"}}}");
        QVERIFY(status["ok"].toBool());
        QCOMPARE(status["self"].toMap()["dns"].toString(), QString("laptop.tail1.ts.net"));
        QCOMPARE(status["peers"].toList().size(), 1);
        QCOMPARE(status["peers"].toList()[0].toMap()["online"].toBool(), false);
        QVERIFY(!ActiveLinks::parseStatus("not json")["ok"].toBool());
        const QVariantList serves = ActiveLinks::parseServe("{\"Web\":{\"laptop.tail1.ts.net:8443\":{\"Handlers\":{\"/\":{\"Proxy\":\"http:/" "/127.0.0.1:47615\"}}},\n"
            "            \"laptop.tail1.ts.net:8790\":{\"Handlers\":{\"/\":{\"Proxy\":\"http:/" "/127.0.0.1:8790\"}}}}}");
        QCOMPARE(serves.size(), 2);
        QCOMPARE(serves[0].toMap()["localPort"].toInt(), 47615);
        QCOMPARE(serves[0].toMap()["url"].toString(), QString("https://laptop.tail1.ts.net:8443/"));

        const QVariantList services = ActiveLinks::services(listeners, status, serves, {{12, "python3 /opt/whisper/server.py"}},
                                                            {{12, "whisper"}});
        QStringList keys;
        QHash<QString, QVariantMap> byKey;
        for (const auto &v : services) {
            keys << v.toMap()["key"].toString();
            byKey.insert(v.toMap()["key"].toString(), v.toMap());
        }
        // System ports (631, tailscaled's own) and Claude Code's helpers are left out.
        QCOMPARE(keys, QStringList({"3000", "5433", "8090", "47615", "serve:https://laptop.tail1.ts.net:8790/"}));
        QCOMPARE(byKey["8090"]["name"].toString(), QString("Whisper (speech to text)"));
        QCOMPARE(byKey["8090"]["project"].toString(), QString("whisper"));
        QCOMPARE(byKey["8090"]["scope"].toString(), QString("local"));
        QVERIFY(!byKey["8090"].contains("tailnetUrl"));
        QCOMPARE(byKey["5433"]["scope"].toString(), QString("all"));
        QCOMPARE(byKey["5433"]["tailnetUrl"].toString(), QString("http://laptop.tail1.ts.net:5433/"));
        QCOMPARE(byKey["5433"]["tailnetHost"].toString(), QString("100.64.0.10"));
        QVERIFY(byKey["5433"]["otherUser"].toBool());
        QVERIFY(byKey["5433"]["tcpOnly"].toBool());
        QCOMPARE(byKey["3000"]["scope"].toString(), QString("tailnet"));
        QCOMPARE(byKey["3000"]["url"].toString(), QString("http://[fd7a::10]:3000/"));
        QCOMPARE(byKey["47615"]["servedUrl"].toString(), QString("https://laptop.tail1.ts.net:8443/"));
        QCOMPARE(byKey["47615"]["name"].toString(), QString("Herdr Master phone page"));
        QVERIFY(byKey["serve:https://laptop.tail1.ts.net:8790/"]["missing"].toBool());
        // Probed where it listens: only on ::1 means ::1.
        const auto six = ActiveLinks::services(ActiveLinks::parseSs("LISTEN 0 511 [::1]:5173 [::]:* users:((\"node\",pid=20,fd=20))\n"),
                                               status, {}, {}, {});
        QCOMPARE(six[0].toMap()["probeHost"].toString(), QString("::1"));
        // Names by whole words only.
        QCOMPARE(ActiveLinks::nameFor(4000, "node", "node /srv/invite-app/server.js"), QString("node"));
        QCOMPARE(ActiveLinks::nameFor(4000, "node", "node node_modules/.bin/vite --port 4000"), QString("Vite dev server"));
        // What serve publishes but can't be read is said.
        QStringList serveProblems;
        QVERIFY(ActiveLinks::parseServe("{oops", &serveProblems).isEmpty());
        QCOMPARE(serveProblems.size(), 1);
    }

    void activeLinksRegistryAndProbes()
    {
        QTemporaryDir dir;
        // One service up (a real listener) and one down, from a fake ss.
        QTcpServer up;
        QVERIFY(up.listen(QHostAddress::LocalHost));
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost));
        const int downPort = probe.serverPort();
        probe.close();
        write(dir.filePath("ss"), QString("#!/bin/sh\necho 'LISTEN 0 5 127.0.0.1:%1 0.0.0.0:* users:((\"node\",pid=1,fd=3))'\n"
                                          "echo 'LISTEN 0 5 127.0.0.1:%2 0.0.0.0:* users:((\"node\",pid=1,fd=4))'\n")
                                      .arg(up.serverPort()).arg(downPort).toUtf8());
        write(dir.filePath("tailscale"), "#!/bin/sh\necho 'not logged in' >&2\nexit 1\n");
        for (const QString &b : {"ss", "tailscale"})
            QFile::setPermissions(dir.filePath(b), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        // A bare-list registry with a field the app doesn't know, and a bad entry.
        const QString registry = dir.filePath("links.json");
        write(registry, QString("[{\"label\":\"Up\",\"url\":\"http:/" "/127.0.0.1:%1/\",\"group\":\"Local\",\"added_by\":\"master\"},{\"label\":\"\",\"url\":\"x\"}]")
                            .arg(up.serverPort()).toUtf8());
        ActiveLinks links(ActiveLinks::Config{dir.filePath("ss"), dir.filePath("tailscale"), registry, 60000, 1000, 2000});
        QCOMPARE(links.links().size(), 1);
        links.setWatching(true);
        QTRY_VERIFY(!links.refreshing() && links.services().size() == 2);
        QHash<int, QVariantMap> by;
        for (const auto &v : links.services())
            by.insert(v.toMap()["port"].toInt(), v.toMap());
        QTRY_COMPARE([&] { for (const auto &v : links.services()) if (v.toMap()["port"].toInt() == up.serverPort()) return v.toMap()["up"].toString(); return QString(); }(), QString("up"));
        QTRY_COMPARE([&] { for (const auto &v : links.services()) if (v.toMap()["port"].toInt() == downPort) return v.toMap()["up"].toString(); return QString(); }(), QString("down"));
        // Tailscale failing is said, not hidden; the bad entry too.
        QVERIFY(!links.tailnet()["ok"].toBool());
        QVERIFY(links.tailnet()["error"].toString().contains("not logged in"));
        QVERIFY(links.problems().join("\n").contains("entry 2"));

        // Add: checked, appended, the file's form and fields kept.
        QVERIFY(!links.addLink("Bad", "ftp://x", "", ""));
        QVERIFY(!links.lastError().isEmpty());
        QVERIFY(!links.addLink("", "https://staging.example/", "", ""));
        QVERIFY(links.addLink("Staging", "https://staging.example/", "Staging", "release"));
        QVERIFY(!links.addLink("Again", "https://staging.example/", "", ""));  // already listed
        QFile f(registry);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonArray saved = QJsonDocument::fromJson(f.readAll()).array();
        f.close();
        QCOMPARE(saved.size(), 3);
        QCOMPARE(saved[0].toObject()["added_by"].toString(), QString("master"));
        QCOMPARE(saved[2].toObject()["label"].toString(), QString("Staging"));
        QCOMPARE(links.links().size(), 2);
        // Remove: only the one named; a missing one is said.
        QVERIFY(links.removeLink("https://staging.example/", "Staging"));
        QVERIFY(!links.removeLink("https://staging.example/", "Staging"));
        QCOMPARE(links.links().size(), 1);
        // The object form keeps its other fields.
        write(registry, "{\"v\": 2, \"owner\": \"master\", \"links\": []}");
        QVERIFY(links.addLink("Docs", "https://docs.example/", "", ""));
        QFile obj(registry);
        QVERIFY(obj.open(QIODevice::ReadOnly));
        const QJsonObject top = QJsonDocument::fromJson(obj.readAll()).object();
        obj.close();
        QCOMPARE(top["owner"].toString(), QString("master"));
        QCOMPARE(top["v"].toInt(), 2);
        QCOMPARE(top["links"].toArray().size(), 1);
        // Removed by its address, whatever its (long) name.
        QVERIFY(links.removeLink("https://docs.example/", "something else"));
        // A registry that isn't JSON is never overwritten.
        write(registry, "{broken");
        QVERIFY(!links.addLink("X", "https://x.example/", "", ""));
        QFile g(registry);
        QVERIFY(g.open(QIODevice::ReadOnly));
        QCOMPARE(g.readAll(), QByteArray("{broken"));
    }

    void answerOneSendsThatQuestion()
    {
        QTemporaryDir dir;
        write(dir.filePath("cards/gpu.json"), "{\"v\":1,\"agent\":\"gpu\",\"label\":\"GPU\",\"updated_at\":\"2026-12-08T09:00:00Z\",\"state\":\"needs_you\",\n"
            "            \"questions\":[{\"id\":\"q1\",\"text\":\"Fix?\",\"kind\":\"single\",\"priority\":\"blocker\",\"options\":[{\"id\":\"yes\",\"label\":\"Yes\"},{\"id\":\"no\",\"label\":\"No\"}]},\n"
            "                         {\"id\":\"q2\",\"text\":\"Note?\",\"kind\":\"text\"}]}");
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        Backend backend(config);
        backend.start();
        backend.updateDecisions();
        QCOMPARE(backend.decisions()->count(), 1);  // one per agent in the top
        QCOMPARE(backend.decisions()->items()[0].toMap()["key"].toString(), QString("question:gpu/q1"));
        QCOMPARE(backend.decisions()->items()[0].toMap()["more"].toInt(), 1);
        QSignalSpy notices(&backend, &Backend::notice);
        QVERIFY(!backend.answerOne("gpu", "q1"));  // nothing picked
        backend.setDraft("gpu/q1#sel", "yes");
        backend.setDraft("gpu/q2", "a note for the other question");
        QVERIFY(backend.answerOne("gpu", "q1"));
        const auto out = lines(dir.filePath("outbox.jsonl"));
        QCOMPARE(out.size(), 1);
        QCOMPARE(out[0]["message"].toString(), QString("[dashboard] card=gpu q=q1 answer=yes"));
        // The other question's draft stays; the answered one leaves the inbox.
        QCOMPARE(backend.draft("gpu/q2"), QString("a note for the other question"));
        QVERIFY(!backend.answerOne("gpu", "q1"));
        QVERIFY(!backend.answerOne("gpu", "q9"));
        backend.updateDecisions();
        QCOMPARE(backend.decisions()->count(), 1);
        QCOMPARE(backend.decisions()->items()[0].toMap()["key"].toString(), QString("question:gpu/q2"));
        // The phone gets the same inbox.
        const QJsonObject state = backend.phone()->phoneState(false, false);
        QCOMPARE(state["decisions"].toArray().size(), 1);
        QCOMPARE(state["decisions"].toArray()[0].toObject()["questionId"].toString(), QString("q2"));
        QVERIFY(state.contains("links"));
    }

    // 0.18.1: a group is one decision; low ones never in the top 5; closed
    // agents left out; a Scout deadline within 3 days is high; the top 5.
    void decisionsTopFiveAndGroups()
    {
        const QDateTime now = QDateTime::fromString("2026-12-08T10:00:00Z", Qt::ISODate);
        const auto iso = [&](int hours) { return now.addSecs(-3600 * hours).toString(Qt::ISODate); };
        const auto q = [&](const QString &id, const QString &priority, int hours, const QString &group = {}) {
            QVariantMap m{{"id", id}, {"text", "Q " + id}, {"asked_at", iso(hours)},
                          {"options", QVariantList{QVariantMap{{"id", "a"}, {"label", "A"}}}}};
            if (!priority.isEmpty()) m["priority"] = priority;
            if (!group.isEmpty()) m["group"] = group;
            return QVariant(m);
        };
        Decisions::Inputs in;
        in.cards << QVariantMap{{"agent", "lead"}, {"updated_at", iso(1)}, {"questions", QVariantList{
            q("s1", "normal", 2, "Spec 028"), q("s2", "blocker", 1, "Spec 028"), q("s3", "low", 9, "Spec 028"),
            q("solo", "high", 3, "Alone"), q("l1", "low", 50)}}};
        in.cards << QVariantMap{{"agent", "web"}, {"updated_at", iso(1)}, {"questions", QVariantList{
            q("w1", "high", 4), q("w2", "normal", 5), q("w3", "normal", 6), q("w4", "", 7)}}};
        in.cards << QVariantMap{{"agent", "gone"}, {"updated_at", iso(1)}, {"questions", QVariantList{q("g1", "blocker", 1)}}};
        in.closed = {"gone"};
        in.live = {{"lead", "idle"}, {"web", "working"}, {"gone", "idle"}};
        in.liveKnown = true;
        in.scout << QVariantMap{{"id", "O-1"}, {"status", "new"}, {"title", "Soon"}, {"deadline", now.date().addDays(3).toString(Qt::ISODate)}};
        in.scout << QVariantMap{{"id", "O-2"}, {"status", "new"}, {"title", "Later"}, {"deadline", now.date().addDays(4).toString(Qt::ISODate)}};
        in.now = now;
        QStringList keys;
        const QVariantList all = Decisions::collect(in);
        for (const auto &v : all)
            keys << v.toMap()["key"].toString();
        QCOMPARE(keys, QStringList({"group:lead/Spec 028", "group:lead/Alone", "question:web/w1", "scout:O-1",
                                    "question:web/w4", "question:web/w3", "question:web/w2", "scout:O-2", "question:lead/l1"}));
        // The group: its most pressing member's priority, its oldest one's age, every question in it.
        const QVariantMap group = all[0].toMap();
        QCOMPARE(group["kind"].toString(), QString("group"));
        QCOMPARE(group["priority"].toString(), QString("blocker"));
        QCOMPARE(group["ageSeconds"].toLongLong(), 9 * 3600);
        QCOMPARE(group["questions"].toList().size(), 3);
        QCOMPARE(group["questions"].toList()[2].toMap()["questionId"].toString(), QString("s3"));
        QCOMPARE(group["idle"].toInt(), 1);
        // A group of one stays a group (its key, snooze and "told" don't change as it's answered).
        QCOMPARE(all[1].toMap()["kind"].toString(), QString("group"));
        QCOMPARE(all[1].toMap()["questions"].toList().size(), 1);
        QCOMPARE(all[3].toMap()["priority"].toString(), QString("high"));   // 3 days left
        QCOMPARE(all[7].toMap()["priority"].toString(), QString("normal")); // 4 days left

        QTemporaryDir dir;
        Decisions d(dir.filePath("reminders"));
        d.setClock([&] { return now; });
        d.setInputs(in);
        // One per agent: lead, web and the scout, each its most pressing; fewer than 5.
        QCOMPARE(d.count(), 3);
        QCOMPARE(d.laterCount(), 6);
        QCOMPARE(d.blockerCount(), 1);
        QStringList top;
        QList<int> more;
        for (const auto &v : d.items())
            if (v.toMap()["top"].toBool()) {
                top << v.toMap()["key"].toString();
                more << v.toMap()["more"].toInt();
            }
        QCOMPARE(top, QStringList({"group:lead/Spec 028", "question:web/w1", "scout:O-1"}));
        QCOMPARE(more, QList<int>({2, 3, 1}));  // "+N more from <agent>"
        // A snoozed one leaves the top; its agent's next comes in.
        QVERIFY(d.snooze("group:lead/Spec 028", "hour"));
        top.clear();
        for (const auto &v : d.items())
            if (v.toMap()["top"].toBool())
                top << v.toMap()["key"].toString();
        QCOMPARE(top, QStringList({"group:lead/Alone", "question:web/w1", "scout:O-1"}));
        QCOMPARE(d.items().last().toMap()["key"].toString(), QString("group:lead/Spec 028"));
        // One agent with 3 blockers, another with 1 normal: one of each, never a second blocker.
        Decisions::Inputs two;
        two.cards << QVariantMap{{"agent", "ops"}, {"updated_at", iso(1)}, {"questions", QVariantList{
            q("b1", "blocker", 3), q("b2", "blocker", 2), q("b3", "blocker", 1)}}};
        two.cards << QVariantMap{{"agent", "docs"}, {"updated_at", iso(1)}, {"questions", QVariantList{q("n1", "normal", 1)}}};
        two.now = now;
        d.setInputs(two);
        top.clear();
        for (const auto &v : d.items())
            if (v.toMap()["top"].toBool())
                top << v.toMap()["key"].toString();
        QCOMPARE(top, QStringList({"question:ops/b1", "question:docs/n1"}));
        QCOMPARE(d.count(), 2);
        QCOMPARE(d.blockerCount(), 1);
        QCOMPARE(d.laterCount(), 2);
        QCOMPARE(d.items()[0].toMap()["more"].toInt(), 2);
        QCOMPARE(d.items()[1].toMap()["more"].toInt(), 0);
        // Tech requests count under the agent that filed them.
        two.tech << QVariantMap{{"id", "T-1"}, {"status", "proposed"}, {"agent", "docs"}, {"title", "X"}, {"createdAt", iso(9)}};
        d.setInputs(two);
        top.clear();
        for (const auto &v : d.items())
            if (v.toMap()["top"].toBool())
                top << v.toMap()["key"].toString();
        QCOMPARE(top, QStringList({"question:ops/b1", "tech:T-1"}));  // docs' older one; n1 goes to Later
        QCOMPARE(d.items()[1].toMap()["more"].toInt(), 1);
        // Only low ones left: nothing counted.
        Decisions::Inputs lowOnly;
        lowOnly.cards << QVariantMap{{"agent", "web"}, {"questions", QVariantList{q("x", "low", 1)}}};
        lowOnly.now = now;
        d.setInputs(lowOnly);
        QCOMPARE(d.count(), 0);
        QCOMPARE(d.laterCount(), 1);
    }

    // The script groups, ranks and counts as the app does (one per agent in the
    // top); its notices count that top.
    void remindersScriptTopFive()
    {
        const QString script = QStringLiteral(SRCDIR "/../tools/reminders.py");
        QTemporaryDir home;
        const QString log = home.filePath("notices.log");
        write(home.filePath("bin/notify-send"), QString("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '%1'\n").arg(log).toUtf8());
        write(home.filePath("bin/herdr"), "#!/bin/sh\necho '{\"result\":{\"agents\":[{\"name\":\"lead\",\"agent_status\":\"idle\"},{\"name\":\"web\",\"agent_status\":\"idle\"}]}}'\n");
        for (const QString &b : {"bin/notify-send", "bin/herdr"})
            QFile::setPermissions(home.filePath(b), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QDateTime t0 = QDateTime::fromString("2026-12-08T10:00:00Z", Qt::ISODate);
        const auto iso = [&](int hours) { return t0.addSecs(-3600 * hours).toString(Qt::ISODate); };
        const QString st = home.filePath("s");
        QJsonArray lead{QJsonObject{{"id", "s1"}, {"text", "One?"}, {"priority", "high"}, {"asked_at", iso(2)}, {"group", "Spec 028"}},
                        QJsonObject{{"id", "s2"}, {"text", "Two?"}, {"priority", "normal"}, {"asked_at", iso(8)}, {"group", "Spec 028"}}};
        for (int i = 0; i < 4; ++i)
            lead.append(QJsonObject{{"id", QString("n%1").arg(i)}, {"text", QString("N%1?").arg(i)}, {"priority", "normal"}, {"asked_at", iso(3 + i)}});
        for (int i = 0; i < 3; ++i)
            lead.append(QJsonObject{{"id", QString("l%1").arg(i)}, {"text", QString("L%1?").arg(i)}, {"priority", "low"}, {"asked_at", iso(30)}});
        write(st + "/cards/lead.json", QJsonDocument(QJsonObject{{"agent", "lead"}, {"updated_at", iso(1)}, {"questions", lead}}).toJson());
        write(st + "/cards/old.json", QJsonDocument(QJsonObject{{"agent", "old"}, {"questions", QJsonArray{
            QJsonObject{{"id", "o"}, {"text", "Closed?"}, {"priority", "blocker"}}}}}).toJson());
        // web: 3 blockers; only its first is in the top (one per agent).
        QJsonArray web;
        for (int i = 0; i < 3; ++i)
            web.append(QJsonObject{{"id", QString("b%1").arg(i)}, {"text", QString("B%1?").arg(i)}, {"priority", "blocker"}, {"asked_at", iso(5 - i)}});
        write(st + "/cards/web.json", QJsonDocument(QJsonObject{{"agent", "web"}, {"updated_at", iso(1)}, {"questions", web}}).toJson());
        write(st + "/closed.json", R"([{"agent":"old","session_id":"x"}])");
        const auto run = [&](const QStringList &args, QByteArray *out = nullptr) {
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("HERDR_MASTER_STATE", st);
            env.insert("HERDR_MASTER_HERDR", home.filePath("bin/herdr"));
            env.insert("HERDR_MASTER_NOTIFY", home.filePath("bin/notify-send"));
            env.insert("REMINDERS_NOW", t0.toString(Qt::ISODate));
            env.insert("TZ", "UTC");
            p.setProcessEnvironment(env);
            p.start("python3", QStringList{script} + args);
            p.waitForFinished(20000);
            if (out)
                *out = p.readAllStandardOutput();
            return p.exitCode();
        };
        QByteArray listed;
        QCOMPARE(run({"list"}, &listed), 0);
        QStringList keys, top;
        for (const auto &v : QJsonDocument::fromJson(listed).array()) {
            keys << v.toObject()["key"].toString();
            if (v.toObject()["top"].toBool())
                top << v.toObject()["key"].toString();
        }
        // The app's list from the same card, for parity.
        Decisions::Inputs in;
        for (const QString &c : {"lead", "web"}) {
            QFile f(st + "/cards/" + c + ".json");
            QVERIFY(f.open(QIODevice::ReadOnly));
            in.cards << QJsonDocument::fromJson(f.readAll()).object().toVariantMap();
        }
        in.live = {{"lead", "idle"}, {"web", "idle"}};
        in.liveKnown = true;
        in.now = t0;
        QStringList appKeys;
        for (const auto &v : Decisions::collect(in))
            appKeys << v.toMap()["key"].toString();
        QCOMPARE(keys, appKeys);
        QCOMPARE(keys.first(), QString("question:web/b0"));
        // The same top as the app: one per agent.
        QCOMPARE(top, QStringList({"question:web/b0", "group:lead/Spec 028"}));
        {
            QTemporaryDir rd;
            Decisions app(rd.filePath("reminders"));
            app.setClock([&] { return t0; });
            app.setInputs(in);
            QStringList appTop;
            for (const auto &v : app.items())
                if (v.toMap()["top"].toBool())
                    appTop << v.toMap()["key"].toString();
            QCOMPARE(appTop, top);
        }
        QVERIFY(!keys.contains("question:old/o"));
        QVERIFY(std::none_of(top.begin(), top.end(), [](const QString &k) { return k.startsWith("question:lead/l"); }));
        // A stall: the notice counts the top 5 and says how many are later.
        QCOMPARE(run({}), 0);
        QFile n(log);
        QVERIFY(n.open(QIODevice::ReadOnly));
        const QString notice = QString::fromUtf8(n.readAll());
        // web's first blocker only (its others are Later); counts from the per-agent top.
        QVERIFY2(notice.contains("Blocker: web needs you"), qPrintable(notice));
        QVERIFY2(notice.contains("B0?") && !notice.contains("B1?") && !notice.contains("B2?"), qPrintable(notice));
        QVERIFY2(notice.contains("B0?") && notice.contains("(+2 more blockers)"), qPrintable(notice));  // its others, said
        QVERIFY2(notice.contains("1 more in the top 2, 9 later"), qPrintable(QString(notice).replace(QChar(10), " / ")));
    }

    // ---- HQ plugin ----

    static void hqSettings(const QString &dir, const QString &url, bool enabled = true) {
        write(dir + "/settings.json",
              QJsonDocument(QJsonObject{{"hq", QJsonObject{{"enabled", enabled}, {"url", url}}}}).toJson());
    }
    static QString hqCards(const QString &dir) {
        QDir(dir).mkpath("cards");
        write(dir + "/cards/alpha.json",
              card("alpha", "needs_you", "2026-01-01T10:00:00+01:00", R"([
                {"id":"q1","text":"?","kind":"single","options":[{"id":"y","label":"Y"},{"id":"n","label":"N"}]},
                {"id":"q2","text":"?","kind":"single","type":"decision","options":[{"id":"y","label":"Y"}]},
                {"id":"q3","text":"?","kind":"text","options":[]}])"));
        return dir;
    }

    void hqIsOffByDefault()
    {
        QTemporaryDir dir;
        hqCards(dir.path());
        FakeHq hq;
        QVERIFY(hq.listen());
        // A good token file is there, and still nothing reads it or calls HQ.
        BackendConfig config{dir.path(), "test-pane", fakeSessionHerdr(dir.path()), dir.filePath("no.sock"),
                             "wl-paste", dir.filePath("sessions")};
        config.hqTokenFile = hqTokenFile(dir.path());
        Backend backend(config);
        backend.sessions()->setPollInterval(20);
        backend.sessions()->setKeyDelay(10);
        backend.start();
        QCOMPARE(backend.cards()->rowCount(), 1);
        QCOMPARE(backend.hq()->state(), QString("off"));
        QVERIFY(!backend.hq()->enabled());
        QVERIFY(backend.hq()->idle());  // no network manager, no active timer

        // The picker's draft is ignored: no type on the line while it is off.
        backend.setDraft("alpha/q1#sel", "y");
        backend.setDraft("alpha/q1#type", "policy");
        backend.setDraft("alpha/q3", "free text");
        QVERIFY(backend.submitCard("alpha"));
        QSignalSpy closed(backend.sessions(), &Sessions::closed);
        QVERIFY(backend.closeAgent("alpha"));
        QTRY_COMPARE(closed.size(), 1);
        backend.setNotifications(false);  // settings.json is written without "hq"
        QTest::qWait(300);

        QCOMPARE(hq.connections, 0);
        QVERIFY(hq.requests.isEmpty());
        QVERIFY(backend.hq()->idle());
        QCOMPARE(backend.hq()->state(), QString("off"));
        QFile out(dir.filePath("outbox.jsonl"));
        QVERIFY(out.open(QIODevice::ReadOnly));
        const QByteArray raw = out.readAll();
        QVERIFY(!raw.contains("\"type\""));
        QVERIFY(!raw.contains("hq"));
        QFile settings(dir.filePath("settings.json"));
        QVERIFY(settings.open(QIODevice::ReadOnly));
        QVERIFY(!settings.readAll().contains("hq"));
        // Master got the answer as before.
        QTRY_VERIFY(std::any_of(callLines(dir.path()).cbegin(), callLines(dir.path()).cend(), [](const QString &c) {
            return c.startsWith("agent|prompt|test-pane|[dashboard] card=alpha q=q1 answer=y");
        }));
    }

    void hqMirrorsAnAppendedBatchAndMasterStaysUnchanged()
    {
        QTemporaryDir dir;
        hqCards(dir.path());
        FakeHq hq;
        QVERIFY(hq.listen());
        hqSettings(dir.path(), hq.url());
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        config.hqTokenFile = hqTokenFile(dir.path());
        Backend backend(config);
        backend.start();
        QTRY_COMPARE(backend.hq()->state(), QString("online"));
        QVERIFY(backend.hq()->enabled());
        // The badge: the status reply fills it (section 4, 8).
        QCOMPARE(backend.hq()->badge().value("review_waiting").toInt(), 2);
        QCOMPARE(backend.hq()->badge().value("answers_waiting").toInt(), 1);

        backend.setDraft("alpha/q1#sel", "y");
        backend.setDraft("alpha/q1#type", "policy");
        backend.setDraft("alpha/q1", "also row 12");
        backend.setDraft("alpha/q2#sel", "y");           // no picker: the card's type
        backend.setDraft("alpha/q3", "free");
        backend.setDraft("alpha/q3#type", "event");      // explicit "no type"
        QVERIFY(backend.submitCard("alpha"));

        QTRY_VERIFY(!hq.posts().isEmpty());
        const FakeHq::Request post = hq.posts().first();
        QCOMPARE(post.path, QByteArray("/plugin/v1/answers"));
        QCOMPARE(post.auth, QByteArray("Bearer ") + kHqSecret);
        QCOMPARE(post.contentType, QByteArray("application/json"));
        const auto written = lines(dir.filePath("outbox.jsonl"));
        QVERIFY(!written.isEmpty());
        const QJsonObject sent = QJsonDocument::fromJson(post.body).object();
        QCOMPARE(sent["outbox_id"].toString(), written[0]["id"].toString());
        QCOMPARE(sent["at"].toString(), written[0]["at"].toString());
        QCOMPARE(sent["card"].toString(), QString("alpha"));
        const QJsonArray answers = sent["answers"].toArray();
        QCOMPARE(answers.size(), 3);
        QCOMPARE(answers[0].toObject(),
                 (QJsonObject{{"q", "q1"}, {"answer", QJsonArray{"y"}}, {"text", "also row 12"}, {"type", "policy"}}));
        QCOMPARE(answers[1].toObject(), (QJsonObject{{"q", "q2"}, {"answer", QJsonArray{"y"}}, {"type", "decision"}}));
        QCOMPARE(answers[2].toObject(), (QJsonObject{{"q", "q3"}, {"answer", QJsonArray()}, {"text", "free"}}));
        QVERIFY(!sent.contains("images"));
        // The type is in the outbox line (so HQ can read it back), not in master's message.
        QCOMPARE(written[0]["answers"].toArray()[0].toObject()["type"].toString(), QString("policy"));
        QVERIFY(!written[0]["message"].toString().contains("type"));
        QTRY_VERIFY(!callLines(dir.path()).isEmpty());
        const QString call = callLines(dir.path()).first();
        QVERIFY2(call.startsWith("agent|prompt|test-pane|[dashboard] card=alpha q=q1 answer=y"), qPrintable(call));
        QVERIFY(!call.contains("type") && !call.contains("policy"));
        // A badge refresh follows a good post.
        QTRY_VERIFY(std::any_of(hq.requests.cbegin() + 1, hq.requests.cend(),
                                [](const FakeHq::Request &r) { return r.path == "/plugin/v1/status"; }));
    }

    void hqTypeInTheOutboxLineAndOldLinesStillLoad()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("outbox.jsonl");
        write(path,
              R"({"id":"a","at":"t","card":"c","target":"m","q":null,"answer":[],"text":"","answers":[{"q":"q1","answer":["y"],"text":""}],"images":[],"message":"m1","delivered":true,"error":null})"
              "\n"
              R"({"id":"b","at":"t","card":"c","target":"m","q":"q9","answer":["n"],"text":"v1 note","images":[],"message":"m2","delivered":true,"error":null})"
              "\n"
              R"({"id":"c","at":"t","card":"c","target":"m","answers":[{"q":"q1","answer":[],"text":"x","type":"policy","future":1}],"images":[],"message":"m3","delivered":true})"
              "\n");
        Outbox outbox(path, "/bin/true", "m");
        QSignalSpy appended(&outbox, &Outbox::appended);
        outbox.load();
        QVERIFY(appended.isEmpty());  // replay at load is not mirrored
        QCOMPARE(outbox.entries().size(), 3);
        QCOMPARE(outbox.entries()[0].answers[0].type, QString());
        QCOMPARE(outbox.entries()[1].answers[0].question, QString("q9"));
        QCOMPARE(outbox.entries()[2].answers[0].type, QString("policy"));
        OutboxEntry e;
        e.card = "c";
        e.message = "x";
        e.answers << Protocol::Answer{"q1", {"y"}, "", {}, "decision"} << Protocol::Answer{"q2", {"n"}, "", {}, ""};
        QVERIFY(!outbox.enqueue(e).isEmpty());
        QCOMPARE(appended.size(), 1);
        const auto written = lines(path);
        const QJsonArray a = written.last()["answers"].toArray();
        QCOMPARE(a[0].toObject()["type"].toString(), QString("decision"));
        QVERIFY(!a[1].toObject().contains("type"));  // only when non-empty
    }

    void hqEventsFromTheApp()
    {
        QTemporaryDir dir;
        hqCards(dir.path());
        QDir(dir.path()).mkpath("cards");
        FakeHq hq;
        QVERIFY(hq.listen());
        hqSettings(dir.path(), hq.url());
        write(dir.filePath("status"), "working");
        BackendConfig config{dir.path(), "test-pane", fakeSessionHerdr(dir.path()), dir.filePath("no.sock"),
                             "wl-paste", dir.filePath("sessions")};
        config.hqTokenFile = hqTokenFile(dir.path());
        Backend backend(config);
        backend.sessions()->setPollInterval(20);
        backend.sessions()->setKeyDelay(10);
        backend.start();
        QTRY_COMPARE(backend.hq()->state(), QString("online"));

        auto events = [&] {
            QList<QJsonObject> out;
            for (const auto &r : hq.posts())
                if (r.path == "/plugin/v1/events")
                    out << QJsonDocument::fromJson(r.body).object();
            return out;
        };
        QVERIFY(backend.closeAgent("alpha"));
        QTRY_COMPARE(events().size(), 1);
        QCOMPARE(events()[0]["kind"].toString(), QString("closed"));
        QCOMPARE(events()[0]["card"].toString(), QString("alpha"));
        QCOMPARE(events()[0]["session_id"].toString(), QString("sid-1"));
        QVERIFY(!events()[0].contains("workspace"));  // empty fields are left out
        QVERIFY(!events()[0]["at"].toString().isEmpty());
        // The event is in memory only: the outbox line is today's.
        for (const auto &line : lines(dir.filePath("outbox.jsonl")))
            QVERIFY(!line.contains("hqEvent") && !line.contains("session_id"));

        emit backend.workspaces()->started("beta", "w7", "sess-9", "t", "l");
        emit backend.workspaces()->started("gamma", "w8", "", "t", "l");
        QTRY_COMPARE(events().size(), 3);
        QCOMPARE(events()[1]["kind"].toString(), QString("resumed"));
        QCOMPARE(events()[1]["session_id"].toString(), QString("sess-9"));
        QCOMPARE(events()[1]["workspace"].toString(), QString("w7"));
        QCOMPARE(events()[2]["kind"].toString(), QString("started"));
        QVERIFY(!events()[2].contains("session_id"));
        QCOMPARE(events()[2]["workspace"].toString(), QString("w8"));

    }

    void hqDismissAndRestoreAreMirroredWhereMasterIsTold()
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/asking.json"), R"({"agent":"asking","questions":[{"id":"q1","text":"?"}]})");
        write(dir.filePath("topology.json"), R"({"workspaces":[],"panes":[],"agents":[]})");
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("herdr.sock")));
        FakeHq hq;
        QVERIFY(hq.listen());
        hqSettings(dir.path(), hq.url());
        BackendConfig config{dir.path(), "test-pane", fakeTopologyHerdr(dir.path()), dir.filePath("herdr.sock")};
        config.claudeSessions = dir.filePath("claude-sessions");
        config.claudeProjects = dir.filePath("projects");
        config.hqTokenFile = hqTokenFile(dir.path());
        Backend backend(config);
        backend.start();
        QTRY_VERIFY(backend.herdrAvailable());
        QTRY_COMPARE(backend.hq()->state(), QString("online"));
        QTRY_COMPARE(backend.cards()->rowCount(), 1);
        auto events = [&] {
            QStringList out;
            for (const auto &r : hq.posts())
                if (r.path == "/plugin/v1/events")
                    out << QJsonDocument::fromJson(r.body).object()["kind"].toString();
            return out;
        };
        QVERIFY(backend.dismissCard("asking"));
        QTRY_COMPARE(events(), QStringList{"dismissed"});
        QVERIFY(backend.restoreCard("asking"));
        QTRY_COMPARE(events(), (QStringList{"dismissed", "restored"}));
    }

    void hqDownKeepsEverythingWorkingAndQueuesInOrder()
    {
        QTemporaryDir dir;
        hqCards(dir.path());
        FakeHq hq;
        QVERIFY(hq.listen());
        const QString url = hq.url();
        const quint16 port = hq.port();
        hq.stop();  // HQ is down from the start
        hqSettings(dir.path(), url);
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        config.hqTokenFile = hqTokenFile(dir.path());
        Backend backend(config);
        backend.hq()->setIntervals(100, 3600000);
        backend.start();
        QTRY_COMPARE(backend.hq()->state(), QString("offline"));
        QVERIFY(!backend.hq()->lastError().isEmpty());
        QVERIFY(backend.hq()->enabled());

        // Master gets every answer as today.
        backend.setDraft("alpha/q1#sel", "y");
        QVERIFY(backend.submitCard("alpha"));
        backend.reopen("alpha", "q1");
        backend.setDraft("alpha/q1#sel", "n");
        QVERIFY(backend.submitCard("alpha"));
        QTRY_COMPARE(callLines(dir.path()).size(), 2);
        QTRY_COMPARE(backend.hq()->pending(), 2);

        // HQ comes back: the queue goes out in order, one at a time.
        QVERIFY(hq.listen(port));
        QTRY_COMPARE(backend.hq()->pending(), 0);
        QCOMPARE(backend.hq()->state(), QString("online"));
        const auto posts = hq.posts();
        QCOMPARE(posts.size(), 2);
        QCOMPARE(QJsonDocument::fromJson(posts[0].body).object()["answers"].toArray()[0].toObject()["answer"].toArray(),
                 QJsonArray{"y"});
        QCOMPARE(QJsonDocument::fromJson(posts[1].body).object()["answers"].toArray()[0].toObject()["answer"].toArray(),
                 QJsonArray{"n"});
    }

    void hqQueueNeverGrowsPastTwoHundred()
    {
        QTemporaryDir dir;
        hqCards(dir.path());
        FakeHq hq;
        QVERIFY(hq.listen());
        const QString url = hq.url();
        hq.stop();
        hqSettings(dir.path(), url);
        BackendConfig config{dir.path(), "test-pane", "/bin/false", dir.filePath("no.sock")};
        config.hqTokenFile = hqTokenFile(dir.path());
        Backend backend(config);
        backend.hq()->setIntervals(3600000, 3600000);
        backend.start();
        QTRY_COMPARE(backend.hq()->state(), QString("offline"));
        OutboxEntry general;  // a message HQ has no use for is not queued
        general.text = "x";
        general.message = "x";
        backend.hq()->mirror(general);
        QCOMPARE(backend.hq()->pending(), 0);
        for (int i = 0; i < 230; ++i) {
            OutboxEntry e;
            e.card = "alpha";
            e.message = "m";
            e.answers << Protocol::Answer{"q1", {"y"}, QString::number(i), {}, ""};
            backend.hq()->mirror(e);
        }
        QCOMPARE(backend.hq()->pending(), HqClient::kMaxQueue);
    }

    void hqAnswersEachStatusAsTheSpecSays()
    {
        QTemporaryDir dir;
        hqCards(dir.path());
        FakeHq hq;
        QVERIFY(hq.listen());
        hqSettings(dir.path(), hq.url());
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        config.hqTokenFile = hqTokenFile(dir.path());
        Backend backend(config);
        backend.hq()->setIntervals(100, 600);
        QStringList notices;
        connect(&backend, &Backend::notice, this, [&](const QString &t) { notices << t; });
        g_logLines.clear();
        g_previousHandler = qInstallMessageHandler(captureLog);
        backend.start();
        QTRY_COMPARE(backend.hq()->state(), QString("online"));

        int status = 200;
        QByteArray body = R"({"ok":true})";
        bool statusFollows = false;  // while HQ is "broken", its status route is too
        hq.handler = [&](const FakeHq::Request &r) {
            if (r.path == "/plugin/v1/status" && !statusFollows)
                return qMakePair(200, QByteArray(R"({"ok":true,"badge":{"online":true}})"));
            return qMakePair(status, body);
        };
        auto post = [&](const QString &text) {
            OutboxEntry e;
            e.card = "alpha";
            e.answers << Protocol::Answer{"q1", {"y"}, text, {}, ""};
            backend.hq()->mirror(e);
        };
        auto postsNow = [&] { return hq.posts().size(); };

        // 400: dropped, never retried, one warning line, shown as the last error.
        status = 400;
        body = R"({"ok":false,"error":"answers[0].q is required"})";
        int before = postsNow();
        post("a");
        QTRY_COMPARE(postsNow(), before + 1);
        QTRY_VERIFY(backend.hq()->lastError().contains("answers[0].q is required"));
        QCOMPARE(backend.hq()->pending(), 0);
        QTest::qWait(350);
        QCOMPARE(postsNow(), before + 1);
        QVERIFY(std::any_of(g_logLines.cbegin(), g_logLines.cend(), [](const QString &l) { return l.contains("400") && l.contains("/plugin/v1/answers"); }));
        post("a2");
        QTRY_COMPARE(postsNow(), before + 2);
        QTRY_COMPARE(backend.hq()->pending(), 0);
        QCOMPARE(std::count_if(notices.cbegin(), notices.cend(), [](const QString &n) { return n.contains("400"); }), 1);  // one per state

        // 404 and 409: dropped.
        for (int s : {404, 409}) {
            status = s;
            body = "{}";
            before = postsNow();
            post("b");
            QTRY_COMPARE(postsNow(), before + 1);
            QTRY_COMPARE(backend.hq()->pending(), 0);
        }

        // 5xx and a reply that isn't JSON: offline, queued.
        statusFollows = true;
        status = 503;
        before = postsNow();
        post("c");
        QTRY_COMPARE(backend.hq()->state(), QString("offline"));
        QCOMPARE(backend.hq()->pending(), 1);
        status = 200;
        body = "not json";
        QTRY_VERIFY(postsNow() >= before + 2);  // retried on the tick, still refused as a server fault
        QCOMPARE(backend.hq()->state(), QString("offline"));
        QCOMPARE(backend.hq()->pending(), 1);
        body = R"({"ok":true})";
        statusFollows = false;
        QTRY_COMPARE(backend.hq()->pending(), 0);
        QTRY_COMPARE(backend.hq()->state(), QString("online"));

        // 429: posting pauses (here for 600 ms), the post is kept, then it goes.
        status = 429;
        before = postsNow();
        post("d");
        QTRY_COMPARE(postsNow(), before + 1);
        QTest::qWait(300);
        QCOMPARE(postsNow(), before + 1);  // paused: no retry on the ticks
        QCOMPARE(backend.hq()->pending(), 1);
        status = 200;
        QTRY_COMPARE(backend.hq()->pending(), 0);

        // 401 and 403: refused, paused until the user enables it again.
        for (int s : {401, 403}) {
            status = s;
            before = postsNow();
            post("e");
            QTRY_COMPARE(backend.hq()->state(), QString("refused"));
            QVERIFY(!backend.hq()->enabled());
            const int total = hq.requests.size();
            QTest::qWait(350);
            QCOMPARE(hq.requests.size(), total);  // no posting, no polling
            QCOMPARE(std::count_if(notices.cbegin(), notices.cend(), [](const QString &n) { return n.contains("refused"); }),
                     s == 401 ? 1 : 2);
            status = 200;
            backend.setHq(true, hq.url());  // the user turns it on again: the token is read again
            QTRY_COMPARE(backend.hq()->state(), QString("online"));
        }

        qInstallMessageHandler(g_previousHandler);
        // No secret anywhere: not in a log line, not in a notice, not in the settings, not in the state.
        for (const auto &l : g_logLines)
            QVERIFY(!l.contains(kHqSecret));
        for (const auto &n : notices)
            QVERIFY(!n.contains(kHqSecret));
        QVERIFY(!backend.hq()->lastError().contains(kHqSecret));
        for (const char *file : {"settings.json", "outbox.jsonl", "dashboard-drafts.json"}) {
            QFile f(dir.filePath(file));
            if (f.open(QIODevice::ReadOnly))
                QVERIFY(!f.readAll().contains(kHqSecret));
        }
        QVERIFY(!QString(QJsonDocument::fromVariant(backend.hq()->badge()).toJson()).contains(kHqSecret));
    }

    void hqRefusesBeforeAnyRequest()
    {
        QTemporaryDir dir;
        hqCards(dir.path());
        FakeHq hq;
        QVERIFY(hq.listen());
        QStringList notices;
        g_logLines.clear();
        g_previousHandler = qInstallMessageHandler(captureLog);
        auto attempt = [&](const QString &settingsUrl, const QString &tokenPath, const QString &expectState) {
            QTemporaryDir state;
            hqSettings(state.path(), settingsUrl);
            BackendConfig config{state.path(), "test-pane", "/bin/false", state.filePath("no.sock")};
            config.hqTokenFile = tokenPath;
            Backend backend(config);
            QStringList got;
            connect(&backend, &Backend::notice, this, [&](const QString &t) { got << t; });
            backend.start();
            QTest::qWait(100);
            QCOMPARE(backend.hq()->state(), expectState);
            QVERIFY(!backend.hq()->enabled());
            QVERIFY(!backend.hq()->lastError().isEmpty());
            QVERIFY(!backend.hq()->lastError().contains(kHqSecret));
            QCOMPARE(got.size(), 1);
            QVERIFY(!got[0].contains(kHqSecret));
            notices << got;
        };
        const QString good = hqTokenFile(dir.path());
        // The URL: only loopback.
        for (const QString &bad : {"http://example.com:7171", "https://127.0.0.1:7171", "http://127.0.0.1:1@example.com",
                                   "http://127.0.0.1", "http://127.0.0.1:7171/", "http://127.0.0.1:7171\n",
                                   "http://[::2]:7171", "http://127.0.0.1:99999", "http://localhost.evil.com:7171"})
            attempt(bad, good, "off");
        // The token file.
        const QString link = dir.filePath("link");
        QVERIFY(QFile::link(good, link));
        attempt(hq.url(), link, "refused");
        attempt(hq.url(), hqTokenFile(dir.path(), QByteArray("Authorization: Bearer ") + kHqSecret + "\n",
                                      QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther), "refused");
        attempt(hq.url(), hqTokenFile(dir.path(), QByteArray("Authorization: Bearer ") + kHqSecret + "\nsecond\n"), "refused");
        attempt(hq.url(), hqTokenFile(dir.path(), QByteArray(kHqSecret) + "\n"), "refused");
        attempt(hq.url(), hqTokenFile(dir.path(), QByteArray("Authorization: Bearer \n")), "refused");
        attempt(hq.url(), dir.filePath("missing"), "refused");
        attempt(hq.url(), dir.path(), "refused");  // not a regular file
        // Another owner (the rule itself: the uid is passed in).
        QByteArray header;
        QString why;
        QVERIFY(!HqClient::readTokenFile(hqTokenFile(dir.path()), ::geteuid() + 1, &header, &why));
        QVERIFY(why.contains("owned"));
        QVERIFY(HqClient::readTokenFile(hqTokenFile(dir.path()), ::geteuid(), &header, &why));
        QCOMPARE(header, QByteArray("Bearer ") + kHqSecret);
        QVERIFY(HqClient::readTokenFile(hqTokenFile(dir.path(), QByteArray("Authorization: Bearer abc"), QFile::ReadOwner), ::geteuid(), &header, &why));  // mode 400, no newline
        qInstallMessageHandler(g_previousHandler);

        QCOMPARE(hq.connections, 0);
        for (const auto &l : g_logLines)
            QVERIFY(!l.contains(kHqSecret));
    }

    void hqBadgeAmberOnAFailingFeedAndTurnsOff()
    {
        QTemporaryDir dir;
        hqCards(dir.path());
        FakeHq hq;
        hq.handler = [](const FakeHq::Request &) {
            return qMakePair(200, QByteArray(R"({"ok":true,"badge":{"online":true,"version":"2","review_waiting":0,)"
                                             R"("answers_waiting":0,"feeds_failing":["gitlab"],"feeds_warnings":["gitlab: token expires on 2027-01-01"]}})"));
        };
        QVERIFY(hq.listen());
        hqSettings(dir.path(), hq.url());
        BackendConfig config{dir.path(), "test-pane", "/bin/false", dir.filePath("no.sock")};
        config.hqTokenFile = hqTokenFile(dir.path());
        Backend backend(config);
        backend.start();
        QTRY_COMPARE(backend.hq()->state(), QString("online"));
        QCOMPARE(backend.hq()->badge().value("feeds_failing").toStringList(), QStringList{"gitlab"});
        QCOMPARE(backend.hq()->badge().value("feeds_warnings").toStringList().size(), 1);

        // Unticking: nothing more is sent, settings.json says so, the token is not in it.
        const int before = hq.requests.size();
        backend.setHq(false, hq.url());
        QCOMPARE(backend.hq()->state(), QString("off"));
        QVERIFY(backend.hq()->badge().isEmpty());
        QTest::qWait(300);
        QCOMPARE(hq.requests.size(), before);
        QFile f(dir.filePath("settings.json"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject saved = QJsonDocument::fromJson(f.readAll()).object();
        QCOMPARE(saved["hq"].toObject()["enabled"].toBool(), false);
        QVERIFY(!QJsonDocument(saved).toJson().contains(kHqSecret));
    }

    // ---- review 2026-12-22: M1, M4, M7 ----

    void hqMenuEntryOnlyShowsWhenConfigured()  // M1
    {
        QTemporaryDir plain;
        {
            Backend backend(BackendConfig{plain.path(), "test-pane", fakeHerdr(plain.path()), plain.filePath("no.sock")});
            backend.start();
            QCOMPARE(backend.property("hqAvailable").toBool(), false);
        }
        QTemporaryDir set;
        hqSettings(set.path(), "http://127.0.0.1:1", false);  // "hq" is in settings.json, still off
        Backend backend(BackendConfig{set.path(), "test-pane", fakeHerdr(set.path()), set.filePath("no.sock")});
        backend.start();
        QCOMPARE(backend.property("hqAvailable").toBool(), true);
        QCOMPARE(backend.hq()->state(), QString("off"));
    }

    void outboxRepairsAPartlyWrittenLineBeforeAppending()  // M4
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("outbox.jsonl");
        {
            Outbox first(path, fakeHerdr(dir.path()), "test-pane");
            first.load();
            OutboxEntry a;
            a.card = "gpu";
            a.message = "[dashboard] card=gpu action=one";
            QVERIFY(!first.enqueue(a).isEmpty());
        }
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Append));
        f.write("{\"id\":\"cut\",\"at\":\"2026-01");  // the disk filled up here: no newline
        f.close();

        Outbox second(path, fakeHerdr(dir.path()), "test-pane");
        QSignalSpy problems(&second, SIGNAL(problem(QString)));
        second.load();
        QCOMPARE(problems.size(), 1);  // the unreadable line is reported, not skipped silently
        OutboxEntry b;
        b.card = "gpu";
        b.message = "[dashboard] card=gpu action=two";
        QVERIFY(!second.enqueue(b).isEmpty());

        Outbox third(path, fakeHerdr(dir.path()), "test-pane");
        third.load();
        QStringList messages;
        for (const auto &e : third.entries())
            messages << e.message;
        QCOMPARE(messages, QStringList({"[dashboard] card=gpu action=one", "[dashboard] card=gpu action=two"}));
    }

    void aReusedQuestionIdIsNotAnsweredAlready()  // M7
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        const auto q1 = R"([{"id":"q1","text":"old?","kind":"single","options":[{"id":"y","label":"Y"}]}])";
        write(dir.filePath("cards/alpha.json"), card("alpha", "needs_you", "2026-01-01T10:00:00+01:00", q1));
        Backend backend(BackendConfig{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")});
        backend.start();
        backend.setDraft("alpha/q1#sel", "y");
        QVERIFY(backend.submitCard("alpha"));
        QVERIFY(!backend.questionState("alpha", "q1").isEmpty());  // sent, waiting for master
        QCOMPARE(backend.cards()->openTotal(), 0);

        // Master rewrites the card without it, then asks a new question under the same id.
        write(dir.filePath("cards/alpha.json"), card("alpha", "working", "2026-01-01T10:05:00+01:00", "[]"));
        QTRY_COMPARE(backend.cards()->card("alpha").value("state").toString(), QString("working"));
        write(dir.filePath("cards/alpha.json"),
              card("alpha", "needs_you", "2026-01-01T10:10:00+01:00",
                   R"([{"id":"q1","text":"new?","kind":"single","options":[{"id":"y","label":"Y"}]}])"));
        QTRY_COMPARE(backend.cards()->openTotal(), 1);
        QCOMPARE(backend.questionState("alpha", "q1"), QString());
        // The new question can be answered, and then it is answered again.
        backend.setDraft("alpha/q1#sel", "y");
        QVERIFY(backend.submitCard("alpha"));
        QVERIFY(!backend.questionState("alpha", "q1").isEmpty());
    }

    // ---- review 2026-12-22: M5, M6, L1, L3, L5, L6, L7, L8 ----

    void aCorruptClosedListIsKeptAndNotSavedOver()  // M5
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("closed.json");
        const QByteArray broken = "[{\"agent\":\"alpha\",\"session_id\":\"sid-1\"},{\"agent\":\"be";
        write(path, broken);
        Sessions sessions(path, "herdr", dir.path());
        QSignalSpy notices(&sessions, &Sessions::notice);
        sessions.load();
        QTRY_COMPARE(notices.size(), 1);
        QVERIFY(notices[0][0].toString().contains("closed.json"));
        QVERIFY(QFileInfo::exists(path + ".bad"));
        QVERIFY(!sessions.save());  // the list isn't known: closing must not write over it
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), broken);
    }

    void draftsSayWhenTheyCantBeReadOrSaved()  // M6
    {
        QTemporaryDir dir;
        write(dir.filePath("dashboard-drafts.json"), "{\"alpha/q1\": \"half typ");
        Backend backend(BackendConfig{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")});
        QSignalSpy notices(&backend, &Backend::notice);
        backend.start();
        QTRY_VERIFY(std::any_of(notices.cbegin(), notices.cend(),
                                [](const QList<QVariant> &n) { return n[0].toString().contains("drafts"); }));
        QVERIFY(QFileInfo::exists(dir.filePath("dashboard-drafts.json.bad")));

        // The file can't be written: said, not lost quietly.
        QFile::remove(dir.filePath("dashboard-drafts.json"));
        QVERIFY(QDir(dir.path()).mkdir("dashboard-drafts.json"));
        notices.clear();
        backend.setDraft("alpha/q1", "typed");
        QTRY_VERIFY(std::any_of(notices.cbegin(), notices.cend(),
                                [](const QList<QVariant> &n) { return n[0].toString().contains("draft"); }));
    }

    void locksStillExpireWhenTheFileTurnsBad()  // L1
    {
        QTemporaryDir dir;
        const QString f = dir.path() + "/locks.json";
        Locks locks(f);
        const QDateTime now = QDateTime::currentDateTime();
        write(f, QString(R"([{"id":"q","what":"quick","until":"%1"}])").arg(now.addMSecs(1500).toString(Qt::ISODateWithMs)).toUtf8());
        QTRY_COMPARE(locks.locks().size(), 1);
        write(f, "not json");
        QTRY_VERIFY(locks.error().contains("isn't valid JSON"));
        QTRY_VERIFY_WITH_TIMEOUT(locks.locks().first().toMap()["expired"].toBool(), 4000);
    }

    void herdrLinkKeepsTheRealErrorWhenItStopsASnapshot()  // L3
    {
        QTemporaryDir dir;
        const QString program = dir.filePath("herdr");
        write(program, "#!/bin/sh\nsleep 5\n");
        QFile::setPermissions(program, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        QLocalServer server;
        QVERIFY(server.listen(dir.filePath("herdr.sock")));
        HerdrLink link(dir.filePath("herdr.sock"), program);
        link.start();
        QTRY_VERIFY(server.hasPendingConnections());
        QLocalSocket *peer = server.nextPendingConnection();
        QTest::qWait(200);  // the snapshot's "pane list" is running
        peer->abort();
        QTRY_VERIFY(!link.error().isEmpty());
        const QString first = link.error();
        QTest::qWait(300);
        QCOMPARE(link.error(), first);
        QVERIFY(!link.error().contains("list failed"));
    }

    void anUnansweredAgentGetIsNotAnExit()  // L5
    {
        QTemporaryDir dir;
        Sessions sessions(dir.filePath("closed.json"), fakeSessionHerdr(dir.path()), dir.filePath("sessions"));
        sessions.setPollInterval(20);
        sessions.setExitTimeout(800);
        write(dir.filePath("stubborn"), "");  // Claude is still shutting down
        QSignalSpy closed(&sessions, &Sessions::closed);
        QSignalSpy closeFailed(&sessions, &Sessions::closeFailed);
        QVERIFY(sessions.close("alpha", {}));
        QTRY_VERIFY(callLines(dir.path()).contains("agent|prompt|alpha|/exit"));
        write(dir.filePath("getdown"), "");  // herdr stops answering "agent get" for a moment
        QTRY_VERIFY_WITH_TIMEOUT(closeFailed.size() == 1 || closed.size() == 1, 5000);
        QCOMPARE(closed.size(), 0);  // never taken for gone: the pane wasn't closed under it
        QVERIFY(!callLines(dir.path()).join('\n').contains("pane|close"));
    }

    void aDeletedCardDoesNotComeBackFromAnOldCopy()  // L6
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        const QString beta = dir.filePath("cards/beta.json");
        write(beta, card("beta", "needs_you", "2026-01-01T10:00:00+01:00",
                         R"([{"id":"q1","text":"old?","kind":"text","options":[]}])"));
        CardModel model(dir.filePath("cards"));
        QCOMPARE(model.rowCount(), 1);
        QFile::remove(beta);
        model.reload();
        QCOMPARE(model.rowCount(), 0);
        write(beta, "{ broken");
        model.reload();
        QCOMPARE(model.rowCount(), 0);  // not the old card and its old question
        QVERIFY(model.error().contains("beta.json"));
    }

    void aCardMustBeInItsAgentsFile()  // L7
    {
        QTemporaryDir dir;
        QDir(dir.path()).mkpath("cards");
        write(dir.filePath("cards/beta.json"), card("beta", "info", "2026-01-01T10:00:00+01:00"));
        write(dir.filePath("cards/copy.json"), card("beta", "needs_you", "2026-01-01T10:00:00+01:00"));
        CardModel model(dir.filePath("cards"));
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.data(model.index(0), CardModel::StateRole).toString(), QString("info"));
        QVERIFY(model.error().contains("copy.json"));
    }

    void aBadSetupRecordIsNotWrittenOver()  // L8
    {
        QTemporaryDir dir;
        const QString d = dir.path();
        write(d + "/share/master/.claude/skills/herdr-master/SKILL.md", "master v1\n");
        write(d + "/share/master/CLAUDE.md", "folder v1\n");
        Setup::Config config;
        config.shareDir = d + "/share";
        config.masterDir = d + "/master";
        config.recordFile = d + "/setup.json";
        config.version = "1";
        config.active = true;
        write(config.recordFile, "{ not json");
        Setup setup(config);
        setup.installFiles();
        QFile f(config.recordFile);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("{ not json"));
    }

    // ---- review 2026-12-22: M2, L4, L11, L13 ----

    void techAndScoutStayHiddenWithoutTheirScripts()  // M2 (a guard: a new machine has no team/ folder)
    {
        QTemporaryDir dir;
        BackendConfig config{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")};
        config.techwatchScript = dir.filePath("team/techwatch.py");
        config.researchScript = dir.filePath("team/techwatch-daily.py");
        config.scoutScript = dir.filePath("team/scout.py");
        config.scoutDailyScript = dir.filePath("team/scout-daily.py");
        config.scoutScanStoreMatches = true;
        Backend backend(config);
        backend.start();
        QVERIFY(!backend.tech()->available());
        QVERIFY(!backend.scout()->available());
    }

    void theStateFolderIsPrivate()  // L13
    {
        QTemporaryDir dir;
        const QString state = dir.filePath("state/herdr-master");
        QString why;
        QVERIFY(Startup::prepareStateDir(state, &why));
        QCOMPARE(QFileInfo(state).permissions() & (QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup
                                                  | QFile::ReadOther | QFile::WriteOther | QFile::ExeOther),
                 QFileDevice::Permissions());
        // An existing folder is made private too.
        QFile::setPermissions(state, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadOther | QFile::ExeOther);
        QVERIFY(Startup::prepareStateDir(state, &why));
        QVERIFY(!(QFileInfo(state).permissions() & QFile::ReadOther));
    }

    void onlyARunningAppIsTakenForOne()  // L4
    {
        QTemporaryDir dir;
        QString why;
        QLockFile first(dir.filePath("dashboard.lock"));
        QCOMPARE(Startup::takeLock(first, 100, &why), Startup::Lock::Taken);
        QLockFile second(dir.filePath("dashboard.lock"));
        QCOMPARE(Startup::takeLock(second, 100, &why), Startup::Lock::Running);
        // A folder where the lock can't be made: an error, not "already running".
        QLockFile nowhere(dir.filePath("missing/dir/dashboard.lock"));
        QCOMPARE(Startup::takeLock(nowhere, 100, &why), Startup::Lock::Failed);
        QVERIFY(!why.isEmpty());
    }

    void statusFilesNeverGoToSharedTmp()  // L11
    {
        const QByteArray saved = qgetenv("XDG_RUNTIME_DIR");
        qunsetenv("XDG_RUNTIME_DIR");
        const QString dir = Backend::openStatusDir();
        if (saved.isNull()) qunsetenv("XDG_RUNTIME_DIR"); else qputenv("XDG_RUNTIME_DIR", saved);
        QVERIFY2(!dir.startsWith("/tmp/") && !dir.startsWith(QDir::tempPath() + "/"), qPrintable(dir));
        QVERIFY(dir.endsWith("/herdr-master/open-status"));
    }

    // ---- review 2026-12-22: L10, L11 (float helper) ----

    void aBriefingCantLoadRemoteImages()  // L10
    {
        // Inline HTML is shown as text: nothing is fetched, and what follows a tag isn't dropped.
        const QString html = Links::markdownHtml("Done, see <img src=\"https://example.com/beacon.png\"> and <b>bold</b> end.", "#88c0d0");
        QVERIFY2(!html.contains("<img"), qPrintable(html));
        QVERIFY2(html.contains("end."), qPrintable(html));
    }

    void theFloatHelperNeverUsesSharedTmp()  // L11
    {
        QFile f(QStringLiteral(SRCDIR "/../bin/herdr-master-float"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray script = f.readAll();
        QVERIFY(!script.contains(":-/tmp"));
        QVERIFY(script.contains("XDG_CACHE_HOME"));
    }

    // ---- review 2026-12-22: M3 (privacy checks) and H2 (public identity) ----
    // The values below are built from pieces, so kit/publish's own scan of
    // this file doesn't stop on them.

    void privacyScanCatchesTailnetsAddressesTokensAndTheWholeRepo()  // M3
    {
        const QString script = QStringLiteral(SRCDIR "/../kit/privacy-scan");
        QTemporaryDir dir;
        write(dir.filePath("private.json"), R"({"words": ["zorblax"]})");
        auto reset = [&] {
            QDir(dir.filePath("pkg")).removeRecursively();
            QDir(dir.filePath("repo")).removeRecursively();
            for (int i = 0; i < 11; ++i)
                write(dir.filePath(QString("repo/src/View%1.qml").arg(i)), "Item { }\n");
            write(dir.filePath("repo/README.md"), "The docs' examples: box.tail1.ts.net, 100.64.0.10, /home/you.\n");
            write(dir.filePath("repo/kit/private.json"), R"({"words": ["zorblax"]})");  // the list itself is never scanned
            write(dir.filePath("pkg/usr/share/applications/herdr-master.desktop"), "Exec=herdr-master\n");
        };
        auto scan = [&] {
            QProcess p;
            p.start("bash", {script, dir.filePath("private.json"), dir.filePath("pkg"), dir.filePath("repo")});
            p.waitForFinished(30000);
            return std::make_pair(p.exitCode(), QString::fromUtf8(p.readAllStandardError()));
        };
        reset();
        auto [code, err] = scan();
        QVERIFY2(code == 0, qPrintable(err));
        const QList<QByteArray> leaks{
            QByteArray("laptop.tail") + "4b2c1d.ts.net",            // a real tailnet name
            QByteArray("ssh 192.") + "168.1.20",                      // a LAN address
            QByteArray("peer 100.") + "101.7.9",                      // a tailnet address
            QByteArray("token gl") + "pat-AbCdEfGhIjKlMn12",          // token shapes
            QByteArray("key sk-") + "ant-api03-abcdefgh",
            QByteArray("~/.claude/projects/-home-") + "alice-work",   // a home slug
        };
        for (const QByteArray &leak : leaks) {
            reset();
            write(dir.filePath("repo/src/View2.qml"), "Text { text: \"" + leak + "\" }\n");
            std::tie(code, err) = scan();
            QVERIFY2(code == 1, leak.constData());
        }
        // Outside src/: the README, the tests and the scripts are checked too.
        reset();
        write(dir.filePath("repo/README.md"), "Made by Zorblax.\n");
        std::tie(code, err) = scan();
        QVERIFY2(code == 1, qPrintable(err));
        reset();
        write(dir.filePath("repo/bin/helper"), QByteArray("#!/bin/sh\n# ") + "lap.tail" + "4b2c1d.ts.net\n");
        std::tie(code, err) = scan();
        QVERIFY2(code == 1, qPrintable(err));
        // A PNG with text chunks (a screenshot tool's comment, a path) is refused.
        reset();
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(Qt::white);
        QVERIFY(QDir().mkpath(dir.filePath("repo/docs")));
        QVERIFY(image.save(dir.filePath("repo/docs/clean.png")));
        std::tie(code, err) = scan();
        QVERIFY2(code == 0, qPrintable(err));
        image.setText("Comment", "taken on my laptop");
        QVERIFY(image.save(dir.filePath("repo/docs/shot.png")));
        std::tie(code, err) = scan();
        QVERIFY2(code == 1 && err.contains("shot.png"), qPrintable(err));
    }

    void publishCheckRefusesWhatWouldLeak()  // M3, H2
    {
        const QString check = QStringLiteral(SRCDIR "/../kit/publish-check");
        QVERIFY(QFileInfo(check).isExecutable());
        QTemporaryDir dir;
        const QString repo = dir.filePath("repo");
        write(dir.filePath("private.json"), R"({"words": ["zorblax"]})");
        auto git = [&](const QStringList &args, const QProcessEnvironment &env = QProcessEnvironment::systemEnvironment()) {
            QProcess p;
            p.setProcessEnvironment(env);
            p.setWorkingDirectory(repo);
            p.start("git", args);
            p.waitForFinished(10000);
            return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
        };
        auto identity = [](const QString &name, const QString &email) {
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("GIT_AUTHOR_NAME", name);
            env.insert("GIT_COMMITTER_NAME", name);
            env.insert("GIT_AUTHOR_EMAIL", email);
            env.insert("GIT_COMMITTER_EMAIL", email);
            return env;
        };
        const auto bot = identity("handle", "handle@users.noreply.github.com");
        auto commit = [&](const QString &file, const QByteArray &data) {
            write(repo + "/" + file, data);
            git({"add", "-A"});
            git({"commit", "-q", "-m", "x"}, bot);
        };
        auto run = [&](const QStringList &args) {
            QProcess p;
            p.start("bash", QStringList{check} + args);
            p.waitForFinished(30000);
            return std::make_pair(p.exitCode(), QString::fromUtf8(p.readAllStandardError()));
        };
        QDir().mkpath(repo);
        git({"init", "-q"});
        commit("README.md", "hello\n");
        auto [code, err] = run({"files", repo, dir.filePath("private.json")});
        QVERIFY2(code == 0, qPrintable(err));

        // A file name, not only file contents.
        commit("notes/zorblax-plan.md", "plain\n");
        std::tie(code, err) = run({"files", repo, dir.filePath("private.json")});
        QVERIFY2(code == 1 && err.contains("zorblax-plan.md"), qPrintable(err));
        git({"rm", "-q", "notes/zorblax-plan.md"});
        git({"commit", "-q", "-m", "x"}, bot);
        // A binary that isn't on kit/binary-allowlist.
        commit("docs/blob.bin", QByteArray("\0\1\2zz", 5));
        std::tie(code, err) = run({"files", repo, dir.filePath("private.json")});
        QVERIFY2(code == 1 && err.contains("docs/blob.bin"), qPrintable(err));
        commit("kit/binary-allowlist", "docs/blob.bin\n");
        std::tie(code, err) = run({"files", repo, dir.filePath("private.json")});
        QVERIFY2(code == 0, qPrintable(err));
        // A tailnet name in a text file.
        commit("docs/setup.md", QByteArray("ssh lap.tail") + "4b2c1d.ts.net\n");
        std::tie(code, err) = run({"files", repo, dir.filePath("private.json")});
        QVERIFY2(code == 1, qPrintable(err));
        git({"rm", "-q", "docs/setup.md"});
        git({"commit", "-q", "-m", "x"}, bot);

        // The identity on a public commit: the handle and its noreply address only.
        const QString good = git({"rev-parse", "HEAD"});
        std::tie(code, err) = run({"identity", repo, good, dir.filePath("private.json"), "handle"});
        QVERIFY2(code == 0, qPrintable(err));
        git({"commit", "-q", "--allow-empty", "-m", "y"}, identity("Zorblax Q", "zq@example.com"));
        std::tie(code, err) = run({"identity", repo, git({"rev-parse", "HEAD"}), dir.filePath("private.json"), "handle"});
        QVERIFY2(code == 1, qPrintable(err));
        git({"commit", "-q", "--allow-empty", "-m", "z"}, identity("handle", "someone@example.com"));
        std::tie(code, err) = run({"identity", repo, git({"rev-parse", "HEAD"}), dir.filePath("private.json"), "handle"});
        QVERIFY2(code == 1, qPrintable(err));
    }

    // ---- re-review of the fixes (silent-failure-hunter) ----

    void privacyScanAllowsTheDocsExamplesAndSkipsUntrackedFiles()
    {
        const QString script = QStringLiteral(SRCDIR "/../kit/privacy-scan");
        QTemporaryDir dir;
        const QString repo = dir.filePath("repo");
        write(dir.filePath("private.json"), R"({"words": ["zorblax"]})");
        for (int i = 0; i < 11; ++i)
            write(repo + QString("/src/View%1.qml").arg(i), "Item { }\n");
        // What the tests and scripts legitimately hold: example addresses and homes.
        write(repo + "/tests/t.cpp", QByteArray("me@") + "example.com /ho" + "me/user git@" + "github.com h@users.noreply.github.com\n");
        write(dir.filePath("pkg/usr/share/a.desktop"), "Exec=x\n");
        QProcess git;
        git.setWorkingDirectory(repo);
        git.start("git", {"init", "-q"});
        git.waitForFinished();
        git.start("git", {"add", "-A"});
        git.waitForFinished();
        write(repo + "/notes.md", "Zorblax was here\n");  // not tracked: not shipped, not scanned
        QProcess p;
        p.start("bash", {script, dir.filePath("private.json"), dir.filePath("pkg"), repo});
        p.waitForFinished(30000);
        QVERIFY2(p.exitCode() == 0, qPrintable(QString::fromUtf8(p.readAllStandardError())));
    }

    void publishCheckReadsNonAsciiNamesAndMessages()
    {
        const QString check = QStringLiteral(SRCDIR "/../kit/publish-check");
        QTemporaryDir dir;
        const QString repo = dir.filePath("repo");
        write(dir.filePath("private.json"), R"({"words": ["zorbl[aà]x"]})");
        write(repo + "/zorbl\xc3\xa0x.txt", "plain\n");
        QProcess git;
        git.setWorkingDirectory(repo);
        for (const QStringList &args : {QStringList{"init", "-q"}, {"add", "-A"},
                                        {"-c", "user.name=h", "-c", "user.email=h@example.com", "commit", "-q", "-m", "x"}}) {
            git.start("git", args);
            git.waitForFinished();
        }
        QProcess p;
        p.start("bash", {check, "files", repo, dir.filePath("private.json")});
        p.waitForFinished(30000);
        QVERIFY2(p.exitCode() == 1, qPrintable(QString::fromUtf8(p.readAllStandardError())));
        // The public commit message gets the full check, not only the words.
        auto message = [&](const QByteArray &text) {
            QProcess m;
            m.start("bash", {check, "message", dir.filePath("private.json")});
            m.write(text);
            m.closeWriteChannel();
            m.waitForFinished(30000);
            return m.exitCode();
        };
        QCOMPARE(message("Fix the outbox"), 0);
        QCOMPARE(message(QByteArray("Thanks to bob@") + "corp.io"), 1);
        QCOMPARE(message(QByteArray("Runs on lap.tail") + "4b2c1d.ts.net"), 1);
    }

    void draftsThatCantBeReadAreNotWrittenOver()
    {
        QTemporaryDir dir;
        const QString drafts = dir.filePath("dashboard-drafts.json");
        write(drafts, "{\"alpha/q1\": \"keep me\"}");
        QFile::setPermissions(drafts, QFileDevice::Permissions());  // exists, can't be opened
        Backend backend(BackendConfig{dir.path(), "test-pane", fakeHerdr(dir.path()), dir.filePath("no.sock")});
        QSignalSpy notices(&backend, &Backend::notice);
        backend.start();
        QTRY_VERIFY(!notices.isEmpty());
        backend.setDraft("alpha/q1", "new");
        backend.saveDrafts();
        QFile::setPermissions(drafts, QFile::ReadOwner | QFile::WriteOwner);
        QFile f(drafts);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("{\"alpha/q1\": \"keep me\"}"));
    }

    void pngMetaOnlyAllowsPictureChunks()
    {
        QTemporaryDir dir;
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(Qt::white);
        QVERIFY(image.save(dir.filePath("a.png")));
        auto run = [&](const QString &file) {
            QProcess p;
            p.start(QStringLiteral(SRCDIR "/../kit/png-meta"), {file});
            p.waitForFinished(10000);
            return p.exitCode();
        };
        QCOMPARE(run(dir.filePath("a.png")), 0);
        QFile f(dir.filePath("a.png"));
        QVERIFY(f.open(QIODevice::Append));
        f.write("hidden after the end");
        f.close();
        QCOMPARE(run(dir.filePath("a.png")), 1);
    }
};

QTEST_MAIN(HerdrMasterTests)
#include "herdr-master_tests.moc"
