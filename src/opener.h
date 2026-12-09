#pragma once

#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <QVariantMap>

// Opens a file, folder or URL on a click (PROTOCOL.md 10). Files go to the
// program set for their extension in openers.json ({".md": ["subl"]}, the
// path appended, or put where an argument says {path}; inside an argument
// with "://" it is URL-encoded, for obsidian://open?path={path}). Everything
// else goes to xdg-open. A program that isn't found or exits non-zero within
// 2 s is followed by xdg-open and a notice, so a click never does nothing
// without a word. Programs run detached: they outlive the app.
class Opener : public QObject {
    Q_OBJECT

public:
    Opener(const QString &openersFile, const QString &fallback, const QString &statusDir,
           QObject *parent = nullptr);
    // Writes the defaults if the file isn't there yet.
    void ensureConfig() const;
    static QByteArray defaultConfig();
    // The command for `path` from the config, or empty for xdg-open. With
    // `shift`, the "shift+.ext" entry (Shift-click), or empty if none.
    QStringList commandFor(const QString &path, bool shift = false) const;
    // What a click and a Shift-click on `path` use, by name, for tooltips:
    // {click, shift}; shift is "" when Shift-click opens the folder.
    QVariantMap hint(const QString &path) const;
    // The app's own helpers (herdr-master-*) are looked for beside the app
    // first (build/ or /usr/bin), then on PATH; other programs use PATH.
    static QStringList resolved(QStringList argv, const QString &appDir = {});
    // The parsed file; `error` gets what is wrong with it, if anything.
    QJsonObject readConfig(QString *error) const;
    static QStringList withPath(const QStringList &argv, const QString &path);
    // Starts it; failures arrive as notice(), success as opened().
    void open(const QString &what, bool useConfig, bool shift = false);
    void setGrace(int ms) { m_grace = ms; }

signals:
    void notice(const QString &message);
    void opened(const QStringList &argv);

private:
    void launch(const QStringList &argv, const QString &what, bool fallbackAfter);

    QString m_file;
    QString m_fallback;
    QString m_statusDir;
    int m_grace = 3000;
};
