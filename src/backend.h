#pragma once

#include <QObject>
#include <QSet>
#include <QDir>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

#include "cardmodel.h"
#include "sectionmodel.h"
#include "links.h"
#include "opener.h"
#include "labels.h"
#include "masterreply.h"
#include "masterkeeper.h"
#include "herdrlink.h"
#include "outbox.h"
#include "sessions.h"
#include "workspaces.h"
#include "background.h"
#include "notifier.h"
#include "locks.h"
#include "updater.h"
#include "agentscreens.h"
#include "costs.h"
#include "weekly.h"
#include <QCoreApplication>
#include <QStandardPaths>
#include "releases.h"
#include "away.h"
#include "phone.h"
#include "stories.h"
#include "techwatch.h"
#include "researchrun.h"
#include "scout.h"
#include "projects.h"
#include "team.h"
#include "setup.h"
#include "decisions.h"
#include "activelinks.h"
#include "hqclient.h"

struct BackendConfig {
    QString stateDir;    // ~/.local/state/herdr-master
    QString target;      // the agent every message goes to: master
    QString program;     // the herdr binary
    QString socketPath;  // herdr's socket
    QString wlPaste = "wl-paste";  // clipboard fallback on Wayland
    QString claudeSessions;        // ~/.claude/sessions
    QString claudeProjects;        // ~/.claude/projects
    QString claudeSettings;        // ~/.claude/settings.json ("": the weekly switch is off for good)
    // Published releases (v0.21): GitHub's latest-release API ("": no
    // checks, as in tests), where assets must come from, and the terminal
    // the installer runs in.
    QString releasesApi;
    QString releasesDownloads;
    QString terminal = "xdg-terminal-exec";
    QString version;               // this build's version ("": the app's)
    QString herdrSession;          // ~/.config/herdr/session.json
    QString opener = "xdg-open";   // opens links on cards (only on a click)
    QString openers;               // ~/.config/herdr-master/openers.json ("": none)
    // HQ plugin: the token file ("": ~/.config/herdr-master/hq-token).
    QString hqTokenFile;
    QString replyAgent = "master"; // whose last reply is shown under the message box
    bool resumeMaster = false;     // bring master back when herdr has none (the app turns it on)
    QString systemctl = "systemctl";  // starts herdr-server.service
    // Desktop notifications go here (null: none, as in the tests by default).
    NotifySink *notifySink = nullptr;
    // A user-level build (v0.8): bin/install-user's binary and build.json,
    // and the executable running now ("" anywhere: never offered).
    QString userBinary;
    QString buildInfo;
    QString running;
    // Phone access over Tailscale (v0.10).
    QString tailscale = "tailscale";
    QString qrencode = "qrencode";
    int phonePort = 47615;       // 127.0.0.1 only
    int phoneHttpsPort = 8443;   // tailscale serve
    // Stories (v0.11): the speckit stories folder ("" : none), and the
    // python that runs its stories.py reindex.
    QString storiesDir;
    QString python = "python3";
    QString storiesSettings;  // ~/.config/herdr-master/settings.json: the folder picked in the app
    // The team (v0.13): team.json ("": none). Without it, no Team view.
    QString projectsDir;  // one folder per project ("": none)
    QString teamFile;
    bool teamConfigured = false;  // named by the user: its absence is said
    // Tech watch (v0.14): master's techwatch.py ("": none). Its requests
    // are read from <stateDir>/techwatch/requests, where it keeps them.
    QString techwatchScript;
    bool techwatchStoreMatches = true;  // see TechWatch::Config::storeMatches
    // Research runs (v0.14.1): master's techwatch-daily.py ("": none).
    QString researchScript;
    bool researchStoreMatches = true;  // the same, for techwatch-daily.py
    double researchMaxHours = -1;  // < 0: the script's own limit (tests pass 0)
    // Scout (v0.15): master's scout.py and scout-daily.py ("": none). The
    // opportunities are read from <stateDir>/scout.
    QString scoutScript;
    QString scoutDailyScript;
    bool scoutScanStoreMatches = true;  // scout-daily.py only knows the default folder
    double scoutMaxHours = -1;
    // First-run setup for a new user (v0.12); inactive by default.
    Setup::Config setup;
    // The prompt a brand-new master starts with (first run only).
    QString freshPrompt;
    // Decisions and active links (v0.18): reminder settings and snoozes live
    // in <stateDir>/reminders, the link registry in <stateDir>/links.json.
    QString ss = "ss";
};

// Glue between the cards, the outbox and herdr, exposed to QML as `backend`.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(CardModel *cards READ cards CONSTANT)
    Q_PROPERTY(SectionModel *needsCards READ needsCards CONSTANT)
    Q_PROPERTY(int linksRevision READ linksRevision NOTIFY linksChanged)
    Q_PROPERTY(int labelsRevision READ labelsRevision NOTIFY labelsChanged)
    Q_PROPERTY(MasterReply *reply READ reply CONSTANT)
    Q_PROPERTY(MasterKeeper *keeper READ keeper CONSTANT)
    Q_PROPERTY(Setup *setup READ setup CONSTANT)
    Q_PROPERTY(bool serverStarting READ serverStarting NOTIFY herdrChanged)
    Q_PROPERTY(bool serverDown READ serverDown NOTIFY herdrChanged)
    Q_PROPERTY(SectionModel *runningCards READ runningCards CONSTANT)
    Q_PROPERTY(SectionModel *backgroundCards READ backgroundCards CONSTANT)
    Q_PROPERTY(SectionModel *idleCards READ idleCards CONSTANT)
    Q_PROPERTY(QString target READ target CONSTANT)
    Q_PROPERTY(bool testTarget READ testTarget CONSTANT)
    Q_PROPERTY(QString stateDir READ stateDir CONSTANT)
    Q_PROPERTY(QString masterStatus READ masterStatus NOTIFY herdrChanged)
    Q_PROPERTY(QString ownMasterStatus READ ownMasterStatus NOTIFY herdrChanged)
    Q_PROPERTY(bool herdrAvailable READ herdrAvailable NOTIFY herdrChanged)
    Q_PROPERTY(QString herdrError READ herdrError NOTIFY herdrChanged)
    Q_PROPERTY(int revision READ revision NOTIFY outboxChanged)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY outboxChanged)
    Q_PROPERTY(bool sending READ sending NOTIFY outboxChanged)
    Q_PROPERTY(QString deliveryError READ deliveryError NOTIFY outboxChanged)
    Q_PROPERTY(QString deliveryTarget READ deliveryTarget NOTIFY outboxChanged)
    Q_PROPERTY(QString appendError READ appendError NOTIFY outboxChanged)
    Q_PROPERTY(QVariantList pendingMessages READ pendingMessages NOTIFY outboxChanged)
    Q_PROPERTY(int draftRevision READ draftRevision NOTIFY draftsChanged)
    Q_PROPERTY(QVariantList closedSessions READ closedSessions NOTIFY sessionsChanged)
    Q_PROPERTY(int sessionsRevision READ sessionsRevision NOTIFY sessionsChanged)
    Q_PROPERTY(QVariantList dismissedCards READ dismissedCards NOTIFY sessionsChanged)
    Q_PROPERTY(QVariantList idleWorkspaces READ idleWorkspaces NOTIFY workspacesChanged)
    Q_PROPERTY(int workspacesRevision READ workspacesRevision NOTIFY workspacesChanged)
    Q_PROPERTY(QString homePath READ homePath CONSTANT)
    Q_PROPERTY(Updater *updater READ updater CONSTANT)
    Q_PROPERTY(Locks *locks READ locks CONSTANT)
    Q_PROPERTY(AgentScreens *screens READ screens CONSTANT)
    Q_PROPERTY(Costs *costs READ costs CONSTANT)
    Q_PROPERTY(Weekly *weekly READ weekly CONSTANT)
    Q_PROPERTY(Releases *releases READ releases CONSTANT)
    Q_PROPERTY(Away *away READ away CONSTANT)
    Q_PROPERTY(Phone *phone READ phone CONSTANT)
    Q_PROPERTY(Stories *stories READ stories CONSTANT)
    Q_PROPERTY(TechWatch *tech READ tech CONSTANT)
    Q_PROPERTY(ResearchRun *research READ research CONSTANT)
    Q_PROPERTY(Scout *scout READ scout CONSTANT)
    Q_PROPERTY(Team *team READ team CONSTANT)
    Q_PROPERTY(Projects *projects READ projects CONSTANT)
    // {working, blocked, idle}: herdr's agents beside master.
    // The project whose board is shown ("" without projects), the master
    // that gets what you type there, and a number that changes with herdr's agents.
    Q_PROPERTY(QString shownProject READ shownProject NOTIFY shownProjectChanged)
    Q_PROPERTY(QString shownTarget READ shownTarget NOTIFY shownProjectChanged)
    Q_PROPERTY(int liveRevision READ liveRevision NOTIFY herdrChanged)
    Q_PROPERTY(HqClient *hq READ hq CONSTANT)
    // The HQ plugin's menu entry shows only for someone who opted in: "hq" is
    // in settings.json (hand-written, or saved after turning it on).
    Q_PROPERTY(bool hqAvailable READ hqAvailable NOTIFY settingsChanged)
    Q_PROPERTY(Decisions *decisions READ decisions CONSTANT)
    Q_PROPERTY(ActiveLinks *activeLinks READ activeLinks CONSTANT)
    Q_PROPERTY(bool notifications READ notifications WRITE setNotifications NOTIFY settingsChanged)
    Q_PROPERTY(bool notificationsAvailable READ notificationsAvailable CONSTANT)
    Q_PROPERTY(bool windowActive READ windowActive WRITE setWindowActive NOTIFY windowActiveChanged)

public:
    explicit Backend(const BackendConfig &config, QObject *parent = nullptr);
    ~Backend() override;

    // Loads the outbox (replaying anything undelivered) and connects to herdr.
    void start();

    CardModel *cards() { return &m_cards; }
    SectionModel *needsCards() { return &m_needs; }
    SectionModel *runningCards() { return &m_running; }
    SectionModel *backgroundCards() { return &m_backgroundRow; }
    SectionModel *idleCards() { return &m_idle; }
    QString target() const { return m_config.target; }
    bool testTarget() const { return m_config.target != "master"; }
    QString stateDir() const { return m_config.stateDir; }
    QString masterStatus() const;
    // The app's own master, whatever board is shown.
    QString ownMasterStatus() const;
    bool herdrAvailable() const { return m_herdr.available(); }
    QString herdrError() const { return m_herdr.error(); }
    int revision() const { return m_revision; }
    int pendingCount() const { return m_outbox.pendingCount(); }
    bool sending() const { return m_outbox.sending(); }
    QString deliveryError() const { return m_outbox.lastError(); }
    QString appendError() const { return m_outbox.appendError(); }
    QVariantList pendingMessages() const;
    Outbox *outbox() { return &m_outbox; }

    // "pending", "sent" or "" (unanswered, or reopened to answer again).
    Q_INVOKABLE QString questionState(const QString &card, const QString &question) const;
    Q_INVOKABLE QString answerSummary(const QString &card, const QString &question) const;
    // {answer: [option ids], text: note} of the latest answer, or {}.
    Q_INVOKABLE QVariantMap lastAnswer(const QString &card, const QString &question) const;
    Q_INVOKABLE void reopen(const QString &card, const QString &question);

    // Each returns false (and leaves the input alone) when nothing was queued.
    // Sends every question of the card that has a draft (a pick, a note or
    // an image) as one batch (section 5.1) and clears those drafts.
    Q_INVOKABLE bool submitCard(const QString &card);
    // Questions of the card with something drafted and not already sent.
    Q_INVOKABLE int draftedCount(const QString &card) const;
    Q_INVOKABLE bool runAction(const QString &card, const QString &action);
    // The general box: its text plus the images drafted under "general".
    Q_INVOKABLE bool sendGeneral(const QString &text);
    // A new task for one agent, from the box on its card (draft key task/<agent>).
    Q_INVOKABLE bool sendTask(const QString &card, const QString &text);
    // Links (PROTOCOL.md 10), only ever on a click: file and dir open with the
    // opener (Shift on a file opens its folder), url only if http(s),
    // command is copied, never run. False with a notice if nothing happened.
    Q_INVOKABLE bool openLink(const QString &target, const QString &kind, bool folder = false);
    // A link clicked in the briefing or headline ("open:…", or a plain URL).
    Q_INVOKABLE bool openHref(const QString &href);
    Q_INVOKABLE void watchUrl(const QString &url, bool on) { m_probe.watch(url, on); }
    Q_INVOKABLE QString urlState(const QString &url) const { return m_probe.state(url); }
    Q_INVOKABLE bool shiftHeld() const;
    // Puts text on the clipboard (the Copy button of master's reply).
    Q_INVOKABLE void copyText(const QString &text);
    // Card titles (v0.6.4): only the label shown changes, never the agent's
    // name. Saves, renames the agent's herdr workspace to match and tells
    // master; refuses an empty title. resetTitle goes back to master's label.
    Q_INVOKABLE bool renameCard(const QString &agent, const QString &title);
    Q_INVOKABLE bool resetTitle(const QString &agent);
    Q_INVOKABLE bool customTitle(const QString &agent) const { return !m_labels.get(agent).isEmpty(); }
    // The label to show for an agent anywhere (cards, closed panel).
    Q_INVOKABLE QString titleOf(const QString &agent, const QString &fallback) const {
        const QString saved = m_labels.get(agent);
        return saved.isEmpty() ? fallback : saved;
    }
    int labelsRevision() const { return m_labelsRevision; }
    MasterReply *reply() { return &m_reply; }
    MasterKeeper *keeper() { return &m_keeper; }
    Setup *setup() { return &m_setup; }
    bool serverStarting() const { return m_serverStarting; }
    bool serverDown() const { return !m_herdr.available() && m_herdr.serverDown(); }
    // "herdr server not running" → Start: the user service, else a detached
    // `herdr server`. Messages meanwhile wait in the outbox as always.
    Q_INVOKABLE void startServer();
    // {click, shift} program names for a file chip's tooltip.
    Q_INVOKABLE QVariantMap openerHint(const QString &path) const { return m_opener.hint(Links::expand(path)); }
    Q_INVOKABLE QString briefingHtml(const QString &markdown, const QString &linkColor) const {
        return Links::markdownHtml(markdown, linkColor);
    }
    int linksRevision() const { return m_probe.revision(); }
    LinkProbe *probe() { return &m_probe; }
    Opener *opener() { return &m_opener; }

    // Attachments (section 5.2). A draft key ("general" or "<card>/<q>")
    // holds a list of copies under <state>/attachments.
    Q_INVOKABLE QStringList images(const QString &key) const;
    // Ctrl+V: attaches the clipboard image, if there is one (Qt's clipboard,
    // then wl-paste). False means "no image": paste text as usual.
    Q_INVOKABLE bool pasteImage(const QString &key);
    // Dropped files: copies each image; reports anything that isn't one.
    Q_INVOKABLE int attachUrls(const QString &key, const QVariantList &urls);
    Q_INVOKABLE bool attachData(const QString &key, const QByteArray &data);
    Q_INVOKABLE void removeImage(const QString &key, const QString &path);

    // Closing and resuming sessions (section 6). Both run in the background
    // and report through notice(); false means it couldn't start.
    // stopBackground: the user confirmed closing although the agent has
    // background tasks (section 8).
    Q_INVOKABLE bool closeAgent(const QString &agent, bool stopBackground = false);
    // The card of an agent that isn't running: put away, and shown again.
    Q_INVOKABLE bool dismissCard(const QString &agent);
    Q_INVOKABLE bool restoreCard(const QString &agent);
    Q_INVOKABLE int openQuestions(const QString &agent) const;
    QVariantList dismissedCards() const;
    // What a failed close left to say on the card, until dismissed.
    Q_INVOKABLE QString closeError(const QString &agent) const { return m_closeErrors.value(agent); }
    Q_INVOKABLE void dismissCloseError(const QString &agent);
    // The agent's background shells, described (section 8).
    Q_INVOKABLE QStringList backgroundTasks(const QString &agent) const { return m_background.shells(agent); }
    BackgroundWatch *background() { return &m_background; }
    Q_INVOKABLE bool resumeSession(const QString &sessionId);
    // "closing", "resuming" or "".
    Q_INVOKABLE QString sessionBusy(const QString &agent) const { return m_sessions.busy(agent); }
    QVariantList closedSessions() const;
    // A closed agent started anew, without its old conversation.
    Q_INVOKABLE bool startFreshSession(const QString &sessionId);
    int sessionsRevision() const { return m_sessionsRevision; }
    Sessions *sessions() { return &m_sessions; }

    // Idle herdr workspaces and their resumable sessions (section 7).
    QVariantList idleWorkspaces() const;
    int workspacesRevision() const { return m_workspacesRevision; }
    QString homePath() const;
    // {total, items: [{sessionId, title, folder, modified, error, busy}],
    //  home, newBusy, newError} for the first `limit` sessions.
    Q_INVOKABLE QVariantMap workspaceSessions(const QString &workspaceId, int limit);
    // Resumes `sessionId` in the workspace, or starts a new session if empty.
    Q_INVOKABLE bool startSession(const QString &workspaceId, const QString &sessionId);
    // Looks again which sessions are open, e.g. when a workspace is expanded.
    Q_INVOKABLE void refreshOpenSessions() { m_workspaces.refreshOpen(); }
    Workspaces *workspaces() { return &m_workspaces; }
    QString saveAttachment(const QByteArray &data, QString *error = nullptr);
    Q_INVOKABLE void focusAgent(const QString &agent);
    Q_INVOKABLE void retryNow() { m_outbox.retryNow(); }

    // Unsent typing survives card reloads and restarts.
    Q_INVOKABLE QString draft(const QString &key) const { return m_drafts.value(key).toString(); }
    Q_INVOKABLE void setDraft(const QString &key, const QString &value);
    void saveDrafts();
    int draftRevision() const { return m_draftRevision; }
    QString attachmentsDir() const { return m_config.stateDir + "/attachments"; }

    Updater *updater() { return &m_updater; }
    Locks *locks() { return &m_locks; }
    AgentScreens *screens() { return &m_screens; }
    Costs *costs() { return &m_costs; }
    Weekly *weekly() { return &m_weekly; }
    Releases *releases() { return &m_releases; }
    Away *away() { return &m_away; }
    Phone *phone() { return &m_phone; }
    Stories *stories() { return &m_stories; }

    TechWatch *tech() { return &m_tech; }
    ResearchRun *research() { return &m_research; }
    Scout *scout() { return &m_scout; }
    // Scout (v0.15): records the user's triage with scout.py, then tells
    // master ([dashboard] scout=..., section 21). False with a notice when
    // it can't start; the result is said once scout.py is done.
    Q_INVOKABLE bool decideScout(const QString &id, const QString &decision, const QString &note,
                                 const QString &version = QString());
    // "unsent" | "pending" | "delivered" | "" for the decision that led to
    // status (as techDelivery).
    Q_INVOKABLE QString scoutDelivery(const QString &id, const QString &status = QString()) const;
    Q_INVOKABLE QString scoutUnsentError(const QString &id) const { return m_scoutUnsent.value(id).value("error").toString(); }
    Q_INVOKABLE bool resendScout(const QString &id);
    Q_INVOKABLE bool startScoutScan();
    // Who a research run would ask: every agent with a team role but
    // master, [{agent, emoji, title, status}] by name (status as the Team
    // view has it: working, idle, ..., stopped).
    Q_INVOKABLE QVariantList researchAgents() const;
    // Starts a research run for these agents (all of researchAgents() when
    // empty or all of them). False with a notice when it can't start.
    Q_INVOKABLE bool startResearch(const QStringList &agents);
    // Tech watch (v0.14): records the user's decision with techwatch.py,
    // then tells master ([dashboard] tech=... , section 20). False with a
    // notice when the script couldn't be started; its failure later comes
    // as a notice too, and then nothing is sent.
    Q_INVOKABLE bool decideTech(const QString &id, const QString &decision, const QString &note,
                                const QString &version = QString());
    // The message for a request's decision: "pending" (queued), "delivered",
    // "unsent" (recorded, but the outbox couldn't take it: see
    // techUnsentError, resendTech), or "" (none this run or earlier).
    // Only a message for the decision that led to `status` counts (a
    // request asked about and proposed again has none yet).
    Q_INVOKABLE QString techDelivery(const QString &id, const QString &status = QString()) const;
    Q_INVOKABLE QString techUnsentError(const QString &id) const { return m_techUnsent.value(id).value("error").toString(); }
    // Recorded but master wasn't told (for the phone, v0.19): id -> why.
    QHash<QString, QString> unsentDecisions(const QString &kind) const {
        QHash<QString, QString> out;
        const auto &map = kind == "tech" ? m_techUnsent : m_scoutUnsent;
        for (auto it = map.cbegin(); it != map.cend(); ++it)
            out.insert(it.key(), it.value().value("error").toString());
        return out;
    }
    Q_INVOKABLE bool resendTech(const QString &id);
    Team *team() { return &m_team; }
    Projects *projects() { return &m_projects; }
    QString deliveryTarget() const { return m_outbox.lastErrorTarget().isEmpty() ? m_config.target : m_outbox.lastErrorTarget(); }
    QString shownProject() const { return m_shownProject; }
    QString shownTarget() const;
    int liveRevision() const { return m_liveRevision; }
    // Which board to show (an id from projects.list); "" is this app's own.
    Q_INVOKABLE void showProject(const QString &id);
    // The project an agent belongs to ("" without projects).
    Q_INVOKABLE QString projectOf(const QString &agent) const;
    // herdr's status of an agent ("gone" if it isn't there, "offline" without herdr).
    Q_INVOKABLE QString statusOf(const QString &agent) const;
    Q_INVOKABLE bool isMasterAgent(const QString &agent) const;
    // The master that gets what is said about this agent's card.
    Q_INVOKABLE QString targetFor(const QString &agent) const;
    Q_INVOKABLE bool hasCard(const QString &agent) const { return !m_cards.card(agent).isEmpty(); }
    Q_INVOKABLE int projectOpen(const QString &id) const;
    Q_INVOKABLE QVariantMap agentCountsOf(const QString &id) const;
    // Decisions (v0.18): the inbox of what waits on the user.
    Decisions *decisions() { return &m_decisions; }
    ActiveLinks *activeLinks() { return &m_activeLinks; }
    // Sends one question's draft (its picks, note and images) exactly as the
    // card's Submit would send it, alone. False with a notice when nothing
    // was queued (already answered, gone, or nothing drafted).
    Q_INVOKABLE bool answerOne(const QString &agent, const QString &question);
    // Rebuilds the decisions list now (it's also done shortly after any change).
    void updateDecisions();
    // Start (v0.11): asks master to start an agent for the story,
    // `[dashboard] action=start_story story=<id>`. The story goes
    // in-progress once master's card for the new agent names it.
    Q_INVOKABLE bool startStory(const QString &id);
    // From a paired phone (v0.10): the card's drafted answers, submitted as
    // one batch exactly as the card's Submit sends it, with exactly the
    // options (and their words) the phone showed. All are checked first;
    // "" when queued, else why not (then nothing was sent).
    QString submitFromPhone(const QString &device, const QString &card, const QList<PhoneAnswer> &answers);
    // A free-text message to master from a phone, as the general box sends.
    QString messageFromPhone(const QString &device, const QString &text);
    // New agent (v0.9): asks master, which names and starts it:
    // `[dashboard] general: new agent: <job> in <folder>`.
    // `model` is "" (the role's model) or what the user picked in the dialog;
    // only that way can an agent be asked onto Fable (PROTOCOL.md 28).
    Q_INVOKABLE bool requestNewAgent(const QString &job, const QString &folder, const QString &model = {});
    // The model an agent's role gives it.
    Q_INVOKABLE QString roleModel(const QString &agent) const;
    // Why `agent` can't be given a fresh session now, or "".
    Q_INVOKABLE QString freshSessionBlocker(const QString &agent) const;
    // Asks master to hand off, exit and start the agent anew with `task`.
    Q_INVOKABLE bool requestFreshSession(const QString &agent, const QString &task, const QString &model = {});
    Q_INVOKABLE bool folderExists(const QString &folder) const;
    bool eventFilter(QObject *watched, QEvent *event) override;
    Notifier *notifier() { return &m_notifier; }
    // Desktop notifications (v0.8): on unless turned off (settings.json).
    bool notifications() const { return m_notifyOn; }
    void setNotifications(bool on);
    bool notificationsAvailable() const { return m_config.notifySink != nullptr; }
    // HQ plugin: the settings (the checkbox and the URL field). Turning it on
    // re-reads the token; the URL must be loopback.
    HqClient *hq() { return &m_hq; }
    // Where the opener's per-click status files go (public for the tests).
    static QString openStatusDir();
    // configure() runs only once "hq" is in settings.json, so this is enough.
    bool hqAvailable() const { return m_hqConfigured; }
    Q_INVOKABLE void setHq(bool on, const QString &url);
    bool windowActive() const { return m_windowActive; }
    void setWindowActive(bool on);
    // A notification's option button: answers that one question exactly as
    // its card would (same outbox, same message), if it's still open.
    // label (if given) must still be the option's words. A note or images
    // drafted for that question go along, as Submit would send them.
    bool answerFromNotification(const QString &agent, const QString &question, const QString &option,
                                const QString &label = {});
    // Brings the window forward (a notification was clicked).
    void showWindow(const QString &agent = {});
    // What deserves a notification now (needs_you cards, blocked agents).
    QList<NotifyItem> notifyItems() const;

signals:
    void shownProjectChanged();
    void labelsChanged();
    void linksChanged();
    void herdrChanged();
    void outboxChanged();
    void notice(const QString &message);
    void settingsChanged();
    void windowActiveChanged();
    // A notification was clicked: bring the window forward.
    void raiseRequested(const QString &agent);
    void draftsChanged();
    void sessionsChanged();
    void workspacesChanged();

private:
    bool updateAnswered();  // true when a question was retired (see m_retired)
    // Queues answers as one batch (section 5.1) and clears their drafts.
    bool queueAnswers(const QString &card, const QList<Protocol::Answer> &answers);
    void loadSettings();
    bool saveSettings();
    QJsonObject settingsObject() const;
    void updateProvisional();
    void loadDrafts();
    bool addImages(const QString &key, const QStringList &paths);
    Protocol::Answer draftedAnswer(const QString &card, const QVariantMap &question) const;

    BackendConfig m_config;
    Outbox m_outbox;
    // HQ plugin: off unless settings.json says "hq": {"enabled": true}.
    HqClient m_hq{m_config.hqTokenFile.isEmpty() ? QDir::homePath() + "/.config/herdr-master/hq-token"
                                                  : m_config.hqTokenFile};
    bool m_hqConfigured = false;  // "hq" is in settings.json (only then is it written back)
    bool m_hqEnabled = false;
    QString m_hqUrl = "http://127.0.0.1:7171";
    CardModel m_cards;
    SectionModel m_needs{"needs", &m_cards};
    SectionModel m_running{"running", &m_cards};
    SectionModel m_backgroundRow{"background", &m_cards};
    SectionModel m_idle{"idle", &m_cards};
    HerdrLink m_herdr;
    Sessions m_sessions;
    int m_sessionsRevision = 0;
    Workspaces m_workspaces;
    BackgroundWatch m_background;
    QHash<QString, QString> m_closeErrors;
    int m_workspacesRevision = 0;
    // Agents this app started: label, title and how, for their provisional card.
    QHash<QString, QVariantMap> m_started;
    QSet<QString> m_reopened;
    // "card/question" -> how many outbox entries existed when master dropped
    // that question from the card: older answers don't answer a reused id.
    QHash<QString, int> m_retired;
    QString m_draftSaveError;  // the last drafts save problem, said once
    bool m_draftsBad = false;  // the drafts file couldn't be read (or copied): never saved over
    LinkProbe m_probe;
    Labels m_labels{m_config.stateDir + "/labels.json"};
    int m_labelsRevision = 0;
    QString m_shownProject;  // see showProject()
    int m_liveRevision = 0;
    QString ownProject() const;
    void applyProject();
    void updateReplyAgent();
    bool m_herdrSeen = false;  // setup: herdr found, its server started if down
    MasterKeeper m_keeper{MasterKeeper::Config{
        m_config.program, m_config.replyAgent, QStringLiteral("🎩 master"), QDir::homePath(),
        m_config.claudeSessions.isEmpty() ? QDir::homePath() + "/.claude/sessions" : m_config.claudeSessions,
        m_config.claudeProjects.isEmpty() ? QDir::homePath() + "/.claude/projects" : m_config.claudeProjects,
        m_config.stateDir + "/master-session.json"}};
    Setup m_setup{m_config.setup};
    bool m_serverStarting = false;
    bool m_serverDirect = false;  // the fallback ran (`herdr server` itself)
    QTimer m_serverWait;
    MasterReply m_reply{m_config.program,
                        m_config.claudeSessions.isEmpty() ? QDir::homePath() + "/.claude/sessions" : m_config.claudeSessions,
                        m_config.claudeProjects.isEmpty() ? QDir::homePath() + "/.claude/projects" : m_config.claudeProjects};
    // This PC's share of the weekly limit (v0.20).
    Weekly m_weekly{Weekly::Config{m_config.stateDir, m_config.claudeSettings,
                                   m_config.claudeProjects.isEmpty() ? QDir::homePath() + "/.claude/projects" : m_config.claudeProjects,
                                   m_config.userBinary}};
    bool applyTitle(const QString &agent, const QString &label);
    // One `herdr workspace rename` at a time per workspace; a title saved
    // meanwhile waits, so the last one typed is the one herdr ends with.
    void renameWorkspace(const QString &workspace, const QString &agent, const QString &label);
    QHash<QString, QString> m_renaming;  // workspace -> label waiting for the running rename
    Opener m_opener{m_config.openers, m_config.opener, openStatusDir()};
    QSet<QString> m_unnamed;  // card files herdr has no live agent for
    void checkUnnamed();
    Updater m_updater{m_config.userBinary, m_config.buildInfo, m_config.running};
    Releases m_releases{Releases::Config{
        m_config.version.isEmpty() ? QCoreApplication::applicationVersion() : m_config.version, m_config.releasesApi,
        m_config.releasesDownloads, m_config.stateDir,
        QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + "/herdr-master", m_config.terminal,
        m_config.running}};
    Locks m_locks{m_config.stateDir + "/locks.json"};
    Notifier m_notifier{m_config.notifySink, m_config.stateDir + "/notified.json"};
    AgentScreens m_screens{m_config.program};
    Costs m_costs{m_config.program,
                  m_config.claudeSessions.isEmpty() ? QDir::homePath() + "/.claude/sessions" : m_config.claudeSessions,
                  m_config.claudeProjects.isEmpty() ? QDir::homePath() + "/.claude/projects" : m_config.claudeProjects};
    Away m_away;
    Phone m_phone{this, Phone::Config{m_config.stateDir, m_config.tailscale, m_config.qrencode,
                                      m_config.phonePort, m_config.phoneHttpsPort}};
    Stories m_stories{Stories::Config{m_config.storiesDir, m_config.stateDir, m_config.python, m_config.storiesSettings}};
    Team m_team{m_config.teamFile, m_config.teamConfigured};
    Projects m_projects{m_config.projectsDir};
    void updateStoryAgents();
    TechWatch m_tech{TechWatch::Config{m_config.stateDir.isEmpty() ? QString() : m_config.stateDir + "/techwatch/requests",
                                       m_config.techwatchScript, m_config.python,
                                       m_config.techwatchStoreMatches}};
    ResearchRun m_research{ResearchRun::Config{m_config.researchScript, m_config.python,
                                               m_config.stateDir.isEmpty() ? QString() : m_config.stateDir + "/techwatch",
                                               m_config.researchStoreMatches, m_config.researchMaxHours}};
    // Decisions techwatch.py recorded that couldn't be queued for master:
    // id -> {agent, decision, note, error}, until sent again.
    QHash<QString, QVariantMap> m_techUnsent;
    Scout m_scout{Scout::Config{m_config.stateDir.isEmpty() ? QString() : m_config.stateDir + "/scout",
                                m_config.scoutScript, m_config.scoutDailyScript, m_config.python,
                                m_config.stateDir.isEmpty() ? QString() : m_config.stateDir + "/dashboard-scout-seen.json",
                                m_config.scoutScanStoreMatches, m_config.scoutMaxHours}};
    QHash<QString, QVariantMap> m_scoutUnsent;
    Decisions m_decisions{m_config.stateDir.isEmpty() ? QString() : m_config.stateDir + "/reminders"};
    ActiveLinks m_activeLinks{ActiveLinks::Config{m_config.ss, m_config.tailscale,
                                                  m_config.stateDir.isEmpty() ? QString() : m_config.stateDir + "/links.json"}};
    QTimer m_decisionsUpdate;
    bool queueScout(const QString &id, const QString &decision, const QString &note);
    bool queueTech(const QString &id, const QString &agent, const QString &decision, const QString &note);
    // For the away digest: what each agent was last seen as.
    QHash<QString, QString> m_lastStatus;
    QHash<QString, QString> m_lastCardState;
    QString m_lastDeliveryError;
    void noteChanges();
    QTimer m_notifyUpdate;
    bool m_notifyOn = true;
    bool m_windowActive = false;
    QVariantMap m_drafts;
    QTimer m_draftSave;
    int m_revision = 0;
    int m_draftRevision = 0;
};
