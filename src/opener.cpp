#include "opener.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QProcess>
#include <QSaveFile>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QCoreApplication>
#include <QStandardPaths>

Opener::Opener(const QString &openersFile, const QString &fallback, const QString &statusDir, QObject *parent)
    : QObject(parent), m_file(openersFile), m_fallback(fallback), m_statusDir(statusDir) {
    // Status files of programs that were still running when we stopped
    // looking: nobody reads them any more.
    QDir dir(m_statusDir);
    for (const QString &name : dir.entryList({"open-*"}, QDir::Files))
        if (QFileInfo(dir.filePath(name)).lastModified().secsTo(QDateTime::currentDateTime()) > 60)
            dir.remove(name);
}

QByteArray Opener::defaultConfig() {
    QJsonObject o;
    for (const char *ext : {".txt", ".json", ".py", ".ts", ".dart", ".yaml", ".yml", ".log"})
        o.insert(ext, QJsonArray{"subl"});
    // Markdown: read it rendered (GitHub style, in a browser app window);
    // Shift-click edits it.
    for (const QString ext : {".md", ".markdown"}) {
        o.insert(ext, QJsonArray{"herdr-master-mdview", "{path}"});
        o.insert("shift+" + ext, QJsonArray{"subl"});
    }
    return QJsonDocument(o).toJson(QJsonDocument::Indented);
}

void Opener::ensureConfig() const {
    if (m_file.isEmpty() || QFileInfo::exists(m_file))
        return;
    QDir().mkpath(QFileInfo(m_file).absolutePath());
    QSaveFile f(m_file);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(defaultConfig());
        f.commit();
    }
}

QJsonObject Opener::readConfig(QString *error) const {
    QFile f(m_file);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error && f.exists())
            *error = f.errorString();
        return {};
    }
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError) {
        if (error)
            *error = tr("%1 at character %2").arg(parse.errorString()).arg(parse.offset);
        return {};
    }
    if (error && !doc.isObject())
        *error = tr("it isn't a JSON object");
    QJsonObject config = doc.object();
    for (auto it = config.begin(); it != config.end(); ++it) {
        if (!error || !error->isEmpty())
            break;
        const QJsonArray argv = it.value().toArray();
        const bool strings = std::all_of(argv.begin(), argv.end(),
                                         [](const QJsonValue &v) { return v.isString() && !v.toString().isEmpty(); });
        if (!it.value().isArray() || argv.isEmpty() || !strings)
            *error = tr("\"%1\" isn't a list of words like [\"program\", \"{path}\"]").arg(it.key());
    }
    return config;
}

QStringList Opener::commandFor(const QString &path, bool shift) const {
    if (m_file.isEmpty())
        return {};
    const QJsonObject config = readConfig(nullptr);
    const QString name = QFileInfo(path).fileName().toLower();
    // The longest matching extension wins (.tar.gz before .gz).
    QString best;
    const QString prefix = shift ? "shift+" : "";
    for (auto it = config.begin(); it != config.end(); ++it) {
        QString ext = it.key().toLower();
        if (!ext.startsWith(prefix) || (!shift && ext.startsWith("shift+")))
            continue;
        ext = ext.mid(prefix.size());
        if (ext.startsWith('.') && name.endsWith(ext) && name.size() > ext.size()
            && ext.size() > best.size() - prefix.size())
            best = it.key();
    }
    if (best.isEmpty())
        return {};
    QStringList argv;
    for (const auto &v : config.value(best).toArray())
        if (!v.toString().isEmpty())
            argv << v.toString();
    return argv;
}

QStringList Opener::withPath(const QStringList &argv, const QString &path) {
    QStringList out;
    bool placed = false;
    for (QString arg : argv) {
        if (arg.contains("{path}")) {
            const QString value = arg.contains("://") ? QString::fromUtf8(QUrl::toPercentEncoding(path)) : path;
            arg.replace("{path}", value);
            placed = true;
        }
        out << arg;
    }
    if (!placed)
        out << path;
    return out;
}

void Opener::open(const QString &what, bool useConfig, bool shift) {
    // A broken openers.json would quietly send everything to xdg-open: say so.
    if (useConfig && !m_file.isEmpty()) {
        QString error;
        readConfig(&error);
        if (!error.isEmpty())
            emit notice(tr("%1: %2. Entries it can't use are skipped (%3 instead).").arg(m_file, error, m_fallback));
    }
    const QStringList configured = useConfig ? commandFor(what, shift) : QStringList{};
    if (!configured.isEmpty())
        launch(resolved(withPath(configured, what)), what, true);
    else
        launch({m_fallback, what}, what, false);
}

QStringList Opener::resolved(QStringList argv, const QString &appDir) {
    // The app's own helpers come with it: beside the binary (build/, or
    // /usr/bin when installed) wins over whatever PATH has, so a build runs
    // its own helper and a stale copy elsewhere can't get in the way.
    // Only the app's own helpers: any other program follows the user's PATH
    // (their ~/.local/bin or mise shims must still win over /usr/bin).
    if (argv.isEmpty() || argv.first().contains('/') || !argv.first().startsWith("herdr-master-"))
        return argv;
    const QString beside = (appDir.isEmpty() ? QCoreApplication::applicationDirPath() : appDir) + "/" + argv.first();
    const QFileInfo info(beside);
    if (info.isFile() && info.isExecutable())
        argv.first() = beside;
    return argv;
}

QVariantMap Opener::hint(const QString &path) const {
    // The program that does the work: what herdr-master-float runs.
    auto name = [](const QStringList &argv) {
        if (argv.isEmpty())
            return QString("xdg-open");
        const QString first = QFileInfo(argv.first()).fileName();
        if (first == "herdr-master-mdview")
            return tr("the rendered view");
        return first == "herdr-master-float" && argv.size() > 1 ? QFileInfo(argv.at(1)).fileName() : first;
    };
    if (QFileInfo(path).isDir())
        return {{"click", QString("xdg-open")}, {"shift", QString()}};
    const QStringList shift = commandFor(path, true);
    return {{"click", name(commandFor(path))}, {"shift", shift.isEmpty() ? QString() : name(shift)}};
}

void Opener::launch(const QStringList &argv, const QString &what, bool fallbackAfter) {
    QDir().mkpath(m_statusDir);
    const QString status = QDir(m_statusDir).filePath("open-" + QUuid::createUuid().toString(QUuid::WithoutBraces));
    // sh runs it and writes its exit status (127: not found); detached, so
    // an editor stays open after the app quits.
    QStringList args{"-c", "f=$1; shift; \"$@\" >/dev/null 2>\"$f.err\"; echo $? > \"$f\"", "sh", status};
    args << argv;
    const QString program = argv.first();
    const QString name = QFileInfo(program).fileName();
    auto failed = [this, name, what, fallbackAfter](const QString &why) {
        if (fallbackAfter) {
            emit notice(tr("%1 %2, so it was opened with %3 instead").arg(name, why, m_fallback));
            launch({m_fallback, what}, what, false);
        } else {
            emit notice(tr("%1 %2: %3 could not be opened").arg(name, why, what));
        }
    };
    if (!QProcess::startDetached("/bin/sh", args)) {
        failed(tr("could not be started"));
        return;
    }
    // Look for the status for up to the grace time: still running then (or
    // done with 0) means it worked.
    auto *timer = new QTimer(this);
    auto *clock = new QElapsedTimer;
    clock->start();
    timer->setInterval(50);
    connect(timer, &QTimer::timeout, this, [=, this] {
        QFile f(status);
        const bool done = f.exists() && f.open(QIODevice::ReadOnly);
        const QByteArray code = done ? f.readAll().trimmed() : QByteArray();
        if (done && code.isEmpty() && clock->elapsed() < m_grace)
            return;  // being written
        if (!done && clock->elapsed() < m_grace)
            return;
        timer->stop();
        timer->deleteLater();
        delete clock;
        // What the program said on stderr: "notice: …" lines are shown
        // whatever the outcome; the last other line is the reason it failed.
        QString said;
        QStringList notices;
        QFile err(status + ".err");
        if (done && err.open(QIODevice::ReadOnly)) {
            for (const QString &line : QString::fromUtf8(err.readAll()).split('\n', Qt::SkipEmptyParts)) {
                if (line.startsWith("notice: "))
                    notices << line.mid(8).trimmed();
                else if (!line.trimmed().isEmpty())
                    said = line.trimmed().left(160);
            }
        }
        for (const QString &n : notices)
            emit notice(n);
        if (done) {
            f.close();
            err.close();
            QFile::remove(status);
            QFile::remove(status + ".err");
        }
        const int exit = code.toInt();
        if (!done || exit == 0) {
            emit opened(argv);
            return;
        }
        // sh's own complaint about a missing program says less than this.
        if (!said.isEmpty() && !(exit == 127 && said.startsWith("sh:")))
            failed(tr("failed (%1)").arg(said));
        else
            failed(exit == 127 ? tr("was not found") : tr("exited with %1").arg(exit));
    });
    timer->start();
}
