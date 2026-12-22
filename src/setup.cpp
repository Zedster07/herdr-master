#include "setup.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QSaveFile>
#include <QStandardPaths>
#include <QRegularExpression>
#include <QVersionNumber>

namespace {

QByteArray sha(const QByteArray &bytes) {
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

bool readAll(const QString &path, QByteArray *out) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return false;
    *out = f.readAll();
    return true;
}

} // namespace

Setup::Setup(const Config &config, QObject *parent) : QObject(parent), m_config(config) {
    m_recheck.setSingleShot(true);
    connect(&m_recheck, &QTimer::timeout, this, &Setup::check);
    m_statusLimit.setSingleShot(true);
    m_statusLimit.setInterval(20000);
    connect(&m_statusLimit, &QTimer::timeout, this, [this] {
        if (m_status)
            m_status->kill();
    });
    if (!m_config.active)
        m_claude = "ok";  // nothing to set up: never a banner
    m_terminalGiveUp.setSingleShot(true);
    m_terminalGiveUp.setInterval(10 * 60 * 1000);
    connect(&m_terminalGiveUp, &QTimer::timeout, this, [this] {
        m_terminalOpen = false;
        emit changed();
    });
}

Setup::~Setup() {
    if (m_status) {
        m_status->disconnect(this);
        m_status->kill();
        m_status->waitForFinished(1000);
    }
}

bool Setup::markActive(const QString &recordFile, QString *why) {
    if (QFileInfo::exists(recordFile))
        return true;
    QDir().mkpath(QFileInfo(recordFile).path());
    QSaveFile out(recordFile);
    const QJsonObject record{{"files", QJsonObject()}};
    if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(record).toJson()) < 0 || !out.commit()) {
        if (why)
            *why = out.errorString();
        return false;
    }
    return true;
}

QJsonObject Setup::readRecord(bool *bad) const {
    if (bad)
        *bad = false;
    QByteArray bytes;
    if (!readAll(m_config.recordFile, &bytes))
        return {};
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &error);
    if (!doc.isObject() && !bytes.trimmed().isEmpty() && bad)
        *bad = true;
    if (!doc.isObject() && !bytes.trimmed().isEmpty())
        // Then every file looks like the user's own: none is updated.
        const_cast<Setup *>(this)->notice(tr("%1 isn't valid JSON (%2): Herdr Master's skills won't be updated "
                                             "until it's deleted.").arg(m_config.recordFile, error.errorString()));
    return doc.object();
}

bool Setup::writeRecord(const QJsonObject &record) {
    QSaveFile out(m_config.recordFile);
    if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(record).toJson()) < 0 || !out.commit()) {
        emit notice(tr("Herdr Master's setup record %1 couldn't be saved: %2").arg(m_config.recordFile, out.errorString()));
        return false;
    }
    return true;
}

bool Setup::installFiles() {
    if (!m_config.active)
        return true;
    if (!m_config.recordError.isEmpty())
        emit notice(m_config.recordError);
    m_filesError.clear();
    if (!QFileInfo(m_config.shareDir + "/master/.claude/skills/herdr-master/SKILL.md").isFile()) {
        m_filesError = tr("Herdr Master's shared files aren't in %1, so the skills and master's folder can't be set up "
                          "and master isn't started. Reinstall the package (sudo pacman -S herdr-master or -U the file).")
                           .arg(m_config.shareDir);
        setClaude("files", m_filesError);
        return false;
    }
    bool recordBad = false;
    QJsonObject record = readRecord(&recordBad);
    QJsonObject files = record["files"].toObject();
    // Shipped folder -> where its files go. The skills are in master's
    // folder (.claude/skills), so they load in master's session only.
    const QList<QPair<QString, QString>> trees = {{m_config.shareDir + "/master", m_config.masterDir}};
    QStringList kept, failed;
    for (const auto &[from, to] : trees) {
        QDirIterator it(from, QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString source = it.next();
            const QString target = to + "/" + QDir(from).relativeFilePath(source);
            QByteArray shipped;
            if (!readAll(source, &shipped)) {
                failed << source;
                continue;
            }
            const QByteArray want = sha(shipped);
            QByteArray current;
            const bool exists = QFileInfo::exists(target);
            if (exists && !readAll(target, &current)) {
                failed << target;
                continue;
            }
            if (exists && sha(current) == want) {
                files[target] = QString::fromLatin1(want);
                continue;
            }
            // Someone else's file, or one the user changed: theirs.
            if (exists && files[target].toString() != QString::fromLatin1(sha(current))) {
                kept << target;
                continue;
            }
            QDir().mkpath(QFileInfo(target).path());
            QSaveFile out(target);
            if (!out.open(QIODevice::WriteOnly) || out.write(shipped) < 0 || !out.commit()) {
                failed << target + " (" + out.errorString() + ")";
                continue;
            }
            files[target] = QString::fromLatin1(want);
        }
    }
    record["files"] = files;
    const bool news = record["version"].toString() != m_config.version;
    record["version"] = m_config.version;
    // A record that couldn't be read stays as it is: written over, the
    // user's own edits would count as ours from then on.
    if (!recordBad)
        writeRecord(record);
    if (!kept.isEmpty() && news)
        emit notice(tr("Kept your own %1. The version shipped with Herdr Master is in %2.")
                        .arg(kept.join(", "), m_config.shareDir));
    if (!failed.isEmpty()) {
        m_filesError = tr("Herdr Master couldn't set up %1, so master isn't started.").arg(failed.join(", "));
        setClaude("files", m_filesError);
        return false;
    }
    return true;
}

bool Setup::trusted(const QString &claudeConfig, const QString &folder) {
    QByteArray bytes;
    if (!readAll(claudeConfig, &bytes))
        return false;
    const QJsonObject projects = QJsonDocument::fromJson(bytes).object()["projects"].toObject();
    // Trust given to a folder holds for the folders inside it, so Claude
    // Code doesn't ask (or record anything) for those.
    for (QString path : {QDir::cleanPath(folder), QFileInfo(folder).canonicalFilePath()}) {
        while (!path.isEmpty()) {
            if (projects[path].toObject()["hasTrustDialogAccepted"].toBool())
                return true;
            const QString up = QFileInfo(path).path();
            if (up == path)
                break;
            path = up;
        }
    }
    return false;
}

bool Setup::loggedIn(const QByteArray &output, bool *known) {
    // Only this one field is read: the rest (the account) isn't the app's.
    // The JSON may come after a warning line: try each "{" at a line start.
    QJsonObject status = QJsonDocument::fromJson(output).object();
    for (int at = 0; !status.contains("loggedIn") && (at = output.indexOf('{', at)) >= 0; ++at) {
        if (at > 0 && output[at - 1] != '\n')
            continue;
        QJsonParseError error;
        status = QJsonDocument::fromJson(output.mid(at), &error).object();
        // Text after the object: parse just the object.
        if (error.error == QJsonParseError::GarbageAtEnd)
            status = QJsonDocument::fromJson(output.mid(at, error.offset)).object();
    }
    if (known)
        *known = status.contains("loggedIn");
    return status["loggedIn"].toBool();
}

void Setup::setClaude(const QString &state, const QString &detail) {
    // The open terminal belongs to one step: once past it, it isn't "the
    // new terminal" for the next one (installing vs logging in).
    const bool installStep = state == "noherdr" || state == "missing";
    if (m_terminalOpen && ((m_terminalFor == "install") != installStep)) {
        m_terminalOpen = false;
        m_terminalGiveUp.stop();
        emit changed();
    }
    if (state == m_claude && detail == m_detail)
        return;
    m_claude = state;
    m_detail = detail;
    emit changed();
}

void Setup::check() {
    if (!m_config.active || m_status)
        return;
    // Shipped files missing: that comes first ("Check again" retries it).
    if (!m_filesError.isEmpty() && !installFiles())
        return;
    m_recheck.stop();
    // Installed meanwhile, in one of the user's own folders? (claude is only
    // run by this check, so it's used from there at once; herdr by the whole
    // app, which needs a restart for a new place.)
    if (!m_config.claude.contains('/')) {
        const QString found = findTool(m_config.claude, QDir::homePath());
        if (!found.isEmpty())
            m_config.claude = found;
    }
    if (!m_config.herdr.contains('/') && QStandardPaths::findExecutable(m_config.herdr).isEmpty()) {
        const QString found = findTool(m_config.herdr, QDir::homePath());
        if (!found.isEmpty()) {
            setMissing({});
            setClaude("noherdr", tr("herdr is now in %1: restart Herdr Master to use it.").arg(found));
            m_recheck.start(10000);
            return;
        }
    }
    // herdr first (asked without blocking the window): without it there is
    // nowhere for master to run. It's optional in the package, so the
    // user's own copy (any install) is used.
    auto *v = new QProcess(this);
    m_status = v;
    v->setStandardInputFile(QProcess::nullDevice());
    auto *vLimit = new QTimer(v);
    vLimit->setSingleShot(true);
    connect(vLimit, &QTimer::timeout, v, [v] { v->setProperty("timedOut", true); v->kill(); });
    connect(v, &QProcess::errorOccurred, this, [this, v](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        m_status = nullptr;
        v->deleteLater();
        QStringList missing{"herdr"};
        if (QStandardPaths::findExecutable(m_config.claude).isEmpty() && !QFileInfo(m_config.claude).isExecutable())
            missing << "claude-code";
        setMissing(missing);
        if (!m_warning.isEmpty()) {  // about a herdr that isn't there any more
            m_warning.clear();
            emit changed();
        }
        setClaude("noherdr", tr("herdr isn't installed (or not where Herdr Master looks: on PATH, in ~/.local/bin or "
                                "~/.cargo/bin). Install it with the button, or set HERDR_BIN to yours."));
        m_recheck.start(m_terminalOpen ? 3000 : 10000);
    });
    connect(v, &QProcess::finished, this, [this, v](int code, QProcess::ExitStatus status) {
        m_status = nullptr;
        v->deleteLater();
        const QString out = QString::fromUtf8(v->readAllStandardOutput()).trimmed();
        if (v->property("timedOut").toBool() || status != QProcess::NormalExit || code != 0) {
            // There, but not working: say that, not "not installed".
            const QString err = QString::fromUtf8(v->readAllStandardError()).trimmed().section('\n', 0, 0).left(200);
            setMissing({});
            setClaude("herdrerror", v->property("timedOut").toBool()
                                        ? tr("%1 --version didn't answer within 10 s.").arg(m_config.herdr)
                                        : tr("%1 --version failed (%2).").arg(m_config.herdr,
                                                                                err.isEmpty() ? tr("exit %1").arg(code) : err));
            m_recheck.start(10000);
            return;
        }
        QStringList warnings;
        if (!versionAtLeast(out, m_config.herdrMinimum))
            warnings << tr("Your herdr is %1; Herdr Master was tested with %2 or later. If master doesn't start or the "
                           "cards stay empty, update herdr.").arg(out.isEmpty() ? tr("of unknown version") : out,
                                                                  m_config.herdrMinimum);
        // The user's own Claude Code settings apply to master too (read, never changed).
        QByteArray settings;
        if (!m_config.claudeSettings.isEmpty() && readAll(m_config.claudeSettings, &settings)
            && QJsonDocument::fromJson(settings).object()["permissions"].toObject()["defaultMode"].toString()
                   == "bypassPermissions")
            warnings << tr("Your Claude Code settings (%1) skip permission prompts, and master runs with them too: it "
                           "won't ask before typing into other agents or running commands.").arg(m_config.claudeSettings);
        const QString warning = warnings.join(' ');
        if (warning != m_warning) {
            m_warning = warning;
            emit changed();
        }
        checkClaude();
    });
    vLimit->start(10000);
    v->start(m_config.herdr, {"--version"});
}

void Setup::checkClaude() {
    auto *p = new QProcess(this);
    m_status = p;
    p->setProcessChannelMode(QProcess::SeparateChannels);
    auto again = [this] {
        if (m_claude != "ok")
            m_recheck.start(m_terminalOpen ? 3000 : 10000);
    };
    connect(p, &QProcess::errorOccurred, this, [this, p, again](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        m_status = nullptr;
        m_statusLimit.stop();
        p->deleteLater();
        setMissing({"claude-code"});
        setClaude("missing", tr("Claude Code isn't installed (or not where Herdr Master looks: on PATH, in ~/.local/bin, "
                                "mise or npm's folder). Install it with the button, or set HERDR_MASTER_CLAUDE to yours."));
        again();
    });
    connect(p, &QProcess::finished, this, [this, p, again](int, QProcess::ExitStatus status) {
        m_status = nullptr;
        m_statusLimit.stop();
        p->deleteLater();
        setMissing({});
        bool known = false;
        const bool in = loggedIn(p->readAllStandardOutput(), &known);
        if (status != QProcess::NormalExit || !known) {
            const QString err = QString::fromUtf8(p->readAllStandardError()).trimmed().section('\n', 0, 0).left(200);
            setClaude("error", (err.isEmpty() ? tr("`%1 auth status` didn't say whether you're logged in.").arg(m_config.claude)
                                              : err)
                                   + " " + tr("An old Claude Code may not know `auth status`: update it (claude update), "
                                              "then Check again."));
        } else if (!in) {
            setClaude("login");
        } else if (!trusted(m_config.claudeConfig, m_config.masterDir)) {
            setClaude("trust");
        } else {
            m_terminalOpen = false;
            m_terminalGiveUp.stop();
            setClaude("ok");
        }
        again();
    });
    m_statusLimit.start();
    p->start(m_config.claude, {"auth", "status"});
}

bool Setup::openClaude() {
    QDir().mkpath(m_config.masterDir);
    // claude's own first run: theme, login, then trusting this folder.
    return runInTerminal("cd -- \"$1\" || exit 1; \"$2\"; echo; read -r -p 'Done. Press Enter to close this window. ' _",
                         {m_config.masterDir, m_config.claude}, m_config.masterDir,
                         tr("cd %1 && claude").arg(m_config.masterDir), "claude");
}

bool Setup::installMissing() {
    if (m_missingPackages.isEmpty())
        return false;
    // Omarchy's own packages; --needed leaves anything installed alone.
    const QString script = "echo \"Installing: $*\"; sudo pacman -S --needed \"$@\"; echo; "
                           "read -r -p 'Done. Press Enter to close this window. ' _";
    return runInTerminal(script, m_missingPackages, QDir::homePath(),
                         "sudo pacman -S --needed " + m_missingPackages.join(' '), "install");
}

bool Setup::runInTerminal(const QString &script, const QStringList &scriptArgs, const QString &cwd,
                          const QString &instead, const QString &purpose) {
    // Every program in the chain must be there (uwsm-app starting a missing
    // terminal would "succeed" with nothing on screen).
    QStringList missing;
    for (const QString &program : m_config.terminal)
        if ((program == m_config.terminal.first() || program == "xdg-terminal-exec")
            && QStandardPaths::findExecutable(program).isEmpty() && !QFileInfo(program).isExecutable())
            missing << program;
    if (m_config.terminal.isEmpty() || !missing.isEmpty()) {
        emit notice(tr("No terminal to open (%1 missing). Run “%2” in a terminal.").arg(missing.join(", "), instead));
        return false;
    }
    QStringList args = m_config.terminal.mid(1);
    args << "bash" << "-c" << script << "herdr-master-setup" << scriptArgs;
    if (!QProcess::startDetached(m_config.terminal.first(), args, cwd)) {
        emit notice(tr("%1 couldn't be started. Run “%2” in a terminal.").arg(m_config.terminal.first(), instead));
        return false;
    }
    m_terminalOpen = true;
    m_terminalFor = purpose;
    m_terminalGiveUp.start();
    emit changed();
    m_recheck.start(3000);
    return true;
}

QString Setup::findTool(const QString &name, const QString &home) {
    const QString onPath = QStandardPaths::findExecutable(name);
    if (!onPath.isEmpty())
        return onPath;
    const QStringList places = {home + "/.local/bin", home + "/.cargo/bin", home + "/.local/share/mise/shims",
                                home + "/.local/share/mise/command-wrappers/bin",
                                home + "/.claude/local", home + "/.npm-global/bin", home + "/.bun/bin",
                                "/usr/local/bin", "/usr/bin"};
    return QStandardPaths::findExecutable(name, places);
}

QHash<QString, QString> Setup::shellLookup(const QStringList &names) {
    QHash<QString, QString> found;
    const QString shell = qEnvironmentVariable("SHELL", "/bin/bash");
    if (names.isEmpty() || !QFileInfo(shell).isExecutable())
        return found;
    QProcess p;
    p.setStandardInputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());  // a noisy rc file can't fill a pipe
    QStringList script;
    for (const QString &name : names)
        script << "command -v " + name;  // names are fixed words, never user text
    p.start(shell, {"-ic", script.join("; ")});
    if (!p.waitForFinished(5000)) {
        p.kill();
        p.waitForFinished(1000);
        found.insert(QString(), tr("%1 -ic took over 5 s, so it wasn't asked where herdr and claude are.").arg(shell));
        return found;
    }
    // rc files may print anything: only absolute paths ending in a name count.
    for (const QString &line : QString::fromUtf8(p.readAllStandardOutput()).split('\n')) {
        const QString path = line.trimmed();
        const QString base = QFileInfo(path).fileName();
        if (path.startsWith('/') && names.contains(base) && !found.contains(base) && QFileInfo(path).isExecutable())
            found.insert(base, path);
    }
    return found;
}

bool Setup::versionAtLeast(const QString &versionOutput, const QString &minimum) {
    // "herdr 0.9.5" or "0.9.5 (abc)": the first thing that looks like a version.
    static const QRegularExpression number(QStringLiteral("(\\d+\\.\\d+(?:\\.\\d+)?)"));
    const auto m = number.match(versionOutput);
    if (!m.hasMatch())
        return false;
    return QVersionNumber::fromString(m.captured(1)) >= QVersionNumber::fromString(minimum);
}

void Setup::setMissing(const QStringList &packages) {
    if (packages == m_missingPackages)
        return;
    m_missingPackages = packages;
    emit changed();
}
