#include "background.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <memory>

#include "herdrrun.h"
#include "sessions.h"

namespace {

QByteArray readAll(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QList<qint64> children(qint64 pid, const QString &root) {
    QList<qint64> list;
    const QDir tasks(QString("%1/%2/task").arg(root).arg(pid));
    for (const QString &task : tasks.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        for (const QByteArray &child : readAll(tasks.filePath(task + "/children")).split(' '))
            if (const qint64 c = child.trimmed().toLongLong(); c > 0 && !list.contains(c))
                list << c;
    return list;
}

void collect(qint64 pid, const QString &root, int depth, QStringList *out) {
    if (depth > 4)
        return;
    for (const qint64 child : children(pid, root)) {
        QByteArray cmdline = readAll(QString("%1/%2/cmdline").arg(root).arg(child));
        cmdline.replace('\0', ' ');
        const QString text = QString::fromUtf8(cmdline).trimmed();
        if (text.contains(".claude/shell-snapshots/"))
            *out << Background::describe(text);  // the shell itself; not what it runs
        else
            collect(child, root, depth + 1, out);
    }
}

} // namespace

QStringList Background::shells(qint64 pid, const QString &procRoot) {
    QStringList out;
    if (pid > 0)
        collect(pid, procRoot, 0, &out);
    return out;
}

QString Background::describe(const QString &cmdline) {
    QString command = cmdline;
    const int eval = cmdline.indexOf("eval '");
    if (eval >= 0) {
        command = cmdline.mid(eval + 6);
        const int end = command.lastIndexOf("' < /dev/null");
        if (end >= 0)
            command = command.left(end);
        else if (command.endsWith('\''))
            command.chop(1);
        command.replace("'\\''", "'");
    }
    command = command.simplified();
    static const QRegularExpression leadingCd(R"(^cd\s+("[^"]*"|'[^']*'|\S+)\s*&&\s*)");
    command.remove(leadingCd);
    return command.size() > 100 ? command.left(99) + "…" : command;
}

int Background::footerCount(const QString &screen) {
    static const QRegularExpression count(R"((\d+)\s+shells?\b)");
    int found = -1;
    auto it = count.globalMatch(screen);
    while (it.hasNext())
        found = it.next().captured(1).toInt();  // the last one is the footer
    return found;
}

bool Background::exitDialogShown(const QString &screen) {
    return screen.contains("Background work is running", Qt::CaseInsensitive);
}

BackgroundWatch::BackgroundWatch(const QString &program, const QString &procRoot, QObject *parent)
    : QObject(parent), m_program(program), m_procRoot(procRoot) {
    m_soon.setSingleShot(true);
    m_soon.setInterval(800);
    m_repeat.setInterval(15000);
    connect(&m_soon, &QTimer::timeout, this, &BackgroundWatch::scanNow);
    connect(&m_repeat, &QTimer::timeout, this, &BackgroundWatch::scanNow);
}

void BackgroundWatch::setDelays(int soon, int repeat) {
    m_soon.setInterval(soon);
    m_repeat.setInterval(repeat);
}

void BackgroundWatch::setAgents(const QHash<QString, QString> &panes) {
    m_panes = panes;
    m_soon.start();  // every status event; bursts collapse into one look
}

QHash<QString, int> BackgroundWatch::counts() const {
    QHash<QString, int> counts;
    for (auto it = m_shells.begin(); it != m_shells.end(); ++it)
        if (!it.value().isEmpty())
            counts.insert(it.key(), it.value().size());
    return counts;
}

void BackgroundWatch::scanNow() {
    const int generation = ++m_generation;
    auto found = std::make_shared<QHash<QString, QStringList>>();
    auto known = std::make_shared<QSet<QString>>();
    auto left = std::make_shared<int>(m_panes.size());
    auto finish = [this, generation, found, known] {
        if (generation != m_generation)
            return;
        m_known = *known;
        const bool differs = *found != m_shells;
        m_shells = *found;
        if (counts().isEmpty())
            m_repeat.stop();
        else if (!m_repeat.isActive())
            m_repeat.start();
        if (differs)
            emit changed();
    };
    if (m_panes.isEmpty()) {
        finish();
        return;
    }
    for (auto it = m_panes.begin(); it != m_panes.end(); ++it) {
        const QString agent = it.key(), pane = it.value();
        auto done = [found, known, left, finish, agent](const QStringList &shells, bool answered) {
            if (answered)
                known->insert(agent);
            if (!shells.isEmpty())
                found->insert(agent, shells);
            if (--*left == 0)
                finish();
        };
        HerdrRun::run(this, m_program, {"pane", "process-info", "--pane", pane}, 10000,
            [this, pane, done](bool ok, const QJsonObject &result, const QString &, const QByteArray &) {
                const qint64 pid = ok ? Sessions::claudePid(result) : 0;
                if (pid > 0 && QFileInfo::exists(QString("%1/%2/task").arg(m_procRoot).arg(pid))) {
                    done(Background::shells(pid, m_procRoot), true);
                    return;
                }
                if (!ok) {
                    done({}, false);
                    return;
                }
                // No process tree to read: count from Claude's footer.
                HerdrRun::run(this, m_program, {"pane", "read", pane, "--source", "visible"}, 10000,
                    [done](bool ok, const QJsonObject &, const QString &, const QByteArray &output) {
                        const int n = ok ? Background::footerCount(QString::fromUtf8(output)) : -1;
                        QStringList shells;
                        for (int i = 0; i < n; ++i)
                            shells << QObject::tr("background shell %1").arg(i + 1);
                        done(shells, ok);
                    });
            });
    }
}
