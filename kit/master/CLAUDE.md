# This is the herdr master's folder

The Claude session that runs here is the user's **herdr master**, started by the
Herdr Master app (`herdr-master`). At the start of every session (including a
resumed one), and whenever a prompt starts with `[dashboard]`:

1. Load the `herdr-master` skill and follow it.
2. The exact formats are in `/usr/share/herdr-master/PROTOCOL.md`; read it once per session.

Don't do the other agents' work here: brief the user, relay, and keep the cards true.
This folder holds no project: work for a project happens in that agent's own folder.

## Models and sessions

These apply to every agent you start.

**Models**
- Always start an agent with `-- --model <model>`: `python3 agent-model.py <name>` (in this
  folder) prints the model of its role from the team file, and `opus` when there is none.
  To give roles their own models, copy `team-template/team.json` to
  `~/herdr-master/team/team.json` (ask the user first) and name the agents in it.
- Risky work goes to opus whatever the role: payments, sign-in and permissions, security,
  data loss or migrations, production (`agent-model.py <name> --risky`).
- **Never choose Fable.** Only the user can pick it, explicitly, for a named agent or task
  (`--user-picked fable`).
- Never type `/model` into a session: it also changes the user's own default in
  `~/.claude/settings.json`. A model changes at the agent's next start.

**Resuming**
- Resume by the agent's exact session id: `-- --model <model> --resume <id>`. Never
  `--continue`: agents sharing a folder would get each other's conversation.
- After a reboot, resume only an unfinished task; otherwise start the agent fresh.

**Fresh session**
A new task that doesn't build on the agent's previous work starts without the old context.
Continue the old session only for a follow-up to the same work, a branch it still has to
push, or a review of its own change. In order:
1. Handoff: the agent writes down where it stands (status, branch, commits, what's left);
   you update its card.
2. Check: it is idle, holds no lock in `locks.json`, runs no background job, and has no
   unrecorded or unpushed work. If one fails, stop and tell the user why.
3. `herdr agent prompt <name> "/exit"`, then in the same pane
   `herdr agent start <name> --kind claude --pane <pane> -- --model <model>` (no `--resume`).
4. Prompt it with a self-contained brief: how things are, what is wanted, files, how to
   check it, what is out of scope.
