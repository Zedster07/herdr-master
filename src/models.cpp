#include "models.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace Models {

static bool automatic(const QString &model) {
    return model == "opus" || model == "sonnet" || model == "haiku";
}

QString forAgent(const QString &teamFile, const QString &agent, bool risky) {
    const QString safe = QStringLiteral("opus");
    if (risky || teamFile.isEmpty())
        return safe;
    QFile file(teamFile);
    if (!file.exists())
        return safe;  // no team: how an install starts
    if (!file.open(QIODevice::ReadOnly)) {
        qWarning("models: can't read %s (%s); %s starts on opus", qPrintable(teamFile),
                 qPrintable(file.errorString()), qPrintable(agent));
        return safe;
    }
    QJsonParseError error;
    const QJsonObject team = QJsonDocument::fromJson(file.readAll(), &error).object();
    if (error.error != QJsonParseError::NoError) {
        qWarning("models: %s isn't valid JSON (%s); %s starts on opus", qPrintable(teamFile),
                 qPrintable(error.errorString()), qPrintable(agent));
        return safe;
    }
    QString model = team["model_policy"].toObject()["default"].toString(safe);
    for (const auto &r : team["roles"].toArray()) {
        const QJsonObject role = r.toObject();
        if (!agent.isEmpty() && role["agent"].toString() == agent) {
            model = role["model"].toString(model);
            break;
        }
    }
    model = model.trimmed().toLower();
    if (!automatic(model)) {
        qWarning("models: '%s' for %s is not allowed automatically; using opus", qPrintable(model), qPrintable(agent));
        return safe;
    }
    return model;
}

bool userMayPick(const QString &model) {
    return automatic(model) || model == "fable";
}

QStringList startArgs(const QString &teamFile, const QString &agent, const QString &kind, const QString &pane,
                      const QString &session, const QString &prompt) {
    QStringList args{"agent", "start", agent, "--kind", kind, "--pane", pane, "--timeout", "120000"};
    QStringList extra;
    // --model is Claude Code's flag; another kind gets only what it did before.
    if (kind == "claude")
        extra << "--model" << forAgent(teamFile, agent);
    if (!session.isEmpty())
        extra << "--resume" << session;
    if (!prompt.isEmpty())
        extra << prompt;
    if (!extra.isEmpty())
        args << "--" << extra;
    return args;
}

}
