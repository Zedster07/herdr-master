#include "weekly.h"
#include "costs.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <tuple>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <cmath>

namespace {

// A top-level member of a JSON object, as byte offsets into its text.
struct Member {
    QByteArray key;  // raw, between the quotes
    int keyStart = 0, valueStart = 0, valueEnd = 0;
};

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// Lists the top-level members of a JSON object's text with where they are,
// so one can be replaced or removed without touching the rest. The text
// must already have parsed as an object (QJsonDocument): this only finds
// the positions, it doesn't validate.
bool members(const QByteArray &s, QList<Member> *out, int *open, int *close) {
    const int n = s.size();
    int i = 0;
    auto ws = [&] { while (i < n && isSpace(s[i])) ++i; };
    auto skipString = [&]() -> bool {  // at the opening quote
        for (++i; i < n; ++i) {
            if (s[i] == '\\') {
                ++i;
                continue;
            }
            if (s[i] == '"') {
                ++i;
                return true;
            }
        }
        return false;
    };
    auto skipValue = [&]() -> bool {
        if (i >= n)
            return false;
        if (s[i] == '"')
            return skipString();
        if (s[i] == '{' || s[i] == '[') {
            int depth = 0;
            while (i < n) {
                const char c = s[i];
                if (c == '"') {
                    if (!skipString())
                        return false;
                    continue;
                }
                if (c == '{' || c == '[')
                    ++depth;
                else if ((c == '}' || c == ']') && --depth == 0) {
                    ++i;
                    return true;
                }
                ++i;
            }
            return false;
        }
        const int start = i;  // a number, true, false or null
        while (i < n && s[i] != ',' && s[i] != '}' && s[i] != ']' && !isSpace(s[i]))
            ++i;
        return i > start;
    };
    ws();
    if (i >= n || s[i] != '{')
        return false;
    *open = i++;
    ws();
    if (i < n && s[i] == '}') {
        *close = i;
        return true;
    }
    while (true) {
        ws();
        if (i >= n || s[i] != '"')
            return false;
        Member m;
        m.keyStart = i;
        if (!skipString())
            return false;
        m.key = s.mid(m.keyStart + 1, i - m.keyStart - 2);
        ws();
        if (i >= n || s[i] != ':')
            return false;
        ++i;
        ws();
        m.valueStart = i;
        if (!skipValue())
            return false;
        m.valueEnd = i;
        out->append(m);
        ws();
        if (i < n && s[i] == ',') {
            ++i;
            continue;
        }
        if (i < n && s[i] == '}') {
            *close = i;
            return true;
        }
        return false;
    }
}

const QByteArray kKey = "statusLine";

// The settings as an object, and the statusLine member's index (-1: none).
bool readSettings(const QByteArray &text, QJsonObject *object, QList<Member> *list, int *open, int *close,
                  int *index, QString *why) {
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(text, &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject()) {
        *why = QObject::tr("Claude Code's settings.json isn't a JSON object Herdr Master can read (%1). It was left as it is.")
                   .arg(error.error != QJsonParseError::NoError ? error.errorString() : QObject::tr("not an object"));
        return false;
    }
    *object = doc.object();
    if (!members(text, list, open, close)) {
        *why = QObject::tr("Claude Code's settings.json is laid out in a way Herdr Master can't edit safely. It was left as it is.");
        return false;
    }
    *index = -1;
    for (int k = 0; k < list->size(); ++k) {
        if (list->at(k).key != kKey)
            continue;
        if (*index >= 0) {
            *why = QObject::tr("Claude Code's settings.json has \"statusLine\" twice. It was left as it is.");
            return false;
        }
        *index = k;
    }
    return true;
}

QString shellQuote(const QString &s) {
    QString quoted = s;
    quoted.replace('\'', "'\\''");
    return "'" + quoted + "'";
}

bool parseReading(const QByteArray &line, Weekly::Reading *r) {
    const QJsonObject o = QJsonDocument::fromJson(line).object();
    if (!o["t"].isDouble() || !o["pct"].isDouble())
        return false;
    r->t = o["t"].toInteger();
    r->pct = o["pct"].toDouble();
    r->reset = o["reset"].toInteger();
    return r->t > 0 && r->pct >= 0 && r->pct <= 100;
}

QString sizeText(double pct) {
    // Under 10, one decimal (0.4% is worth seeing); above, whole points.
    return pct < 10 ? QString::number(pct, 'f', 1) : QString::number(qRound(pct));
}

}  // namespace

Weekly::Calibration Weekly::calibrate(QList<Reading> readings,
                                      const std::function<double(qint64, qint64)> &localBetween, qint64 now,
                                      double minRise) {
    Calibration c;
    readings.erase(std::remove_if(readings.begin(), readings.end(),
                                  [now](const Reading &r) { return r.t < now - kWindow || r.t > now; }),
                   readings.end());
    std::stable_sort(readings.begin(), readings.end(), [](const Reading &a, const Reading &b) { return a.t < b.t; });
    // Each session reports the figure of its own last reply, so an idle
    // one redraws with an older, lower figure (or last window's). Within a
    // window the account figure only goes up: a reading below the highest
    // so far, or from an earlier window, is stale and left out.
    {
        QList<Reading> fresh;
        qint64 window = 0, burstStart = 0;
        double top = -1;
        for (const Reading &r : std::as_const(readings)) {
            if (top >= 0 && r.reset < window - 3600)
                continue;  // last window's, from an idle session
            if (top < 0 || r.reset > window + 3600) {
                window = r.reset;  // a new window
                top = r.pct;
            } else if (r.pct < top) {
                continue;
            } else {
                top = r.pct;
                // A burst (every session at once): one reading, the highest.
                if (!fresh.isEmpty() && std::llabs(fresh.last().reset - r.reset) <= 3600 && r.t - burstStart < kBurst) {
                    fresh.last() = r;
                    continue;
                }
            }
            burstStart = r.t;
            fresh << r;
        }
        readings = fresh;
    }
    if (readings.isEmpty())
        return c;
    QList<double> ratios;
    Reading anchor = readings.first();
    for (int k = 1; k < readings.size(); ++k) {
        const Reading &r = readings.at(k);
        const double rise = r.pct - anchor.pct;
        // A new weekly window (it reset, or the figure fell), a gap too
        // long to trust, or no rise yet: start from this reading. Sliding
        // the anchor while nothing moves keeps a pair as short as it can be.
        if (std::llabs(r.reset - anchor.reset) > 3600 || rise < 0.01 || r.t - anchor.t > kMaxGap) {
            anchor = r;
            continue;
        }
        if (rise >= minRise && r.t - anchor.t >= kMinSpan) {
            ratios << localBetween(anchor.t, r.t) / rise;
            anchor = r;
        }
    }
    c.pairs = ratios.size();
    if (ratios.isEmpty())
        return c;
    std::sort(ratios.begin(), ratios.end());
    c.low = ratios.first();
    c.high = ratios.last();
    if (c.pairs < kMinPairs) {
        // Not enough to trust yet: the most this PC explained of any rise.
        c.provisional = c.high;
        return c;
    }
    const int at = std::clamp(int(std::ceil(kPercentile * ratios.size())) - 1, 0, int(ratios.size()) - 1);
    c.perPercent = ratios.at(at);
    for (double r : std::as_const(ratios))
        if (std::abs(r - c.perPercent) <= 0.25 * c.perPercent)
            ++c.nearTop;
    return c;
}

QByteArray Weekly::installStatusLine(const QByteArray &settings, const QByteArray &value, QByteArray *previous,
                                     QString *why) {
    const QByteArray text = settings.trimmed().isEmpty() ? QByteArray("{}\n") : settings;
    QJsonObject before;
    QList<Member> list;
    int open = 0, close = 0, index = -1;
    if (!readSettings(text, &before, &list, &open, &close, &index, why))
        return {};
    QByteArray result;
    previous->clear();
    if (index >= 0) {
        const Member &m = list.at(index);
        *previous = text.mid(m.valueStart, m.valueEnd - m.valueStart);
        result = text.left(m.valueStart) + value + text.mid(m.valueEnd);
    } else if (list.isEmpty()) {
        result = text.left(open + 1) + "\n  \"" + kKey + "\": " + value + "\n" + text.mid(close);
    } else {
        // First, on a line of its own: removing it later gives the same bytes back.
        result = text.left(open + 1) + "\n  \"" + kKey + "\": " + value + "," + text.mid(open + 1);
    }
    // Whatever the text edit did, the file must say exactly this.
    QJsonObject expected = before;
    // (Wrapped in an array, so any JSON value reads, "null" too.)
    expected.insert(QString::fromLatin1(kKey), QJsonDocument::fromJson("[" + value + "]").array().at(0));
    if (QJsonDocument::fromJson(result).object() != expected) {
        *why = QObject::tr("Herdr Master couldn't add its status line to Claude Code's settings.json safely. It was left as it is.");
        return {};
    }
    return result;
}

QByteArray Weekly::uninstallStatusLine(const QByteArray &settings, const QByteArray &installed,
                                       const QByteArray &previous, QString *why, bool *gone) {
    *gone = false;
    QJsonObject before;
    QList<Member> list;
    int open = 0, close = 0, index = -1;
    if (!readSettings(settings, &before, &list, &open, &close, &index, why))
        return {};
    if (index < 0) {
        *gone = true;
        return {};
    }
    const Member &m = list.at(index);
    // Same content, not same bytes: Claude Code rewrites the file in its own layout.
    auto parsed = [](const QByteArray &json) { return QJsonDocument::fromJson("[" + json + "]").array().at(0); };
    if (parsed(settings.mid(m.valueStart, m.valueEnd - m.valueStart)) != parsed(installed)) {
        *why = QObject::tr("The \"statusLine\" in Claude Code's settings.json was changed since Herdr Master put its own in, "
                           "so it was left as it is. Edit it by hand if it should go.");
        return {};
    }
    QByteArray result;
    QJsonObject expected = before;
    if (!previous.isEmpty()) {
        result = settings.left(m.valueStart) + previous + settings.mid(m.valueEnd);
        expected.insert(QString::fromLatin1(kKey), QJsonDocument::fromJson("[" + previous + "]").array().at(0));
    } else {
        if (index + 1 < list.size())
            result = settings.left(m.keyStart) + settings.mid(list.at(index + 1).keyStart);
        else if (index > 0)
            result = settings.left(list.at(index - 1).valueEnd) + settings.mid(m.valueEnd);
        else
            result = settings.left(open + 1) + settings.mid(close);
        expected.remove(QString::fromLatin1(kKey));
    }
    if (QJsonDocument::fromJson(result).object() != expected) {
        *why = QObject::tr("Herdr Master couldn't take its status line out of Claude Code's settings.json safely. It was left as it is.");
        return {};
    }
    return result;
}

QByteArray Weekly::statusLineValue(const QString &binary, const QString &stateDir, const QByteArray &previous) {
    QJsonObject o = QJsonDocument::fromJson(previous).object();
    o["type"] = QStringLiteral("command");
    o["command"] = shellQuote(binary) + " --statusline " + shellQuote(stateDir);
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}


namespace {

// A status line that is this app's recorder (any state folder): chaining
// it would start the recorder from itself, again and again.
bool isRecorder(const QString &command) {
    return command.contains("herdr-master") && command.contains("--statusline");
}

// Writes `data` over `path` only if the file still holds `expected`
// (Claude Code may have saved it meanwhile): "" or why not.
QString replaceIfUnchanged(const QString &path, const QByteArray &expected, const QByteArray &data) {
    QFile now(path);
    QByteArray current;
    if (now.exists()) {
        if (!now.open(QIODevice::ReadOnly))
            return QObject::tr("Can't read %1: %2").arg(path, now.errorString());
        current = now.readAll();
        now.close();
    }
    if (current != expected)
        return QObject::tr("%1 changed while Herdr Master was editing it (Claude Code may have saved it). Nothing was written; try again.").arg(path);
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(data) != data.size() || !out.commit())
        return QObject::tr("Can't write %1: %2").arg(path, out.errorString());
    return {};
}

QString writeFile(const QString &file, const QByteArray &data, bool privateFile = false) {
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly) || out.write(data) != data.size())
        return QObject::tr("Can't write %1: %2").arg(file, out.errorString());
    if (privateFile)
        out.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    if (!out.commit())
        return QObject::tr("Can't write %1: %2").arg(file, out.errorString());
    return {};
}

}  // namespace

QByteArray Weekly::record(const QByteArray &input, const QString &stateDir, qint64 now) {
    // Started by itself (a status line that chains the recorder): stop here.
    if (qEnvironmentVariableIsSet("HERDR_MASTER_IN_STATUSLINE"))
        return {};
    const QString dir = stateDir + "/weekly";
    QStringList errors;
    if (!QDir().mkpath(dir))
        errors << QObject::tr("can't create %1").arg(dir);
    const QJsonObject o = QJsonDocument::fromJson(input).object();
    const QJsonObject seven = o["rate_limits"].toObject()["seven_day"].toObject();
    const double pct = seven["used_percentage"].toDouble(-1);
    if (seven.contains("used_percentage") && (pct < 0 || pct > 100))
        errors << QObject::tr("Claude Code sent a weekly figure Herdr Master doesn't understand: %1")
                      .arg(QString::fromUtf8(QJsonDocument(seven).toJson(QJsonDocument::Compact)));
    else if (errors.isEmpty() && seven["used_percentage"].isDouble()) {
        Reading r{now, pct, seven["resets_at"].toInteger()};
        QFile f(dir + "/readings.jsonl");
        // Many sessions redraw their status line every few seconds: a
        // reading is kept when it differs from the last one, or every ten
        // minutes, so the file stays small.
        // Every session redraws with the figure of its own last reply, so
        // idle ones repeat older, lower figures: a reading is kept when it is
        // the highest of its window so far (the figure only goes up within
        // a window), in a newer window, or ten minutes after the last kept.
        bool keep = true;
        if (f.open(QIODevice::ReadOnly)) {
            if (f.size() > 8192)
                f.seek(f.size() - 8192);
            Reading top;
            bool any = false;
            qint64 lastT = 0;
            for (const QByteArray &line : f.readAll().split('\n')) {
                Reading prev;
                if (!parseReading(line, &prev))
                    continue;
                lastT = std::max(lastT, prev.t);
                if (!any || prev.reset > top.reset + 3600 || (std::llabs(prev.reset - top.reset) <= 3600 && prev.pct >= top.pct)) {
                    top = prev;
                    any = true;
                }
            }
            if (any) {
                if (r.reset < top.reset - 3600 || (std::llabs(r.reset - top.reset) <= 3600 && r.pct < top.pct))
                    keep = false;  // stale
                else if (std::llabs(r.reset - top.reset) <= 3600 && r.pct == top.pct)
                    keep = now - lastT >= 600 || now < lastT;
            }
            f.close();
        }
        if (keep) {
            QJsonObject entry{{"t", r.t}, {"pct", r.pct}, {"reset", r.reset}};
            // Which session reported it (each reports its own last reply's figure).
            if (o["session_id"].isString())
                entry["session"] = o["session_id"].toString();
            const QByteArray line = QJsonDocument(entry)
                                        .toJson(QJsonDocument::Compact) + "\n";
            // One short write in append mode: sessions writing at once
            // don't mix their lines.
            if (!f.open(QIODevice::WriteOnly | QIODevice::Append))
                errors << QObject::tr("can't write %1: %2").arg(f.fileName(), f.errorString());
            else if (f.write(line) != line.size() || !f.flush())
                errors << QObject::tr("can't write %1: %2").arg(f.fileName(), f.errorString());
        }
    }
    // The user's own status line, if they had one, still shows.
    QByteArray out;
    QFile stateFile(dir + "/statusline.json");
    if (!stateFile.open(QIODevice::ReadOnly)) {
        errors << QObject::tr("the switch is off in the app, but Claude Code's settings still run this status line");
    } else {
        QJsonParseError parseError;
        const QJsonObject state = QJsonDocument::fromJson(stateFile.readAll(), &parseError).object();
        if (parseError.error != QJsonParseError::NoError)
            errors << QObject::tr("%1 can't be read (%2), so your own status line, if any, isn't shown")
                          .arg(stateFile.fileName(), parseError.errorString());
        const QByteArray previous = state["previous"].toString().toUtf8();
        const QString command = QJsonDocument::fromJson(previous).object()["command"].toString();
        if (!command.isEmpty() && !isRecorder(command)) {
            QProcess p;
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert("HERDR_MASTER_IN_STATUSLINE", "1");
            p.setProcessEnvironment(env);
            // Only its output is shown, as Claude Code does; a chatty
            // stderr mustn't fill a pipe and stall it.
            p.setStandardErrorFile(QProcess::nullDevice());
            p.start("/bin/sh", {"-c", command});
            if (!p.waitForStarted(5000)) {
                errors << QObject::tr("your own status line didn't start: %1").arg(p.errorString());
            } else {
                p.write(input);
                p.closeWriteChannel();
                if (!p.waitForFinished(10000)) {
                    p.kill();
                    p.waitForFinished(1000);
                    errors << QObject::tr("your own status line took over 10 seconds and was stopped");
                } else {
                    out = p.readAllStandardOutput();
                    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0)
                        errors << QObject::tr("your own status line ended with an error (exit %1)").arg(p.exitCode());
                }
            }
        }
    }
    // The app shows the last problem; a run that went well clears it.
    const QString errorFile = dir + "/recorder-error.txt";
    if (errors.isEmpty()) {
        if (QFile::exists(errorFile) && !QFile::remove(errorFile))
            fprintf(stderr, "herdr-master --statusline: can't remove %s\n", qPrintable(errorFile));
    } else {
        const QString text = QDateTime::fromSecsSinceEpoch(now).toString(Qt::ISODate) + " " + errors.join("; ") + "\n";
        const QString why = writeFile(errorFile, text.toUtf8());
        fprintf(stderr, "herdr-master --statusline: %s%s\n", qPrintable(errors.join("; ")),
                why.isEmpty() ? "" : qPrintable("; and " + why));
    }
    return out;
}

void Weekly::readTranscript(const QString &path, Store *store, qint64 since) {
    Store::File &file = store->files[path];
    auto fail = [&](const QString &why) {
        if (store->errorCount++ == 0)
            store->firstError = why;
    };
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return fail(QObject::tr("can't read %1: %2").arg(path, f.errorString()));
    if (f.size() < file.offset)  // rewritten or cut: from the start
        file = Store::File();
    if (!f.seek(file.offset))
        return fail(QObject::tr("can't read %1: %2").arg(path, f.errorString()));
    // Read in pieces: today's transcripts alone can be a gigabyte.
    while (!f.atEnd()) {
        const QByteArray chunk = f.read(16 << 20);
        if (chunk.isEmpty())
            return fail(QObject::tr("can't read %1: %2").arg(path, f.errorString()));
        QByteArray data = file.partial + chunk;
        file.offset = f.pos();
        const int end = data.lastIndexOf('\n');
        file.partial = end < 0 ? data : data.mid(end + 1);
        if (end < 0)
            continue;
        data.truncate(end);
        qsizetype start = 0;
        while (start < data.size()) {
            qsizetype stop = data.indexOf('\n', start);
            if (stop < 0)
                stop = data.size();
            const QByteArrayView line(data.constData() + start, stop - start);
            start = stop + 1;
            // Only an API call's own line has both, unescaped.
            if (!line.contains("\"type\":\"assistant\"") || !line.contains("\"usage\""))
                continue;
            QJsonParseError parseError;
            const QJsonObject o = QJsonDocument::fromJson(line.toByteArray(), &parseError).object();
            if (parseError.error != QJsonParseError::NoError) {
                ++store->badLines;
                continue;
            }
            const QJsonObject message = o["message"].toObject();
            const QJsonObject usage = message["usage"].toObject();
            if (o["type"].toString() != "assistant" || usage.isEmpty())
                continue;
            const QString model = message["model"].toString();
            if (model.startsWith('<'))
                continue;  // <synthetic>: no API call behind it
            const QDateTime at = QDateTime::fromString(o["timestamp"].toString(), Qt::ISODateWithMs);
            if (!at.isValid()) {
                ++store->badLines;
                continue;
            }
            const qint64 t = at.toSecsSinceEpoch();
            if (t < since)
                continue;
            // One call is written as a line per block, and a resumed or
            // forked session copies earlier ones: each counts once.
            const QString id = message["id"].toString();
            const quint64 key = id.isEmpty() ? quint64(qHash(path + "#" + QString::number(file.offset) + "#" + QString::number(start)))
                                             : quint64(qHash(id + "/" + o["requestId"].toString()));
            if (store->entries.contains(key))
                continue;
            const qint64 input = usage["input_tokens"].toInteger(), output = usage["output_tokens"].toInteger(),
                         read = usage["cache_read_input_tokens"].toInteger();
            qint64 write5m = 0, write1h = 0;
            const QJsonObject creation = usage["cache_creation"].toObject();
            if (creation.contains("ephemeral_5m_input_tokens") || creation.contains("ephemeral_1h_input_tokens")) {
                write5m = creation["ephemeral_5m_input_tokens"].toInteger();
                write1h = creation["ephemeral_1h_input_tokens"].toInteger();
            } else {
                write5m = usage["cache_creation_input_tokens"].toInteger();
            }
            double in = 0, out = 0, rd = 0;
            if (!Costs::price(model, &in, &out, &rd)) {
                store->unknownModels[model.isEmpty() ? QStringLiteral("?") : model] += input + output + read + write5m + write1h;
                store->entries.insert(key, {t, 0});
                continue;
            }
            store->entries.insert(key, {t, (input * in + output * out + read * rd + write5m * in * 1.25 + write1h * in * 2.0) / 1e6});
        }
    }
}

Weekly::Weekly(const Config &config, QObject *parent) : QObject(parent), m_config(config) {
    m_store = std::make_shared<Store>();
    m_enabled = !m_config.stateDir.isEmpty() && QFile::exists(dir() + "/statusline.json");
    m_timer.setInterval(60000);
    connect(&m_timer, &QTimer::timeout, this, &Weekly::refresh);
    connect(&m_watcher, &QFutureWatcher<void>::finished, this, [this] {
        m_reading = false;
        m_readOnce = true;
        takeStore();
        snapshot();
        if (m_again && m_enabled) {
            m_again = false;
            startRead();
        }
        m_again = false;
    });
    if (m_enabled) {
        m_timer.start();
        QTimer::singleShot(0, this, &Weekly::refresh);
    }
    snapshot();
}

Weekly::~Weekly() {
    m_watcher.waitForFinished();
}

QString Weekly::dir() const { return m_config.stateDir + "/weekly"; }

qint64 Weekly::now() const { return m_now > 0 ? m_now : QDateTime::currentSecsSinceEpoch(); }

QString Weekly::setEnabled(bool on) {
    if (on == m_enabled)
        return {};
    if (m_config.claudeSettings.isEmpty() || m_config.stateDir.isEmpty())
        return tr("This copy of the app doesn't know where Claude Code's settings are.");
    if (on && !QFileInfo(m_config.binary).isExecutable())
        return tr("The status line runs the installed app, and %1 isn't there. Install it first (bin/install-user).")
            .arg(m_config.binary);
    // Write through a link (dotfiles) to the file it points at.
    QString path = m_config.claudeSettings;
    if (QFileInfo(path).isSymLink())
        path = QFileInfo(path).canonicalFilePath();
    if (path.isEmpty())
        return tr("%1 is a link to a file that isn't there.").arg(m_config.claudeSettings);
    QByteArray settings;
    QFile f(path);
    const bool existed = f.exists();
    if (existed) {
        if (!f.open(QIODevice::ReadOnly))
            return tr("Can't read %1: %2").arg(path, f.errorString());
        settings = f.readAll();
        f.close();
    }
    if (!QDir().mkpath(dir()))
        return tr("Can't create %1.").arg(dir());
    const QString stateFile = dir() + "/statusline.json";
    QString why;

    if (!on) {
        // What was put in, and what it replaced.
        QFile s(stateFile);
        QJsonObject state;
        if (s.open(QIODevice::ReadOnly))
            state = QJsonDocument::fromJson(s.readAll()).object();
        s.close();
        const QByteArray installed = state["installed"].toString().toUtf8();
        QString note;
        bool gone = false;
        QByteArray result;
        if (installed.isEmpty()) {
            note = tr("Turned off. Herdr Master's record of what it put in is missing, so Claude Code's settings.json was left as it is.");
        } else if (!existed || settings.trimmed().isEmpty()) {
            note = tr("Turned off. Claude Code's settings.json is gone or empty, so there was nothing to put back.");
        } else {
            result = uninstallStatusLine(settings, installed, state["previous"].toString().toUtf8(), &why, &gone);
            if (gone)
                note = tr("Turned off. Claude Code's settings.json no longer had a status line, so it was left as it is.");
            else if (result.isEmpty())
                // Not ours any more (someone put their own in), or a file it
                // can't edit: nothing of ours to undo, so it stays.
                note = tr("Turned off.") + " " + why;
        }
        if (!result.isEmpty()) {
            if (!(why = backup(settings)).isEmpty())
                return why;
            // A file the app created and that is empty again goes.
            if (state["created"].toBool() && QJsonDocument::fromJson(result).object().isEmpty()) {
                QFile again(path);
                if (!again.open(QIODevice::ReadOnly) || again.readAll() != settings)
                    return tr("%1 changed while Herdr Master was editing it (Claude Code may have saved it). Nothing was written; try again.").arg(path);
                again.close();
                if (!QFile::remove(path))
                    return tr("Can't remove %1.").arg(path);
            } else if (!(why = replaceIfUnchanged(path, settings, result)).isEmpty()) {
                return why;
            }
        }
        m_enabled = false;
        m_again = false;
        m_timer.stop();
        if (QFile::exists(stateFile) && !QFile::remove(stateFile))
            note = tr("Turned off, but %1 couldn't be removed: the app will think it's on after a restart. Remove it by hand.").arg(stateFile);
        snapshot();
        return note;
    }

    QByteArray previous;
    // Once to see what's there (its fields are kept), once to put ours in.
    if (installStatusLine(settings, "null", &previous, &why).isEmpty())
        return why;
    QString note;
    const QString previousCommand = QJsonDocument::fromJson(previous).object()["command"].toString();
    if (isRecorder(previousCommand)) {
        // Left over from before (the state folder was reset): ours, not the user's.
        previous.clear();
        note = tr("Turned on. The status line in settings.json was already Herdr Master's own, left over from before; it was replaced.");
    }
    const QByteArray value = statusLineValue(m_config.binary, m_config.stateDir, previous);
    QByteArray ignored;
    const QByteArray result = installStatusLine(settings, value, &ignored, &why);
    if (result.isEmpty())
        return why;
    if (existed && !(why = backup(settings)).isEmpty())
        return why;
    QJsonObject state{{"installed", QString::fromUtf8(value)}, {"settings", path}, {"created", !existed},
                      {"at", QDateTime::fromSecsSinceEpoch(now()).toString(Qt::ISODate)}};
    if (!previous.isEmpty())
        state["previous"] = QString::fromUtf8(previous);
    if (!(why = writeFile(stateFile, QJsonDocument(state).toJson())).isEmpty())
        return why;
    if (!(why = replaceIfUnchanged(path, settings, result)).isEmpty()) {
        if (!QFile::remove(stateFile))
            why += "\n" + tr("And %1 couldn't be removed: remove it by hand.").arg(stateFile);
        return why;
    }
    m_enabled = true;
    // A fresh read, so the first figure isn't from what was read before.
    m_readOnce = false;
    m_timer.start();
    refresh();
    snapshot();
    return note;
}

QString Weekly::backup(const QByteArray &settings) {
    // In the app's own folder, readable by the user only (settings.json
    // may hold tokens), the last five kept. One that is the same as the
    // newest isn't made again.
    QDir d(dir());
    const QStringList old = d.entryList({"claude-settings.*.json"}, QDir::Files, QDir::Name);
    if (!old.isEmpty()) {
        QFile newest(d.filePath(old.last()));
        if (newest.open(QIODevice::ReadOnly) && newest.readAll() == settings)
            return {};
    }
    const QString name = "claude-settings." + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz") + ".json";
    const QString why = writeFile(d.filePath(name), settings, true);
    if (!why.isEmpty())
        return why;
    const QStringList all = d.entryList({"claude-settings.*.json"}, QDir::Files, QDir::Name);
    for (int k = 0; k + 5 < all.size(); ++k)
        QFile::remove(d.filePath(all.at(k)));
    return {};
}

void Weekly::refresh() {
    if (!m_enabled)
        return;
    m_rotateError = rotate();
    startRead();
}

QString Weekly::rotate() {
    const QString current = dir() + "/readings.jsonl";
    if (QFileInfo(current).size() <= (2 << 20))
        return {};
    // Over 2 MB (months of readings): the file starts again and the old
    // one is kept (rename(2) replaces the previous old one in one step). A
    // reading written meanwhile goes to one file or the other.
    if (::rename(QFile::encodeName(current).constData(), QFile::encodeName(dir() + "/readings.old.jsonl").constData()) != 0)
        return tr("Can't start a new readings file: %1").arg(QString::fromLocal8Bit(strerror(errno)));
    return {};
}

void Weekly::startRead() {
    if (m_reading) {
        m_again = true;
        return;
    }
    const qint64 since = now() - kWindow - 86400;
    QStringList work;
    int files = 0;
    QDirIterator it(m_config.projectsDir, {"*.jsonl"}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QFileInfo info = it.nextFileInfo();
        if (info.lastModified().toSecsSinceEpoch() < since)
            continue;
        ++files;
        const auto known = m_store->files.constFind(info.absoluteFilePath());
        if (known == m_store->files.cend() || known->offset != info.size())
            work << info.absoluteFilePath();
    }
    m_files = files;
    if (work.isEmpty()) {
        m_readOnce = true;
        takeStore();
        snapshot();
        return;
    }
    m_reading = true;
    if (!m_readOnce)
        snapshot();  // "reading transcripts…"
    // Until it's done the store is the reader's alone: snapshot() works
    // from the copy takeStore() made after the last read.
    auto store = m_store;
    m_watcher.setFuture(QtConcurrent::run([store, work, since] {
        store->errorCount = 0;
        store->firstError.clear();
        store->badLines = 0;
        for (const QString &path : work)
            readTranscript(path, store.get(), since);
        for (auto e = store->entries.begin(); e != store->entries.end();)
            e = e->t < since ? store->entries.erase(e) : std::next(e);
    }));
}

void Weekly::takeStore() {
    m_entries.clear();
    m_entries.reserve(m_store->entries.size());
    for (const Entry &e : std::as_const(m_store->entries))
        m_entries << e;
    std::sort(m_entries.begin(), m_entries.end(), [](const Entry &a, const Entry &b) { return a.t < b.t; });
    m_sums = QList<double>(m_entries.size() + 1, 0.0);
    for (int k = 0; k < m_entries.size(); ++k)
        m_sums[k + 1] = m_sums[k] + m_entries[k].cost;
    m_unknownTokens = 0;
    for (qint64 tokens : std::as_const(m_store->unknownModels))
        m_unknownTokens += tokens;
    m_badLines = m_store->badLines;
    m_readErrors = m_store->errorCount;
    m_firstReadError = m_store->firstError;
}

void Weekly::snapshot() {
    m_chained.clear();
    QStringList problems;
    QList<Reading> readings;
    int dropped = 0;
    qint64 enabledAt = 0;
    const qint64 t = now();
    if (m_enabled) {
        QFile s(dir() + "/statusline.json");
        QJsonParseError parseError;
        const QJsonObject state = s.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(s.readAll(), &parseError).object() : QJsonObject();
        if (state.isEmpty()) {
            problems << tr("%1 can't be read: turn the switch off and on again.").arg(s.fileName());
        } else {
            m_chained = QJsonDocument::fromJson(state["previous"].toString().toUtf8()).object()["command"].toString();
            enabledAt = QDateTime::fromString(state["at"].toString(), Qt::ISODate).toSecsSinceEpoch();
            // Still ours? Someone (or Claude Code) may have changed it since.
            QFile settings(state["settings"].toString());
            if (!settings.open(QIODevice::ReadOnly)) {
                problems << tr("Claude Code's settings.json can't be read (%1), so the status line may not run.").arg(settings.errorString());
            } else {
                const QJsonValue current = QJsonDocument::fromJson(settings.readAll()).object()["statusLine"];
                if (current.toObject() != QJsonDocument::fromJson(state["installed"].toString().toUtf8()).object())
                    problems << tr("Claude Code's settings.json no longer runs Herdr Master's status line, so no new readings come in. "
                                   "Turn the switch off (it leaves the file as it is) and on again to put it back.");
            }
        }
        if (!QFileInfo(m_config.binary).isExecutable())
            problems << tr("%1 isn't there any more, so Claude Code's status line fails (and yours with it). Install the app again, or turn this off.")
                            .arg(m_config.binary);
        QFile e(dir() + "/recorder-error.txt");
        if (e.open(QIODevice::ReadOnly))
            problems << tr("The status line last failed: %1").arg(QString::fromUtf8(e.readAll()).trimmed());
        // Readings, and the older file kept when the current one got big.
        for (const QString &name : {QStringLiteral("readings.old.jsonl"), QStringLiteral("readings.jsonl")}) {
            QFile f(dir() + "/" + name);
            if (!f.exists())
                continue;
            if (!f.open(QIODevice::ReadOnly)) {
                problems << tr("Can't read %1: %2").arg(f.fileName(), f.errorString());
                continue;
            }
            for (const QByteArray &line : f.readAll().split('\n')) {
                Reading r;
                if (parseReading(line, &r))
                    readings << r;
                else if (!line.trimmed().isEmpty())
                    ++dropped;
            }
        }
        if (!m_rotateError.isEmpty())
            problems << m_rotateError;
        if (m_readOnce) {
            if (!QFileInfo(m_config.projectsDir).isDir())
                problems << tr("There's no %1, so this PC's use can't be counted.").arg(m_config.projectsDir);
            else if (m_files > 0 && m_entries.isEmpty())
                problems << tr("%n transcripts were read but no Claude calls were found in them: their format may have changed.", "", m_files);
            if (m_readErrors > 0)
                problems << tr("%n transcripts couldn't be read, so this PC's use is counted short. The first: %1", "", m_readErrors)
                                .arg(m_firstReadError);
            if (m_badLines > 0)
                problems << tr("%n transcript lines couldn't be read and were left out.", "", m_badLines);
        }
    } else {
        // Off, but Claude Code still runs the recorder (the state folder
        // was reset): say so, it does nothing useful there.
        QFile settings(m_config.claudeSettings);
        if (!m_config.claudeSettings.isEmpty() && settings.open(QIODevice::ReadOnly)) {
            const QString command = QJsonDocument::fromJson(settings.readAll()).object()["statusLine"].toObject()["command"].toString();
            if (isRecorder(command) && command.contains(shellQuote(m_config.stateDir)))
                problems << tr("Claude Code's settings.json still runs Herdr Master's status line, though this is off. Turn it on and off again to take it out.");
        }
    }
    m_problem = problems.join("\n");

    // This PC's usage as running totals, for any span (a, b].
    auto upTo = [&](qint64 at) {  // usage at or before `at`
        const auto it = std::upper_bound(m_entries.cbegin(), m_entries.cend(), at,
                                         [](qint64 v, const Entry &e) { return v < e.t; });
        return m_sums.value(it - m_entries.cbegin(), 0.0);
    };
    auto between = [&](qint64 a, qint64 b) { return upTo(b) - upTo(a); };

    const QDateTime clock = QDateTime::fromSecsSinceEpoch(t);
    const qint64 midnight = QDateTime(clock.date(), QTime(0, 0)).toSecsSinceEpoch();
    const double today = between(midnight - 1, t);
    Calibration cal = calibrate(readings, between, t);
    // No 2-point rise yet at all: the 1-point ones give a first guess.
    if (cal.pairs == 0) {
        const Calibration small = calibrate(readings, between, t, 1.0);
        if (small.high > 0) {
            cal.provisional = small.high;
            cal.provisionalFromSmallRises = true;
            cal.pairs = small.pairs;
        }
    }

    // Claude was used here for half an hour since it was turned on and
    // still nothing came in: the status line isn't recording.
    if (m_enabled && m_readOnce && enabledAt > 0 && t - enabledAt > 1800 && between(enabledAt, t) > 0
        && std::none_of(readings.cbegin(), readings.cend(), [&](const Reading &r) { return r.t >= enabledAt; }))
        problems << tr("No reading has come in since this was turned on, though Claude was used here. "
                       "Sessions started before may need a restart; on an API key (no subscription) there's no weekly figure.");
    m_problem = problems.join("\n");

    QString state;
    m_todayPercent = 0;
    if (!m_enabled)
        state = QStringLiteral("off");
    else if (!m_readOnce)
        state = QStringLiteral("reading");
    // A first guess over 100% (this PC did little in the only windows)
    // says nothing: keep calibrating rather than show it.
    else if (cal.perPercent <= 0 && (cal.provisional <= 0 || today / cal.provisional > 100))
        state = QStringLiteral("calibrating");
    else if (cal.perPercent <= 0)
        state = QStringLiteral("provisional");
    else
        state = QStringLiteral("ready");

    QStringList lines;
    lines << tr("This PC's Claude use today (since local midnight) as a share of the subscription's weekly limit. "
                "Other laptops on the account aren't counted.");
    // The account's own figure first: it's there from the first reading.
    if (m_enabled && !readings.isEmpty()) {
        // The latest window (resets within an hour count as one), then its
        // highest figure: idle sessions repeat lower ones.
        qint64 latestReset = 0;
        for (const Reading &r : std::as_const(readings))
            if (r.t <= t)
                latestReset = std::max(latestReset, r.reset);
        Reading last;
        last.pct = -1;
        for (const Reading &r : std::as_const(readings))
            if (r.t <= t && r.reset >= latestReset - 3600 && std::tie(r.pct, r.t) > std::tie(last.pct, last.t))
                last = r;
        const QLocale locale;
        lines << tr("Account (every laptop): %1% of weekly as of %2, resets %3.")
                     .arg(sizeText(last.pct),
                          locale.toString(QDateTime::fromSecsSinceEpoch(last.t), QLocale::ShortFormat),
                          last.reset > 0 ? locale.toString(QDateTime::fromSecsSinceEpoch(last.reset), QLocale::ShortFormat)
                                         : tr("(not said)"))
                     + (last.reset > 0 && last.reset < t ? " " + tr("That window has reset since; a new reading comes with the next reply.")
                        : t - last.t > 86400 ? " " + tr("That reading is over a day old.") : QString());
    }
    if (state == "off") {
        m_label = tr("weekly %: off");
        lines << tr("Off. Turn it on to have Claude Code's status line pass the account's weekly figure to the app (Ctrl+U).");
    } else if (state == "reading") {
        m_label = tr("this PC today: reading…");
        lines << tr("Reading this PC's Claude transcripts of the last 4 weeks (the first time can take a minute).");
    } else if (state == "calibrating") {
        m_label = tr("this PC today: calibrating…");
        if (cal.pairs > 0 && cal.provisional > 0)
            lines << tr("Calibrating: the first windows say this PC used over 100% of the weekly limit today, "
                        "which can't be right (other laptops drove those rises), so no figure is shown yet.");
        else if (cal.pairs > 0)
            lines << tr("Calibrating: the account's weekly figure rose %n times, but this PC's transcripts show no use in "
                        "those windows, so its share can't be worked out yet.", "", cal.pairs);
        else
            lines << tr("Calibrating: %1 of %2 windows so far. A window is two readings of the account's weekly figure "
                        "at least %3 points apart within %4 hours, compared with this PC's use in between.")
                         .arg(cal.pairs).arg(kMinPairs).arg(kMinRise).arg(kMaxGap / 3600);
    } else if (state == "provisional") {
        m_todayPercent = today / cal.provisional;
        m_label = tr("this PC today: ≈ %1% of weekly (provisional)").arg(sizeText(m_todayPercent));
        if (cal.provisionalFromSmallRises)
            lines << tr("Provisional: no 2-point rise of the account figure yet, so this uses %n 1-point rise(s). "
                        "The figure moves in whole points, so this could be off by half or double. "
                        "A settled figure needs %1 rises of at least 2 points.", "", cal.pairs).arg(kMinPairs);
        else
            lines << tr("Provisional: from %n window(s) so far; a settled figure needs %1. It uses the window where "
                        "this PC explained the most of a rise, so it may still be off.", "", cal.pairs).arg(kMinPairs);
    } else {
        m_todayPercent = today / cal.perPercent;
        m_label = tr("this PC today: ≈ %1% of weekly").arg(sizeText(m_todayPercent));
        lines << tr("An estimate from %n calibration windows in the last 4 weeks", "", cal.pairs)
                     + tr(" (%1 of them within 25% of it). Each compares a rise in the account's weekly figure with this "
                          "PC's use in between, weighted by model at API list prices. Other laptops only make a rise "
                          "bigger, so if anything the figure leans high.").arg(cal.nearTop);
    }
    if (m_enabled) {
        if (readings.isEmpty()) {
            lines << tr("No reading from Claude Code yet: a session sends one after its next reply "
                        "(on a Pro, Max or Ultra subscription).");
        }
        if (dropped > 0)
            lines << tr("%n readings couldn't be read and were left out.", "", dropped);
        if (m_unknownTokens > 0)
            lines << tr("Left out: %1 tokens of models without a known price.").arg(m_unknownTokens);
        if (!m_chained.isEmpty())
            lines << tr("Your own status line still runs after it: %1").arg(m_chained);
    }
    if (!m_problem.isEmpty())
        lines << m_problem;
    m_details = lines.join("\n");
    m_state = state;
    emit changed();
}
