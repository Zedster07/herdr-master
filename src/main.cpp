// herdr-master — one card per herdr agent, with master's briefing and the
// questions master is waiting on, answered back to master.

#include <QCommandLineParser>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QGuiApplication>
#include <QIcon>
#include <QLockFile>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QStandardPaths>
#include <QUrl>
#include <cstdio>

#include "backend.h"
#include "startup.h"
#include "theme.h"
#include "translator.h"

static QString setting(const QCommandLineParser &parser, const QString &option, const char *env,
                       const QString &fallback) {
    if (!option.isEmpty() && parser.isSet(option))
        return parser.value(option);
    if (!qEnvironmentVariableIsEmpty(env))
        return qEnvironmentVariable(env);
    return fallback;
}

int main(int argc, char *argv[]) {
    // Claude Code's status line (v0.20): `herdr-master --statusline <state
    // dir>` gets the session's JSON on stdin, records the weekly figure and
    // prints the user's own status line. No window, no display: it runs on
    // every redraw of every session, so it starts nothing else.
    if (argc == 3 && qstrcmp(argv[1], "--statusline") == 0) {
        QCoreApplication core(argc, argv);
        QFile in;
        if (!in.open(stdin, QIODevice::ReadOnly))
            return 1;
        const QByteArray out = Weekly::record(in.readAll(), QString::fromLocal8Bit(argv[2]), QDateTime::currentSecsSinceEpoch());
        fwrite(out.constData(), 1, out.size(), stdout);
        return 0;
    }
    QGuiApplication app(argc, argv);
    app.setApplicationName("herdr-master");
    app.setApplicationVersion("0.26.0");

    // Matches the window to herdr-master.desktop, so the compositor (Wayland
    // app_id) and the launcher pick up the installed icon.
    app.setDesktopFileName("herdr-master");
    app.setWindowIcon(QIcon::fromTheme("herdr-master"));

    QCommandLineParser parser;
    parser.setApplicationDescription("Herdr Master: answer master's questions about every agent.");
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addOption({"target", "Agent that receives every message (default master; env HERDR_MASTER_TARGET).", "agent"});
    parser.addOption({"state", "State folder with cards/ and outbox.jsonl (env HERDR_MASTER_STATE).", "dir"});
    // Started by "Relaunch" (a newer build): the old window is still closing.
    parser.addOption({"relaunched", "Wait for the window being replaced to close."});
    // Loads the whole window offscreen with a throwaway state folder and
    // exits: 0 if it loaded. Run before a build replaces the running one.
    parser.addOption({"self-test", "Load the window with a throwaway state folder and exit (0: it works)."});
    // First-run setup (v0.12) happens by itself for a new user; this turns
    // it on for an install that existed before.
    parser.addOption({"setup", "Set up this user like a new one: skills, master's folder, a first master if there is none."});
    parser.process(app);

    BackendConfig config;
    config.stateDir = setting(parser, "state", "HERDR_MASTER_STATE", QDir::homePath() + "/.local/state/herdr-master");
    config.target = setting(parser, "target", "HERDR_MASTER_TARGET", "master");
    config.program = setting(parser, {}, "HERDR_BIN", "herdr");
    // Starts herdr-server.service; tests point it elsewhere, since
    // systemctl --user reaches the real session whatever HOME is.
    config.systemctl = setting(parser, {}, "HERDR_MASTER_SYSTEMCTL", "systemctl");
    config.wlPaste = setting(parser, {}, "HERDR_MASTER_WL_PASTE", "wl-paste");
    config.replyAgent = qEnvironmentVariable("HERDR_MASTER_REPLY_AGENT", "master");
    // Off with HERDR_MASTER_RESUME_MASTER=0 (and in tests and the harness).
    config.resumeMaster = qEnvironmentVariable("HERDR_MASTER_RESUME_MASTER", "1") != "0";
    config.claudeSessions = setting(parser, {}, "HERDR_MASTER_CLAUDE_SESSIONS", QDir::homePath() + "/.claude/sessions");
    config.claudeProjects = setting(parser, {}, "HERDR_MASTER_CLAUDE_PROJECTS", QDir::homePath() + "/.claude/projects");
    // Updates (v0.21): the public repo's latest release, asked without an
    // account. HERDR_MASTER_RELEASES_API="" turns the checks off.
    config.releasesApi = qEnvironmentVariableIsSet("HERDR_MASTER_RELEASES_API")
                             ? qEnvironmentVariable("HERDR_MASTER_RELEASES_API")
                             : QString("https://api.github.com/repos/Zedster07/herdr-master/releases/latest");
    config.releasesDownloads = setting(parser, {}, "HERDR_MASTER_RELEASES_DOWNLOADS",
                                       "https://github.com/Zedster07/herdr-master/releases/download/");
    config.terminal = setting(parser, {}, "HERDR_MASTER_TERMINAL", "xdg-terminal-exec");
    config.claudeSettings = setting(parser, {}, "HERDR_MASTER_CLAUDE_SETTINGS", QDir::homePath() + "/.claude/settings.json");
    config.herdrSession = setting(parser, {}, "HERDR_MASTER_HERDR_SESSION", QDir::homePath() + "/.config/herdr/session.json");
    config.opener = setting(parser, {}, "HERDR_MASTER_OPENER", "xdg-open");
    config.openers = setting(parser, {}, "HERDR_MASTER_OPENERS", QDir::homePath() + "/.config/herdr-master/openers.json");
    config.socketPath = setting(parser, {}, "HERDR_SOCKET_PATH", QDir::homePath() + "/.config/herdr/herdr.sock");
    // Desktop notifications (off with HERDR_MASTER_NOTIFY=0).
    DBusNotifySink notifySink;
    if (qEnvironmentVariable("HERDR_MASTER_NOTIFY", "1") != "0")
        config.notifySink = &notifySink;
    // The user-level install (bin/install-user) and whether it's newer.
    const QString dataHome = qEnvironmentVariable("XDG_DATA_HOME", QDir::homePath() + "/.local/share");
    config.userBinary = setting(parser, {}, "HERDR_MASTER_USER_BINARY", QDir::homePath() + "/.local/bin/herdr-master");
    config.buildInfo = dataHome + "/herdr-master/build.json";
    config.running = QCoreApplication::applicationFilePath();
    // Phone access (v0.10): tailscale and qrencode can be faked in tests.
    config.tailscale = setting(parser, {}, "HERDR_MASTER_TAILSCALE", "tailscale");
    config.qrencode = setting(parser, {}, "HERDR_MASTER_QRENCODE", "qrencode");
    // Stories (v0.11): off until a folder is picked in the app (kept in
    // settings.json), unless HERDR_MASTER_STORIES names one.
    const QString settingsFile = setting(parser, {}, "HERDR_MASTER_SETTINGS",
                                         QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
                                             + "/herdr-master/settings.json");
    if (!qEnvironmentVariableIsEmpty("HERDR_MASTER_STORIES")) {
        config.storiesDir = qEnvironmentVariable("HERDR_MASTER_STORIES");
    } else {
        config.storiesSettings = settingsFile;
        config.storiesDir = Stories::savedFolder(settingsFile);
    }
    config.python = setting(parser, {}, "HERDR_MASTER_PYTHON", "python3");
    // The team (v0.13): team.json, from settings.json ("teamFile") or the
    // default ~/herdr-master/team/team.json; HERDR_MASTER_TEAM overrides
    // (empty: none). Absent, the app shows no Team view and no titles.
    if (qEnvironmentVariableIsSet("HERDR_MASTER_TEAM")) {
        config.teamFile = qEnvironmentVariable("HERDR_MASTER_TEAM");
        config.teamConfigured = !config.teamFile.isEmpty();
    } else {
        config.teamFile = Team::savedFile(settingsFile, &config.teamConfigured);
    }
    // Projects (v0.23): ~/herdr-master/projects; HERDR_MASTER_PROJECTS
    // overrides (empty: none).
    config.projectsDir = qEnvironmentVariableIsSet("HERDR_MASTER_PROJECTS")
                             ? qEnvironmentVariable("HERDR_MASTER_PROJECTS")
                             : QDir::homePath() + "/herdr-master/projects";
    // Tech watch (v0.14): master's techwatch.py; HERDR_MASTER_TECHWATCH
    // overrides (empty: none). Without it and without requests, no Tech view.
    config.techwatchScript = qEnvironmentVariableIsSet("HERDR_MASTER_TECHWATCH")
                                 ? qEnvironmentVariable("HERDR_MASTER_TECHWATCH")
                                 : QDir::homePath() + "/herdr-master/team/techwatch.py";
    // The script writes to the default state folder only: with another
    // (--state, HERDR_MASTER_STATE), decisions are off unless a script was
    // named for it.
    config.researchScript = qEnvironmentVariableIsSet("HERDR_MASTER_TECHWATCH_DAILY")
                                ? qEnvironmentVariable("HERDR_MASTER_TECHWATCH_DAILY")
                                : QDir::homePath() + "/herdr-master/team/techwatch-daily.py";
    config.techwatchStoreMatches = qEnvironmentVariableIsSet("HERDR_MASTER_TECHWATCH")
                                   || QDir(config.stateDir) == QDir(QDir::homePath() + "/.local/state/herdr-master");
    config.researchStoreMatches = qEnvironmentVariableIsSet("HERDR_MASTER_TECHWATCH_DAILY")
                                  || QDir(config.stateDir) == QDir(QDir::homePath() + "/.local/state/herdr-master");
    // Scout (v0.15): master's scout.py and scout-daily.py; HERDR_MASTER_SCOUT
    // and HERDR_MASTER_SCOUT_DAILY override (empty: none). scout.py is told
    // the folder (SCOUT_STATE); scout-daily.py only knows the default one.
    config.scoutScript = qEnvironmentVariableIsSet("HERDR_MASTER_SCOUT")
                             ? qEnvironmentVariable("HERDR_MASTER_SCOUT")
                             : QDir::homePath() + "/herdr-master/team/scout.py";
    config.scoutDailyScript = qEnvironmentVariableIsSet("HERDR_MASTER_SCOUT_DAILY")
                                  ? qEnvironmentVariable("HERDR_MASTER_SCOUT_DAILY")
                                  : QDir::homePath() + "/herdr-master/team/scout-daily.py";
    config.scoutScanStoreMatches = qEnvironmentVariableIsSet("HERDR_MASTER_SCOUT_DAILY")
                                   || QDir(config.stateDir) == QDir(QDir::homePath() + "/.local/state/herdr-master");
    config.phonePort = qEnvironmentVariableIntValue("HERDR_MASTER_PHONE_PORT") > 0
                           ? qEnvironmentVariableIntValue("HERDR_MASTER_PHONE_PORT") : 47615;

    // First-run setup (v0.12): a user without a state folder yet is new.
    const QString setupRecord = dataHome + "/herdr-master/setup.json";
    // Only at the default state folder: a run with --state or
    // HERDR_MASTER_STATE (tests, trying things) never sets up the real HOME.
    const QString defaultState = QDir::homePath() + "/.local/state/herdr-master";
    const bool newUser = config.stateDir == defaultState && !QFileInfo::exists(config.stateDir);
    config.setup.shareDir = setting(parser, {}, "HERDR_MASTER_SHARE", "/usr/share/herdr-master");
    config.setup.masterDir = setting(parser, {}, "HERDR_MASTER_MASTER_DIR", dataHome + "/herdr-master/master");
    config.setup.recordFile = setupRecord;
    config.setup.claude = setting(parser, {}, "HERDR_MASTER_CLAUDE", "claude");
    config.setup.claudeConfig = qEnvironmentVariableIsEmpty("CLAUDE_CONFIG_DIR")
                                    ? QDir::homePath() + "/.claude.json"
                                    : qEnvironmentVariable("CLAUDE_CONFIG_DIR") + "/.claude.json";
    config.setup.claudeSettings = qEnvironmentVariableIsEmpty("CLAUDE_CONFIG_DIR")
                                      ? QDir::homePath() + "/.claude/settings.json"
                                      : qEnvironmentVariable("CLAUDE_CONFIG_DIR") + "/settings.json";
    config.setup.version = app.applicationVersion();
    if (!qEnvironmentVariableIsEmpty("HERDR_MASTER_TERMINAL"))
        config.setup.terminal = qEnvironmentVariable("HERDR_MASTER_TERMINAL").split(' ', Qt::SkipEmptyParts);
    else if (!QStandardPaths::findExecutable("uwsm-app").isEmpty())
        config.setup.terminal = {"uwsm-app", "--", "xdg-terminal-exec", "-e"};
    else
        config.setup.terminal = {"xdg-terminal-exec", "-e"};
    config.freshPrompt = "You are the herdr master on this computer. Load the herdr-master skill and follow it: "
                         "name yourself master if needed, start the watcher, then brief me on every agent.";

    const bool selfTest = parser.isSet("self-test");
    QTemporaryDir scratch;
    if (selfTest) {
        // Nothing real is read, written or talked to.
        config.stateDir = scratch.path();
        config.program = "/bin/false";
        config.socketPath = scratch.path() + "/no.sock";
        config.notifySink = nullptr;
        config.resumeMaster = false;
        config.userBinary.clear();
        config.claudeSessions = config.claudeProjects = scratch.path();
        config.herdrSession = scratch.path() + "/none.json";
        config.openers.clear();  // never writes the user's openers.json
        config.projectsDir.clear();
        config.releasesApi.clear();  // no update check
        config.claudeSettings.clear();
        config.tailscale = "/bin/false";
        config.storiesDir = scratch.path() + "/stories";  // never the real folder
        config.storiesSettings.clear();
        config.techwatchScript.clear();  // and the store is under the scratch state folder
        config.researchScript.clear();   // a self-test never prompts anyone
        config.scoutScript.clear();
        config.scoutDailyScript.clear();
    }
    // Remembered from the first launch on (setup.json), so later launches
    // keep the skills up to date; never turned on in a self-test.
    if (!selfTest && (newUser || parser.isSet("setup") || QFileInfo::exists(setupRecord))) {
        QString why;
        config.setup.active = true;
        // Set up now anyway, and say in the window why it won't be next time.
        if (!Setup::markActive(setupRecord, &why))
            config.setup.recordError = QString("%1 can't be written (%2), so this setup won't be remembered "
                                               "next time: run herdr-master --setup once it can.").arg(setupRecord, why);
    }
    // herdr and claude are optional in the package: a user who installed
    // them another way (their own installer, cargo, mise, npm) keeps theirs,
    // and the app uses that copy, wherever their shell would find it.
    if (!selfTest) {
        QStringList unknown;
        if (qEnvironmentVariableIsEmpty("HERDR_BIN")) {
            const QString found = Setup::findTool("herdr", QDir::homePath());
            if (found.isEmpty())
                unknown << "herdr";
            else
                config.program = found;
        }
        if (qEnvironmentVariableIsEmpty("HERDR_MASTER_CLAUDE")) {
            const QString found = Setup::findTool("claude", QDir::homePath());
            if (found.isEmpty())
                unknown << "claude";
            else
                config.setup.claude = found;
        }
        // Only the login shell's rc files know: ask it once (setup only).
        if (config.setup.active && !unknown.isEmpty()) {
            const auto found = Setup::shellLookup(unknown);
            if (found.contains(QString()))  // the shell was too slow: say so in the window
                config.setup.recordError = config.setup.recordError.isEmpty()
                                               ? found[QString()] : config.setup.recordError + " " + found[QString()];
            if (found.contains("herdr"))
                config.program = found["herdr"];
            if (found.contains("claude"))
                config.setup.claude = found["claude"];
        }
    }
    config.setup.herdr = config.program;
    // A relaunch that goes wrong has no terminal to say so: tell the desktop.
    const bool relaunched = parser.isSet("relaunched");
    auto relaunchFailed = [&](const QString &why) {
        QProcess::startDetached("notify-send", {"-a", "Herdr Master", "Herdr Master didn't restart",
                                                why + "\nStart it again from the launcher."});
        QFile log(config.stateDir + "/relaunch.log");
        if (log.open(QIODevice::Append))
            log.write((QDateTime::currentDateTime().toString(Qt::ISODate) + " " + why + "\n").toUtf8());
    };

    // Two windows would both replay the outbox and send everything twice, so
    // a second launch brings the first one forward instead.
    // The state folder holds settings, the outbox and attachments: private.
    QString stateWhy;
    if (!Startup::prepareStateDir(config.stateDir, &stateWhy)) {
        // Started from the launcher, stderr is seen by nobody: say it on screen.
        fprintf(stderr, "herdr-master: %s\n", qPrintable(stateWhy));
        QProcess::startDetached("notify-send", {"-a", "Herdr Master", "-u", "critical", "Herdr Master's state folder",
                                                stateWhy + "\nYour answers and settings may be readable by other users."});
    }
    QLockFile lock(config.stateDir + "/dashboard.lock");
    lock.setStaleLockTime(0);
    QString lockWhy;
    const Startup::Lock taken = selfTest ? Startup::Lock::Taken
                                         : Startup::takeLock(lock, relaunched ? 30000 : 100, &lockWhy);
    if (taken == Startup::Lock::Failed) {
        // Not another window: say why, rather than focus one that isn't there.
        const QString why = QString("Herdr Master can't start: %1.").arg(lockWhy);
        fprintf(stderr, "%s\n", qPrintable(why));
        QProcess::startDetached("notify-send", {"-a", "Herdr Master", "-u", "critical", "Herdr Master can't start", lockWhy});
        if (relaunched)
            relaunchFailed(why);
        return 1;
    }
    if (taken == Startup::Lock::Running) {
        if (relaunched) {
            relaunchFailed(QString("The old window didn't close within 30 s (lock %1).").arg(lock.fileName()));
            return 1;
        }
        fprintf(stderr, "herdr-master is already running for %s\n", qPrintable(config.stateDir));
        // Omarchy's helper speaks both the Lua and the classic dispatcher.
        if (QProcess::execute("omarchy-hyprland-focus-app", {"^herdr-master$"}) != 0)
            QProcess::execute("hyprctl", {"dispatch", "focuswindow", "class:herdr-master"});
        return 0;
    }

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    Backend backend(config);
    QObject::connect(&app, &QGuiApplication::aboutToQuit, &backend, &Backend::saveDrafts);

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty()) {
        if (relaunched)
            relaunchFailed("The new build's window failed to load.");
        return 1;
    }
    if (selfTest)
        return 0;

    backend.start();
    return app.exec();
}
