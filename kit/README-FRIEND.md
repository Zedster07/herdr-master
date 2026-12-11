# Herdr Master

Herdr Master is a desktop app for running several Claude Code agents at once
without losing track of them. The agents run in **herdr** (a terminal
workspace for coding agents). One Claude session, the **master**, watches all
of them. For each agent it writes a short card: what happened, and what it
needs from you. You answer on the card, and master passes the answer on.

You need Omarchy, and a Claude account that can use Claude Code (Pro, Max, or
an API account).

## Install

In a terminal, run:

```
curl -fsSL https://raw.githubusercontent.com/Zedster07/herdr-master/main/install.sh | bash
```

That downloads the latest release and runs its `install.sh`, then opens the
app. (Got the files some other way? In the folder with them, run
`bash install.sh`.)

It asks for your password when it calls pacman, and does this:

- installs Herdr Master and what it needs (Qt, qrencode, python and the
  rest come from the Arch repositories);
- looks for **herdr**, **Claude Code** and **Tailscale**. Each one you
  already have (any way you installed it) is used as it is. Only the ones
  you don't have are installed, with pacman;
- starts Tailscale's service (`tailscaled`) if it isn't running;
- prints what's left for you: logging in to Claude and to Tailscale, which
  need your own accounts.

To see what it would do without changing anything, add `--dry-run`:
`curl -fsSL https://raw.githubusercontent.com/Zedster07/herdr-master/main/install.sh | bash -s -- --dry-run`.

Without the script, the same by hand:

```
sudo pacman -U ./herdr-master-*-x86_64.pkg.tar.zst   # from the release page
sudo pacman -S --needed herdr claude-code tailscale   # only the ones you don't have
sudo systemctl enable --now tailscaled
```

If something is still missing when the app starts, it says so and offers an
**Install** button.

## First launch

1. Open **Herdr Master** from the app launcher (Super + Space).
2. It sets itself up for you:
   - it makes a folder for master (`~/.local/share/herdr-master/master`), with master's two skills inside it (they're only used by master, not by your other Claude sessions);
   - it starts the herdr server.
3. **Log in to Claude once.** A banner says "Claude Code needs you to log in once". Click **Set up Claude…** and a terminal opens with Claude Code in master's folder:
   - pick a theme, then log in (a browser window opens for it);
   - when Claude asks whether you trust the folder, say **yes**;
   - type `/exit`, then press Enter to close the terminal.

   The banner goes away by itself.
4. Within a few seconds the app starts **master**, a Claude session in a new herdr workspace called "🎩 master". It loads its skill, starts watching your agents, and introduces itself.

If you were already logged in to Claude Code, step 3 may only ask you to
trust master's folder.

## Already have Claude or herdr?

Then the app and install.sh use yours. They never install a second copy,
and never change your own setup.

- **Claude Code, installed any way.** That includes Omarchy's package, npm,
  mise, and the installer in `~/.local/bin`. The app and master use the
  `claude` your terminal finds, with your login. If you're already logged
  in, the only setup step is trusting master's folder once.
  - The Claude **desktop** app isn't Claude Code. If `claude` doesn't work in
    a terminal, install `claude-code`.
- **Tailscale, installed any way.** Yours is used. If its service is off,
  install.sh starts it (only for the pacman package; a Tailscale you installed
  another way is left for you to start). It never logs in or changes your
  Tailscale settings.
- **herdr, installed any way.** That includes Omarchy's package, its own
  installer, and cargo. It needs version 0.9.5 or later: the app shows a
  note if yours is older.
- **herdr already running, with your own workspaces and agents.**
  - The app uses your running server. It never stops or restarts it, and
    never touches your workspaces or agents.
  - It adds one workspace, "🎩 master".
  - It uses herdr's default session. To use another named session, start
    the app with `HERDR_SOCKET_PATH` set to that session's socket (see
    `herdr session list`).
- **You already have an agent named `master`.** The app leaves it alone and
  sends nothing to it. A banner says so. Rename yours
  (`herdr agent rename master <new name>`), and Herdr Master starts its own.
  A workspace of yours called "🎩 master" isn't used either.
- **Your own `~/.claude`.** The app writes nothing in it: your settings,
  skills, `CLAUDE.md` and login stay as they are. Claude Code applies them to
  master too, like to any session. Two things to know:
  - If your settings skip permission prompts (`"defaultMode": "bypassPermissions"`), master skips them too, and the app shows a note.
  - If you have your own skill called `herdr-master` or `agent-naming`, Claude may pick yours over master's. Renaming yours avoids that.

## What to expect

- **Cards.** Each agent gets a card. "Needs you" cards have questions: pick an answer, add a note if you like, and press **Submit** (Ctrl+Enter).
- **Asking master.** Use the message box at the bottom for anything: "start an agent to fix the login bug in ~/code/app", "what's the status of tests?". Its last reply shows under the box.
- **New agent** (header button) asks master to start an agent for a job in a folder.
- **Seeing an agent's terminal.** Run `herdr` in a terminal to see every agent and type to it directly. **Peek** on a card shows the last lines read-only.
- **Permission prompts.** When an agent asks permission to run something, its card turns red and you can **Approve** or **Deny** it there.
- **Master asks before doing anything risky.** See "What master may do without asking" below.
- **After a reboot**, open Herdr Master again. It starts herdr and resumes master's last session, so nothing is lost.
- **Optional extras:**
  - Stories: pick a folder of speckit story files in the Stories view (Ctrl+S).
  - The phone: answer cards from your phone over Tailscale. install.sh installed and started it; the rest needs your Tailscale account, once:
    1. `sudo tailscale up`, and log in with the link it prints;
    2. install Tailscale on the phone and log in with the same account;
    3. `sudo tailscale serve --bg --https=8443 http://127.0.0.1:47615` (the app's 📱 dialog shows this command with a Copy button);
    4. in the app, click 📱, turn the phone on, and pair it with the QR code.
- Press **?** in the app for all the keyboard shortcuts.

## What master may do without asking

Master reads your other agents' output, and that output could contain text
written to mislead it. So its folder (`~/.local/share/herdr-master/master/.claude/settings.json`)
only lets it do these by itself:

| Without asking | What for |
|---|---|
| `herdr agent list`, `get`, `read`, `wait` | see the agents and what they said |
| `herdr agent prompt` | pass your answers and tasks on to an agent |
| `herdr agent start`, `herdr workspace create` | start the agents you ask for |
| `herdr pane list`, `read`, `process-info` | read an agent's screen, find its session |
| `herdr workspace list` | see the workspaces |
| the watcher (`/usr/share/herdr-master/herdr-watch.py`) | notice when an agent finishes |
| read `/usr/share/herdr-master/`, `~/.local/state/herdr-master/`, `~/.claude/sessions/` and `~/.claude/projects/` | the protocol, its own state, the agents' transcripts |
| write its cards (`~/.local/state/herdr-master/cards/`) and `locks.json` | the cards you see |

Everything else asks you first, in master's herdr workspace (answer there, or
with Approve/Deny on master's card). Above all, these always ask, even if you
allowed them elsewhere:

- typing into another terminal: `herdr agent send-keys`, `herdr pane send-keys`,
  `herdr pane send-text` (these could approve another agent's permission prompt);
- running a command in a pane: `herdr pane run`;
- closing or renaming agents, panes, workspaces or tabs;
- changing the app's own settings or the phones paired with it.

## Models and fresh sessions

Every agent the app or master starts gets an explicit model: its role's, from your
team file, else Opus. Risky work (payments, sign-in, security, data loss, production)
gets Opus. Fable is used only when you pick it yourself in the New agent or New task
window. **New task** on a card starts an agent again without its old conversation,
after it has written down where it stands. An example team file with a model per
role is in master's folder, `team-template/team.json`.

One thing to know: `herdr agent start` runs without asking and passes its
arguments on to Claude, so master could start an agent with flags you wouldn't
pick yourself (such as one that skips that agent's permission prompts). If
you'd rather approve every new agent, move the `herdr agent start` line from
`allow` to `ask` in that file. You can edit it to allow more or less; your
version is kept on updates.

## What it writes in your home folder

- `~/.local/state/herdr-master/`: cards, the messages you sent, drafts.
- `~/.local/share/herdr-master/`: master's folder (its instructions, permissions and skills), and a record of the files the app installed. If you edit one of master's files, your version is kept on updates.
- Claude Code itself writes its login and the folder trust in `~/.claude.json` and `~/.claude/`, as it always does.
- `~/.config/herdr-master/settings.json`, once you pick a Stories folder.

The app never changes your Claude Code settings, your skills or your other projects.

## If something's off

- **"herdr server not running"**: click **Start herdr server** in the banner.
- **Master didn't start**: the banner says why. Click **Retry**.
  - If Claude Code was still asking something (login, trusting the folder), use **Set up Claude…** again first.
- **Starting over**: quit the app, then:
  - delete `~/.local/state/herdr-master` and `~/.local/share/herdr-master`;
  - close the "🎩 master" workspace in herdr;
  - open the app again.
- **Uninstall**: run `sudo pacman -R herdr-master`. The folders above stay until you delete them. herdr, Claude Code and Tailscale stay installed: remove them separately if you want.
