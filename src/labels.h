#pragma once

#include <QHash>
#include <QString>

// Titles the user gave cards (v0.6.4): agent -> label, in the app's own
// <state>/labels.json, saved atomically. Only the label shown changes; the
// agent's name (card id, file names, herdr agent name) never does. A saved
// label wins over the card's "label", which master keeps writing.
class Labels {
public:
    explicit Labels(const QString &file);
    QString get(const QString &agent) const { return m_labels.value(agent); }
    QHash<QString, QString> all() const { return m_labels; }
    // Sets (or, with "", removes) a label and saves. False with `error` set
    // if it can't be saved; then nothing changes.
    bool set(const QString &agent, const QString &label, QString *error = nullptr);
    // A title as typed: one line, trimmed; "" if there is nothing left.
    static QString clean(const QString &typed);
    // Why labels.json couldn't be used ("" if it was fine or absent). The
    // first save then keeps the old file as labels.json.bad.
    QString loadError() const { return m_loadError; }

private:
    QString m_file;
    QHash<QString, QString> m_labels;
    QString m_loadError;
};
