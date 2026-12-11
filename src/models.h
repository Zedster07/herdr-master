#pragma once

#include <QString>
#include <QStringList>

// Which Claude model an agent starts with (PROTOCOL.md section 28). The same
// rules as kit/master/team/agent-model.py: the role's "model" in team.json,
// risky work on opus, anything else (no team, no role, a typo, Fable) opus.
// Only the user picks Fable, in the app's model picker. Models are only ever
// set with `--model` at start: nothing here writes Claude Code's settings.
namespace Models {
// opus, sonnet or haiku: never anything else.
QString forAgent(const QString &teamFile, const QString &agent, bool risky = false);
// What the user may pick in a dialog: the automatic ones and fable.
bool userMayPick(const QString &model);
// `agent start <agent> … -- --model <m> [--resume <session>] [prompt]`.
// The only way the app builds that command: never --continue.
QStringList startArgs(const QString &teamFile, const QString &agent, const QString &kind, const QString &pane,
                      const QString &session, const QString &prompt = {});
}
