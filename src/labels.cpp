#include "labels.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

Labels::Labels(const QString &file) : m_file(file) {
    QFile f(m_file);
    if (!f.exists())
        return;
    if (!f.open(QIODevice::ReadOnly)) {
        m_loadError = f.errorString();
        return;
    }
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
        m_loadError = parse.error != QJsonParseError::NoError ? parse.errorString() : QStringLiteral("not a JSON object");
        return;
    }
    const QJsonObject o = doc.object();
    QStringList skipped;
    for (auto it = o.begin(); it != o.end(); ++it) {
        const QString label = clean(it.value().toString());
        if (label.isEmpty())
            skipped << it.key();
        else
            m_labels.insert(it.key(), label);
    }
    if (!skipped.isEmpty())
        m_loadError = QStringLiteral("no usable title for %1").arg(skipped.join(", "));
}

QString Labels::clean(const QString &typed) {
    // One line: a pasted line break or tab becomes a space.
    QString label = QString(typed).replace(QRegularExpression("[\\r\\n\\t]+"), " ").simplified();
    // Long enough for any title, short enough for herdr's sidebar.
    if (label.size() > 80)
        label = label.left(80).trimmed();
    return label;
}

bool Labels::set(const QString &agent, const QString &label, QString *error) {
    QHash<QString, QString> next = m_labels;
    if (label.isEmpty())
        next.remove(agent);
    else
        next.insert(agent, label);
    QJsonObject o;
    for (auto it = next.begin(); it != next.end(); ++it)
        o.insert(it.key(), it.value());
    QDir().mkpath(QFileInfo(m_file).absolutePath());
    // Don't overwrite titles that couldn't be read without keeping a copy.
    if (!m_loadError.isEmpty() && QFile::exists(m_file)) {
        QFile::remove(m_file + ".bad");
        if (!QFile::copy(m_file, m_file + ".bad")) {
            if (error)
                *error = QStringLiteral("couldn't keep a copy of the unreadable %1 first").arg(m_file);
            return false;
        }
    }
    QSaveFile f(m_file);
    if (!f.open(QIODevice::WriteOnly) || f.write(QJsonDocument(o).toJson(QJsonDocument::Indented)) < 0 || !f.commit()) {
        if (error)
            *error = f.errorString();
        return false;
    }
    m_labels = next;
    m_loadError.clear();
    return true;
}
