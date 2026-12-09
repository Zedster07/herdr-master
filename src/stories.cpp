#include "stories.h"

#include <QCryptographicHash>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringDecoder>
#include <QThread>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <algorithm>

const QStringList Stories::kStatuses = {"in-progress", "blocked", "on-staging", "todo", "done", "dropped"};
const QStringList Stories::kPriorities = {"P0", "P1", "P2", "P3"};

namespace {

QString unquote(QString value) {
    value = value.trimmed();
    if (value.size() >= 2 && value.startsWith('"') && value.endsWith('"'))
        value = value.mid(1, value.size() - 2);
    return value;
}

// The id's number, for newest-first ordering (S-0042 -> 42).
int number(const QString &id) {
    static const QRegularExpression digits("\\d+");
    const auto m = digits.match(id);
    return m.hasMatch() ? m.captured().toInt() : 0;
}

bool readAll(const QString &path, QByteArray *out, QString *why) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        *why = f.errorString();
        return false;
    }
    *out = f.readAll();
    if (f.error() != QFileDevice::NoError) {
        *why = f.errorString();
        return false;
    }
    return true;
}

// The file as text, only if it is clean UTF-8 without a BOM (stories.py
// reads it so too); anything else is refused rather than rewritten.
bool decode(const QByteArray &bytes, QString *text, QString *why) {
    if (bytes.startsWith("\xEF\xBB\xBF")) {
        *why = QObject::tr("it starts with a byte order mark");
        return false;
    }
    QStringDecoder utf8(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
    *text = utf8(bytes);
    if (utf8.hasError()) {
        *why = QObject::tr("it isn't valid UTF-8");
        return false;
    }
    return true;
}

// The lock stories.py takes around its read-modify-write of a story
// (fcntl.flock LOCK_EX on <folder>/.stories.lock), so the app and the
// agents' tool never write the same file at once. Waited for a short
// while, never forever: the window must not freeze.
class FolderLock {
public:
    ~FolderLock() { release(); }
    bool take(const QString &folder, int waitMs, QString *why) {
        const QByteArray path = QFile::encodeName(folder + "/.stories.lock");
        m_fd = ::open(path.constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (m_fd < 0) {
            *why = QObject::tr("the lock file %1 can't be opened (%2)").arg(folder + "/.stories.lock", QString::fromLocal8Bit(std::strerror(errno)));
            return false;
        }
        for (int waited = 0;; waited += 50) {
            if (::flock(m_fd, LOCK_EX | LOCK_NB) == 0)
                return true;
            if (errno != EWOULDBLOCK && errno != EINTR) {
                *why = QObject::tr("the lock file can't be locked (%1)").arg(QString::fromLocal8Bit(std::strerror(errno)));
                break;
            }
            if (waited >= waitMs) {
                *why = QObject::tr("another agent is writing to the stories (its lock is held)");
                break;
            }
            QThread::msleep(50);
        }
        ::close(m_fd);
        m_fd = -1;
        return false;
    }
    void release() {
        if (m_fd < 0)
            return;
        ::flock(m_fd, LOCK_UN);
        ::close(m_fd);
        m_fd = -1;
    }

private:
    int m_fd = -1;
};

} // namespace

QString Stories::normPriority(const QString &value) {
    // As stories.py's norm_prio: "p1", " P1 " -> "P1"; anything else as it is.
    const QString v = value.trimmed();
    return kPriorities.contains(v.toUpper()) ? v.toUpper() : v;
}

Stories::Stories(const Config &config, QObject *parent) : QObject(parent), m_config(config) {
    m_now = [] { return QDateTime::currentMSecsSinceEpoch(); };
    m_today = [] { return QDate::currentDate().toString(Qt::ISODate); };
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(250);
    connect(&m_debounce, &QTimer::timeout, this, &Stories::refresh);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    m_poll.setInterval(4000);
    connect(&m_poll, &QTimer::timeout, this, [this] {
        expireStarts();
        refresh();
    });
    m_retry.setInterval(10000);
    connect(&m_retry, &QTimer::timeout, this, [this] { setAgents(m_agents); });
    m_reindexTimeout.setSingleShot(true);
    m_reindexTimeout.setInterval(30000);
    connect(&m_reindexTimeout, &QTimer::timeout, this, [this] {
        if (!m_reindex)
            return;
        emit notice(tr("stories.py reindex didn't finish in 30 seconds and was stopped: INDEX.md may be out of date. Run it by hand."));
        m_reindex->kill();
    });
    loadStarts();
    refresh();
    // Said once the app listens (the constructor runs before that).
    if (!m_startsError.isEmpty())
        QTimer::singleShot(0, this, [this] { emit notice(m_startsError); });
}

Stories::~Stories() {
    if (m_reindex) {
        m_reindex->disconnect(this);
        m_reindex->kill();
        m_reindex->waitForFinished(2000);
    }
}

void Stories::setWatching(bool on) {
    if (on == m_poll.isActive())
        return;
    if (on) {
        refresh();
        m_poll.start();
    } else {
        m_poll.stop();
    }
    emit watchingChanged();
}

QString Stories::savedFolder(const QString &settingsFile) {
    QFile f(settingsFile);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(f.readAll()).object()["storiesDir"].toString();
}

QString Stories::setFolder(const QString &path) {
    if (m_config.settingsFile.isEmpty())
        return tr("The stories folder is set by HERDR_MASTER_STORIES here.");
    QString folder = path.trimmed();
    if (folder == "~" || folder.startsWith("~/"))
        folder = QDir::homePath() + folder.mid(1);
    if (!folder.isEmpty()) {
        if (!QDir::isAbsolutePath(folder))
            return tr("Give the folder's full path (or one starting with ~/).");
        folder = QDir::cleanPath(folder);
        if (!QFileInfo(folder).isDir())
            return tr("There's no folder %1.").arg(folder);
    }
    // Other settings in the file are kept.
    QJsonObject settings;
    QFile in(m_config.settingsFile);
    if (in.open(QIODevice::ReadOnly)) {
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(in.readAll(), &error);
        if (error.error != QJsonParseError::NoError && in.size() > 0)
            return tr("%1 isn't valid JSON (%2), so it wasn't changed.").arg(m_config.settingsFile, error.errorString());
        settings = doc.object();
    }
    if (folder.isEmpty())
        settings.remove("storiesDir");
    else
        settings["storiesDir"] = folder;
    QDir().mkpath(QFileInfo(m_config.settingsFile).path());
    QSaveFile out(m_config.settingsFile);
    if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(settings).toJson()) < 0 || !out.commit())
        return tr("%1 couldn't be saved: %2").arg(m_config.settingsFile, out.errorString());
    if (!m_watcher.directories().isEmpty())
        m_watcher.removePaths(m_watcher.directories());
    m_config.folder = folder;
    m_files.clear();
    refresh();
    ++m_revision;
    emit changed();
    return {};
}

void Stories::refresh() {
    const QString folder = m_config.folder;
    const QDir dir(folder);
    const bool exists = !folder.isEmpty() && dir.exists();
    bool dirty = false;
    QString error;
    if (folder.isEmpty())
        error = tr("No stories folder is set.");
    else if (!exists)
        error = tr("There's no stories folder %1.").arg(folder);
    if (exists && !m_watcher.directories().contains(folder))
        m_watcher.addPath(folder);

    QHash<QString, Entry> files;
    QStringList problems;
    if (exists) {
        const QFileInfoList infos = dir.entryInfoList({"S-*.md"}, QDir::Files | QDir::Readable, QDir::Name);
        for (const QFileInfo &info : infos) {
            const QString name = info.fileName();
            Entry e = m_files.value(name);
            if (e.size == info.size() && e.modified == info.lastModified() && !e.meta.isEmpty()) {
                files.insert(name, e);
                continue;
            }
            QByteArray bytes;
            QString why;
            if (!readAll(info.absoluteFilePath(), &bytes, &why)) {
                problems << tr("%1: can't be read (%2)").arg(name, why);
                continue;
            }
            QString text;
            QVariantMap meta;
            if (decode(bytes, &text, &why))
                meta = parse(text, &why);
            if (meta.isEmpty()) {
                problems << tr("%1: %2").arg(name, why);
                continue;
            }
            for (const char *k : {"context", "doneWhen", "log"})
                meta.remove(k);
            meta["file"] = info.absoluteFilePath();
            e.file = info.absoluteFilePath();
            e.size = info.size();
            e.modified = info.lastModified();
            e.meta = meta;
            files.insert(name, e);
            dirty = true;
        }
        if (files.size() != m_files.size())
            dirty = true;
        // Two files claiming one id: say so (a status change would pick one).
        QHash<QString, QString> seen;
        for (auto it = files.cbegin(); it != files.cend(); ++it) {
            const QString id = it->meta.value("id").toString();
            if (seen.contains(id))
                problems << tr("%1 is in both %2 and %3").arg(id, seen.value(id), it.key());
            seen.insert(id, it.key());
        }
    }
    problems.sort();
    if (problems != m_problems || error != m_error || exists != m_available)
        dirty = true;
    m_files = files;
    m_problems = problems;
    m_error = error;
    m_available = exists;
    if (dirty) {
        ++m_revision;
        emit changed();
    }
}

QVariantList Stories::items() const {
    QList<QVariantMap> list;
    for (const Entry &e : m_files) {
        QVariantMap m = e.meta;
        const QString id = m.value("id").toString();
        m["agent"] = m_agents.value(id);
        m["startingSince"] = startingSince(id);
        list << m;
    }
    std::sort(list.begin(), list.end(), [](const QVariantMap &a, const QVariantMap &b) {
        const int na = number(a.value("id").toString()), nb = number(b.value("id").toString());
        return na != nb ? na > nb : a.value("id").toString() > b.value("id").toString();
    });
    QVariantList out;
    for (const QVariantMap &m : list)
        out << m;
    return out;
}

QStringList Stories::types() const {
    QStringList out;
    for (const Entry &e : m_files) {
        const QString t = e.meta.value("type").toString();
        if (!t.isEmpty() && !out.contains(t))
            out << t;
    }
    out.sort();
    return out;
}

QVariantMap Stories::parse(const QString &text, QString *why) {
    // As stories.py reads it: "---", flat key: value lines (and [a, b]
    // lists), then "\n---".
    if (!text.startsWith("---")) {
        *why = tr("no front matter");
        return {};
    }
    const int end = text.indexOf("\n---", 3);
    if (end < 0) {
        *why = tr("the front matter isn't closed");
        return {};
    }
    QVariantMap meta;
    const QStringList lines = text.mid(3, end - 3).split('\n');
    for (QString line : lines) {
        line.remove('\r');
        if (line.trimmed().isEmpty() || line.trimmed().startsWith('#'))
            continue;
        const int colon = line.indexOf(':');
        if (colon < 0)
            continue;
        const QString key = line.left(colon).trimmed();
        const QString value = line.mid(colon + 1).trimmed();
        if (value.startsWith('[') && value.endsWith(']')) {
            QStringList list;
            for (const QString &v : value.mid(1, value.size() - 2).split(','))
                if (!v.trimmed().isEmpty())
                    list << unquote(v);
            meta[key] = list;
        } else {
            meta[key] = unquote(value);
        }
    }
    // The id goes into a message to master: S-<number> only.
    static const QRegularExpression idForm("^S-\\d+$");
    const QString id = meta.value("id").toString().trimmed().toUpper();
    if (id.isEmpty()) {
        *why = tr("no id in the front matter");
        return {};
    }
    if (!idForm.match(id).hasMatch()) {
        *why = tr("the id “%1” isn't S-<number>").arg(id.left(40));
        return {};
    }
    meta["id"] = id;
    // repos is always a list (a bare "a, b" too), the rest always text.
    if (meta.value("repos").typeId() != QMetaType::QStringList) {
        QStringList list;
        for (const QString &v : meta.value("repos").toString().split(','))
            if (!v.trimmed().isEmpty())
                list << unquote(v);
        meta["repos"] = list;
    }
    for (const char *k : {"title", "type", "status", "priority", "created", "updated"})
        if (meta.value(k).typeId() != QMetaType::QString)
            meta[k] = meta.value(k).toStringList().join(", ");
    meta["priority"] = normPriority(meta.value("priority").toString());
    // The body's sections, by their "## " headings.
    QString body = text.mid(end + 4);
    body.remove('\r');
    QHash<QString, QString> sections;
    QString current;
    QStringList collected;
    const auto flush = [&] {
        if (!current.isEmpty())
            sections.insert(current, collected.join('\n').trimmed());
        collected.clear();
    };
    const QStringList bodyLines = body.split('\n');
    bool fenced = false;
    for (const QString &line : bodyLines) {
        if (line.trimmed().startsWith("```"))
            fenced = !fenced;
        if (!fenced && line.startsWith("## ")) {
            flush();
            current = line.mid(3).trimmed().toLower();
            continue;
        }
        collected << line;
    }
    flush();
    // A section the file doesn't have stays out (the view says so).
    if (sections.contains("context"))
        meta["context"] = sections.value("context");
    if (sections.contains("done when"))
        meta["doneWhen"] = sections.value("done when");
    if (sections.contains("log"))
        meta["log"] = sections.value("log");
    return meta;
}

QString Stories::versionOf(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QString Stories::fileOf(const QString &id, QString *why) {
    for (int pass = 0; pass < 2; ++pass) {
        QStringList found;
        for (const Entry &e : m_files)
            if (e.meta.value("id").toString().compare(id, Qt::CaseInsensitive) == 0)
                found << e.file;
        if (found.size() > 1) {
            found.sort();
            *why = tr("%1 is in more than one file (%2); fix that first. Nothing was written.")
                       .arg(id, QFileInfo(found[0]).fileName() + ", " + QFileInfo(found[1]).fileName());
            return {};
        }
        if (found.size() == 1)
            return found.first();
        refresh();  // a new or renamed file
    }
    *why = tr("%1 isn't in %2 any more.").arg(id, m_config.folder);
    return {};
}

QVariantMap Stories::detail(const QString &id) {
    QString why;
    const QString file = fileOf(id, &why);
    if (file.isEmpty())
        return {{"error", why}};
    QByteArray bytes;
    if (!readAll(file, &bytes, &why))
        return {{"error", tr("%1 can't be read: %2").arg(QFileInfo(file).fileName(), why)}};
    QString text;
    QVariantMap meta;
    if (decode(bytes, &text, &why))
        meta = parse(text, &why);
    if (meta.isEmpty())
        return {{"error", tr("%1: %2").arg(QFileInfo(file).fileName(), why)}};
    meta["file"] = file;
    meta["version"] = versionOf(bytes);
    meta["agent"] = m_agents.value(meta.value("id").toString());
    meta["startingSince"] = startingSince(meta.value("id").toString());
    return meta;
}

QString Stories::logLine(const QString &date, const QString &from, const QString &to, const QString &note) {
    // The agents' format (stories.py status): "- <date> — <old> → <new>: <note>".
    const QString said = note.simplified();
    return QString("- %1 — %2 → %3: (from the app)%4").arg(date, from, to, said.isEmpty() ? QString() : " " + said);
}

QString Stories::priorityLogLine(const QString &date, const QString &from, const QString &to) {
    // As stories.py priority writes it, marked as the app's.
    return QString("- %1 — priority %2 → %3: (from the app)").arg(date, from.isEmpty() ? QStringLiteral("none") : from, to);
}

QString Stories::changedText(const QString &text, const QString &field, const QString &value, const QString &date,
                             const QString &logLine, QString *why) {
    if (!text.startsWith("---")) {
        *why = tr("no front matter");
        return {};
    }
    const int end = text.indexOf("\n---", 3);
    if (end < 0) {
        *why = tr("the front matter isn't closed");
        return {};
    }
    const QString eol = text.contains("\r\n") ? "\r\n" : "\n";
    QString head = text.left(end);
    QString rest = text.mid(end);
    // In a CRLF file the head ends in the \r of its last line: keep that
    // with the rest, so a line appended to the head ends in CRLF too.
    if (head.endsWith('\r')) {
        head.chop(1);
        rest.prepend('\r');
    }
    // Only these lines change; everything else stays byte for byte.
    const QRegularExpression fieldLine("^" + QRegularExpression::escape(field) + ":[^\\r\\n]*",
                                       QRegularExpression::MultilineOption);
    static const QRegularExpression statusLine("^status:[^\\r\\n]*", QRegularExpression::MultilineOption);
    static const QRegularExpression updatedLine("^updated:[^\\r\\n]*", QRegularExpression::MultilineOption);
    const int found = head.count(fieldLine);
    // The key as the parser reads it (spaces allowed): if that finds a line
    // the strict pattern doesn't, writing would leave two values behind.
    const QRegularExpression looseLine("^[ \\t]*" + QRegularExpression::escape(field) + "[ \\t]*:",
                                       QRegularExpression::MultilineOption);
    if (head.count(looseLine) != found) {
        *why = tr("the %1 line isn't written as “%1: …”; fix it by hand").arg(field);
        return {};
    }
    if (found > 1 || (found == 0 && field != "priority")) {
        *why = tr("the front matter has no single %1 line").arg(field);
        return {};
    }
    if (found == 1) {
        head.replace(fieldLine, field + ": " + value);
    } else {
        // No priority yet: right after status:, where stories.py puts it.
        const auto m = statusLine.match(head);
        if (head.count(statusLine) == 1)
            head.insert(m.capturedEnd(), eol + field + ": " + value);
        else
            head += eol + field + ": " + value;
    }
    const int updated = head.count(updatedLine);
    if (updated > 1) {
        *why = tr("the front matter has two updated lines");
        return {};
    }
    if (updated == 1)
        head.replace(updatedLine, "updated: " + date);
    else
        head += eol + "updated: " + date;
    QString out = head + rest;
    if (!out.endsWith('\n'))
        out += eol;
    return out + logLine + eol;
}

QString Stories::setStatus(const QString &id, const QString &status, const QString &note, const QString &version) {
    if (version.isEmpty())
        return tr("Open the story again first.");
    bool conflict = false;
    const QString why = write(id, status, note, version, &conflict);
    if (conflict)
        refresh();
    return why;
}

QString Stories::setPriority(const QString &id, const QString &priority, const QString &version) {
    if (version.isEmpty())
        return tr("Open the story again first.");
    bool conflict = false;
    const QString why = write(id, "priority", priority, {}, version, &conflict);
    if (conflict)
        refresh();  // the list shows the file as it is now, too
    return why;
}

QString Stories::write(const QString &id, const QString &field, const QString &value, const QString &note,
                       const QString &version, bool *conflict) {
    const bool isStatus = field == "status";
    const QString &status = value;
    if (isStatus && !kStatuses.contains(value))
        return tr("“%1” isn't a status here (%2).").arg(value, kStatuses.join(", "));
    if (!isStatus && !kPriorities.contains(value))
        return tr("“%1” isn't a priority here (%2).").arg(value, kPriorities.join(", "));
    const QString said = note.simplified();
    if (isStatus && status == "done" && said.isEmpty())
        return tr("“done” means live in production: give the evidence (the promoted commit, how it was checked) in the note, or use on-staging.");
    if (isStatus && (status == "blocked" || status == "dropped") && said.isEmpty())
        return tr("“%1” needs a note saying why.").arg(status);
    if (said.size() > 1000)
        return tr("The note is too long (1000 characters at most).");
    QString why;
    const QString file = fileOf(id, &why);
    if (file.isEmpty())
        return why;
    const QString name = QFileInfo(file).fileName();

    // Re-read, check and write under stories.py's lock; let go before reindex.
    FolderLock lock;
    if (!lock.take(m_config.folder, 1500, &why))
        return tr("%1 wasn't written: %2. Try again in a moment.").arg(id, why);
    QByteArray before;
    if (!readAll(file, &before, &why))
        return tr("%1 can't be read: %2").arg(name, why);
    // The file as the user saw it, or not at all: another agent may have
    // written to it meanwhile.
    if (!version.isEmpty() && versionOf(before) != version) {
        *conflict = true;
        return tr("%1 changed on disk since it was shown (another agent?). It's shown again now: look, then change it again. Nothing was written.").arg(id);
    }
    QString text;
    if (!decode(before, &text, &why))
        return tr("%1: %2. Nothing was written.").arg(name, why);
    const QVariantMap meta = parse(text, &why);
    if (meta.isEmpty())
        return tr("%1: %2. Nothing was written.").arg(name, why);
    const QString old = meta.value(field).toString();
    if (old == value)
        return tr("%1 is already %2.").arg(id, value);
    const QString date = m_today();
    const QString after = changedText(text, field, value, date,
                                      isStatus ? logLine(date, old, value, said) : priorityLogLine(date, old, value), &why);
    if (after.isEmpty())
        return tr("%1: %2. Nothing was written.").arg(name, why);

    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly))
        return tr("%1 can't be written: %2").arg(name, out.errorString());
    const QByteArray bytes = after.toUtf8();
    if (out.write(bytes) != bytes.size()) {
        const QString e = out.errorString();
        out.cancelWriting();
        return tr("%1 can't be written: %2").arg(name, e);
    }
    // Last look before the rename: still the file that was read?
    QByteArray now;
    if (!readAll(file, &now, &why) || now != before) {
        out.cancelWriting();
        *conflict = true;
        return tr("%1 changed on disk while it was being written (another agent?). Nothing was written.").arg(id);
    }
    if (!out.commit())
        return tr("%1 can't be written: %2").arg(name, out.errorString());
    lock.release();  // stories.py's reindex runs without it
    refresh();
    reindex();
    return {};
}

void Stories::reindex() {
    // INDEX.md is generated (README: "never edit by hand"); its own tool
    // keeps the format. One at a time; a change meanwhile runs it again.
    const QString script = m_config.folder + "/stories.py";
    if (!QFileInfo::exists(script)) {
        if (QFileInfo::exists(m_config.folder + "/INDEX.md"))
            emit notice(tr("INDEX.md wasn't rebuilt: there's no stories.py in %1.").arg(m_config.folder));
        emit reindexed(false);
        return;
    }
    if (m_reindexing) {
        m_reindexAgain = true;
        return;
    }
    m_reindexing = true;
    auto *p = new QProcess(this);
    m_reindex = p;
    m_reindexTimeout.start();
    p->setWorkingDirectory(m_config.folder);
    p->setProcessChannelMode(QProcess::MergedChannels);
    connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus status) {
        const bool ok = status == QProcess::NormalExit && code == 0;
        if (!ok)
            emit notice(tr("The change was saved, but INDEX.md wasn't rebuilt (stories.py reindex: %1). Run it by hand.")
                            .arg(QString::fromUtf8(p->readAll()).trimmed().right(300)));
        p->deleteLater();
        m_reindex = nullptr;
        m_reindexTimeout.stop();
        m_reindexing = false;
        if (m_reindexAgain) {
            m_reindexAgain = false;
            reindex();
            return;
        }
        emit reindexed(ok);
    });
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        emit notice(tr("The change was saved, but INDEX.md wasn't rebuilt: %1 couldn't be run (%2).")
                        .arg(m_config.python, p->errorString()));
        p->deleteLater();
        m_reindex = nullptr;
        m_reindexTimeout.stop();
        m_reindexing = false;
        m_reindexAgain = false;
        emit reindexed(false);
    });
    p->start(m_config.python, {"stories.py", "reindex"});
}

qint64 Stories::startingSince(const QString &id) const {
    const qint64 at = m_starts.value(id);
    return at > 0 && m_now() - at < kStartWaitMs ? at : 0;
}

QString Stories::cantStart(const QString &id) const {
    QVariantMap meta;
    for (const Entry &e : m_files)
        if (e.meta.value("id").toString() == id)
            meta = e.meta;
    if (meta.value("status").toString().isEmpty() && !meta.isEmpty())
        return tr("%1 has no status.").arg(id);
    if (meta.isEmpty())
        return tr("%1 isn't in the stories folder.").arg(id);
    const QString status = meta.value("status").toString();
    if (status == "done" || status == "dropped")
        return tr("%1 is %2.").arg(id, status);
    if (!m_agents.value(id).isEmpty())
        return tr("%1 is already being worked on by %2.").arg(id, m_agents.value(id));
    if (startingSince(id) > 0)
        return tr("%1 was asked for already; waiting for master.").arg(id);
    return {};
}

bool Stories::markStarting(const QString &id) {
    m_starts.insert(id.toUpper(), m_now());
    m_failed.remove(id.toUpper());
    const bool saved = saveStarts();
    ++m_revision;
    emit changed();
    return saved;
}

void Stories::setAgents(const QHash<QString, QString> &agents) {
    expireStarts();
    bool dirty = agents != m_agents;
    m_agents = agents;
    // Master reported an agent for a story it was asked to start: the
    // story goes in-progress now (and only now), once. A write that fails
    // keeps the Start and is tried again (here, and every 10 s).
    const QStringList waiting = m_starts.keys();
    for (const QString &id : waiting) {
        const QString agent = m_agents.value(id);
        if (agent.isEmpty())
            continue;
        const QVariantMap now = detail(id);
        if (now.contains("error"))
            continue;
        const QString status = now.value("status").toString();
        if (status == "done" || status == "dropped") {
            // Closed meanwhile: not reopened behind the user's back.
            emit notice(tr("%1 started for %2, but %2 is %3 now, so its status was left alone.").arg(agent, id, status));
        } else if (status != "in-progress") {
            bool conflict = false;
            const QString why = write(id, "in-progress", tr("agent %1 started").arg(agent),
                                      now.value("version").toString(), &conflict);
            if (!why.isEmpty()) {
                if (!conflict && m_failed.value(id) != why)
                    emit notice(tr("%1 started for %2, but its status couldn't be set yet: %3 (trying again)").arg(agent, id, why));
                m_failed.insert(id, why);
                continue;
            }
            emit notice(tr("%1 is in progress: %2 started.").arg(id, agent));
        }
        m_starts.remove(id);
        m_failed.remove(id);
        saveStarts();
        dirty = true;
    }
    // Something still waits on a known agent: look again soon, whatever the cards do.
    bool retry = false;
    for (auto it = m_starts.cbegin(); it != m_starts.cend(); ++it)
        retry = retry || !m_agents.value(it.key()).isEmpty();
    if (retry && !m_retry.isActive())
        m_retry.start();
    else if (!retry)
        m_retry.stop();
    if (dirty) {
        ++m_revision;
        emit changed();
    }
}

void Stories::expireStarts() {
    bool any = false;
    for (auto it = m_starts.begin(); it != m_starts.end();) {
        // Not delivered yet (master down?): the wait starts at delivery.
        if (m_undelivered && m_undelivered(it.key())) {
            it.value() = m_now();
            ++it;
            continue;
        }
        if (m_now() - it.value() >= kStartWaitMs) {
            const QString agent = m_agents.value(it.key());
            if (agent.isEmpty())
                emit notice(tr("Master hasn't reported an agent for %1 in 30 minutes; you can Start it again.").arg(it.key()));
            else
                emit notice(tr("%1 is working on %2, but its status couldn't be set to in-progress: %3. Set it by hand.")
                                .arg(agent, it.key(), m_failed.value(it.key(), tr("the file couldn't be read"))));
            m_failed.remove(it.key());
            it = m_starts.erase(it);
            any = true;
        } else {
            ++it;
        }
    }
    if (any) {
        saveStarts();
        ++m_revision;
        emit changed();
    }
}

void Stories::loadStarts() {
    if (m_config.stateDir.isEmpty())
        return;
    const QString path = m_config.stateDir + "/story-starts.json";
    QFile f(path);
    if (!f.exists())
        return;
    if (!f.open(QIODevice::ReadOnly)) {
        m_startsError = tr("The waiting Starts in %1 couldn't be read (%2): a story master starts now won't go in-progress by itself.").arg(path, f.errorString());
        return;
    }
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &error);
    f.close();
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        QFile::remove(path + ".bad");
        QFile::rename(path, path + ".bad");
        m_startsError = tr("The waiting Starts in %1 couldn't be read (%2; kept as story-starts.json.bad): a story master starts now won't go in-progress by itself.")
                            .arg(path, error.error != QJsonParseError::NoError ? error.errorString() : tr("not an object"));
        return;
    }
    const QJsonObject o = doc.object();
    for (auto it = o.begin(); it != o.end(); ++it)
        if (it.value().isDouble())
            m_starts.insert(it.key().toUpper(), qint64(it.value().toDouble()));
}

bool Stories::saveStarts() {
    if (m_config.stateDir.isEmpty())
        return true;
    QJsonObject o;
    for (auto it = m_starts.cbegin(); it != m_starts.cend(); ++it)
        o.insert(it.key(), double(it.value()));
    QSaveFile f(m_config.stateDir + "/story-starts.json");
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(o).toJson(QJsonDocument::Compact)) < 0 || !f.commit()) {
        emit notice(tr("The waiting Start couldn't be saved (%1); it is forgotten if the app restarts.").arg(f.errorString()));
        return false;
    }
    return true;
}
