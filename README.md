# Herdr Master

![Herdr Master](docs/screenshot.png)

One card per herdr agent, with master's briefing of its last run and the
questions master is waiting on. Answer with a click or a number key; every
answer goes to master, never to the agent directly. When many agents report
at once, nothing scrolls away and nothing you type is lost.

## Install

On Omarchy (or Arch with Hyprland), one command:

```sh
curl -fsSL https://raw.githubusercontent.com/Zedster07/herdr-master/main/install.sh | bash
```

It downloads the latest release's package (checksum-verified), installs it and
its dependencies with pacman, adds **herdr**, **Claude Code** and **Tailscale**
only if you don't already have them (any way you installed them), starts
`tailscaled`, and opens the app. On first launch the app sets up master's
folder and the herdr server, and a banner walks you through logging in to
Claude once. Run the same command again to update.

Options go after `bash -s --`: `--from-source` builds the package locally
with makepkg instead of downloading it, `--dry-run` only says what it would
install, `--no-launch` doesn't open the app. [kit/README-FRIEND.md](kit/README-FRIEND.md)
explains first launch, using your existing Claude/herdr setup, and answering
from your phone.

You need a Claude account that can use Claude Code (Pro, Max, or API).

It implements the dashboard side of PROTOCOL.md (`/usr/share/herdr-master/PROTOCOL.md` once installed):

- **Cards** are read from `~/.local/state/herdr-master/cards/*.json` and
  re-read when master writes them (file watching, no polling). Cards that
  need you come first and are outlined in the accent; the badge counts the
  questions you haven't answered yet.
- **Answering is per card.** Picks, notes and images collect as the card's
  draft; **Submit** (or Ctrl+Enter anywhere in the card) sends every answered
  question as one multi-line prompt. Unanswered questions are left out and
  stay open for master.
- **Images**: Ctrl+V a clipboard image (Qt's clipboard, then `wl-paste`) or
  drop image files on any text box. Copies go to `attachments/` in the state
  folder, show as thumbnails with a ✕, and are sent as `image=` lines under
  the answer or message they belong to (PROTOCOL.md 5.2).
- **Dismiss** (PROTOCOL.md 29): ✕ on the card of an agent that isn't running
  puts it away after a confirm. The card file stays, the side panel lists it
  with **Show again**, and it comes back by itself if the agent runs again.
- **Projects** (PROTOCOL.md 30, 31): one `project.json` per folder in
  `~/herdr-master/projects/` adds a bar under the header (Ctrl+0: all
  projects, Ctrl+1..9: one). Each project has its own board of its agents and
  its own master: what you answer or type goes to that project's master. The
  overview shows each project's master, agents, open questions and links.
- **HQ plugin** (PROTOCOL.md 32, off by default; the menu entry appears once
  `settings.json` has an `"hq"` object): turn it on in the menu
  to mirror your answers and card events to company HQ on this PC, with a type
  picker on each question and an HQ badge in the header. HQ being down changes
  nothing else.
- **Close and resume** (PROTOCOL.md 6). ✕ on a card asks first (in red if
  the agent is running), records its Claude session id in `closed.json`,
  interrupts it if busy, sends `/exit`, closes its pane (or its workspace if
  that was the only pane) and tells master `action=closed`. It refuses when
  the session id can't be found, since that session couldn't be resumed.
  Closed sessions are listed in the left panel (Ctrl+B); a click opens a new
  workspace with the same label and folder, runs `claude --resume` under the
  same agent name and tells master `action=resumed`. The panel never lists an
  agent that is open in herdr.
- **Idle workspaces** (PROTOCOL.md 7). The side panel also lists every herdr
  workspace with no agent running. Expand one to see the Claude sessions
  that belong to its folders (its panes' folders, their git roots and
  herdr's own folder for it), found in `~/.claude/projects` and titled from
  the transcript's last AI title, read from the end of the file. Sessions
  open right now and closed sessions are left out. Click one to resume it,
  or **New session here** for a fresh one: the app picks an idle shell in
  the workspace (or splits one), changes to the session's folder, runs
  `herdr agent start` under a name made from the workspace label and tells
  master `action=resumed session=… workspace=…` (or `action=started`).
- **Rows** (v0.5): *Needs you* on top (stopped agents with questions still
  open for you), then *Running* (working or blocked, blocked first),
  *Background running* (idle but with background tasks) and *Idle*. Inside a
  row, cards with open questions come first, then the newest. Each row
  scrolls sideways (mouse wheel over it, the "N more →" / "← N" buttons on its edges, or Tab onto an off-screen card), and
  collapses with a click on its header; that is remembered. Cards change rows
  live, keeping what you're typing and the focus.
- **Links** (PROTOCOL.md 10): files, folders, URLs and commands master lists
  on a card show as chips under the briefing; paths (`/…`, `~/…`) and
  http(s) URLs in the briefing and headline are clickable too. Files and
  folders open with `xdg-open` (Shift-click a file for its folder), URLs only
  if http(s); a localhost URL has a dot that is green while it answers. A
  command is copied, never run. Missing paths are struck through. Nothing
  opens without a click. `HERDR_MASTER_OPENER` replaces `xdg-open`.

### Which program opens a file

`xdg-open` goes by MIME type, and Markdown often comes out as `text/plain`,
whose default may be a terminal editor that shows nothing when started from
the app. So files are first looked up by extension in
`~/.config/herdr-master/openers.json`, written on first run:

```json
{".md": ["herdr-master-mdview", "{path}"], ".markdown": ["herdr-master-mdview", "{path}"],
 "shift+.md": ["subl"], "shift+.markdown": ["subl"],
 ".txt": ["subl"], ".json": ["subl"], ".py": ["subl"], ".ts": ["subl"],
 ".dart": ["subl"], ".yaml": ["subl"], ".yml": ["subl"], ".log": ["subl"]}
```

Each value is the command; the path is appended, or put where an argument
says `{path}` (URL-encoded inside an argument with `://`). A `shift+` entry is
what Shift-click uses; without one, Shift-click opens the file's folder.
Extensions not listed, folders and URLs go to `xdg-open`. Edits apply on the
next click; a broken file is reported, not ignored. If the program isn't
found or fails within 3 s, the file is opened with `xdg-open` instead and a
notice says why; `xdg-open` failing gets a notice too. Your system's MIME
defaults are never changed. The app's own helpers are found beside its
binary first (`build/` or `/usr/bin`), then on `PATH`.

**Markdown** is shown rendered: `herdr-master-mdview` runs
[cmark-gfm](https://github.com/github/cmark-gfm) (tables, strikethrough,
autolinks, task lists; raw HTML left out) into a page styled with the current
Omarchy theme, in `$XDG_RUNTIME_DIR/herdr-master-md/`, and opens it as a
Chromium app window (`omarchy-launch-webapp`); relative links and images
work. Without cmark-gfm it shows the file with `glow` in a floating terminal
(`herdr-master-float`, sized 60% x 80%) and says to install cmark-gfm.
Shift-click opens it in Sublime Text to edit.

To open Markdown in Obsidian instead:

```json
".md": ["obsidian", "obsidian://open?path={path}"]
```

Obsidian only opens files inside one of your vaults, though, and most files
agents write aren't in one, which is why it isn't the default.
`HERDR_MASTER_OPENERS` points the app at another file.
- **A new task for one agent**: every card has a box for anything its
  questions don't offer. Enter sends it to master as
  `[dashboard] general: task for <agent>: <text>` (pasted images ride along),
  and master passes it on. The draft is kept like the others.
- **Background tasks** (PROTOCOL.md 8). Shells an agent's Bash tool left
  running (found in its process tree, or Claude's "N shells" footer) turn an
  idle card amber with a count. ✕ on such an agent lists them in red and
  defaults to Cancel; only after you confirm does the app answer Claude's
  "Background work is running" question with *Exit and stop tasks*. If an
  agent doesn't exit, its registry entry is removed again, the card shows
  why, and master is told `action=close_failed`.
- **Every live agent has a card.** Until master writes one, an agent gets a
  provisional card marked *new*, with its workspace label and title.
- **Answers, actions and messages** are appended to `outbox.jsonl` first, then
  sent with `herdr agent prompt master "…"` in the exact format master parses.
  A failed delivery stays pending and is retried every 10 s, and anything
  undelivered is replayed when the app starts again. The header counts what
  hasn't arrived yet; click it to see the messages.
- **Live status** comes from herdr's socket and recolours a card the moment
  it changes. A running agent (herdr status `working`) gets a green frame,
  tint, top bar, "running" chip and a pulsing dot; a blocked one the same in
  red. Both colours come from the Omarchy theme. If that card also needs you,
  an accent ring inside the frame keeps it obvious. Done is a steady green
  dot; a card whose agent is gone is greyed out.
- **Open in herdr** runs `herdr agent focus <agent>` locally.
- Typed text and multi-choice picks are kept as drafts across card reloads
  and restarts (`dashboard-drafts.json` in the state folder).

## After a reboot

`herdr-server.service` (a systemd user unit in the package) starts herdr's server with the desktop session and restarts it if it crashes; it does nothing when a server is already running. Turn it on once with `systemctl --user enable herdr-server`. If the server isn't running, the app says so with a Start button.

When herdr has no agent named `master`, the app resumes master's last Claude session in a "🎩 master" workspace and tells master (`action=master_resumed`, PROTOCOL.md section 12). Other agents wait in the side panel for you to resume them. `HERDR_MASTER_RESUME_MASTER=0` turns this off.

## Notifications

When a card needs you, or an agent is blocked, a desktop notification says so. For a card, up to three options of its first open question are buttons: clicking one answers exactly as the card would (same outbox, same message to master); clicking the notification shows the window. Several at once come as one notification, and at most one comes every 20 s. None while the app's window has the focus (you see it there) or when 🔔 in the header is turned off (kept in `settings.json`); those count as told. While Do Not Disturb is on (`omarchy-shell notifications isDnd`) they wait, and what's still open goes out together when it ends. A notification that can't be shown (the notification server not up yet) is tried again. Each card question is notified once, also across restarts (`notified.json`); once one question is answered, the card's remaining ones are notified anew. A button never sends anything if the option's words changed since it was shown; a note or images drafted on the card for that question go along with it. `HERDR_MASTER_NOTIFY=0` disables them entirely.

## Staging locks

When master or an agent writes `locks.json` in the state folder (PROTOCOL.md section 13), a banner at the top shows each lock (`🧪 sim run live, staging locked · until 09:47 · 12:30 left (sim)`), counting down. Once a lock's time is up it's greyed for two hours and otherwise ignored.

## Blocked prompts, activity and Peek

The app reads what each agent's terminal shows with `herdr agent read` (read-only, one call at a time):

- **Blocked on a permission prompt:** the card shows Claude Code's dialog (the tool, the command or file, the question and its options) with **Approve** and **Deny**. Approve presses `1`, the dialog's first option, and only when that option is a plain "Yes"; Deny presses Esc, which cancels it ("No, and tell Claude what to do differently"). Your click is the consent: nothing is ever pressed on its own, and before any key goes out the screen is read again, so a prompt that changed meanwhile gets nothing ("the prompt changed. Look again."). A prompt the app doesn't recognise (a question form, an MCP request, a first option that isn't a plain Yes) is shown as the end of the screen, to answer in herdr. Read every 3 s while an agent is blocked.
- **Running:** under the chips, Claude's spinner line (`✢ Compiling… · ↓ 1.2k tokens`) and how long it has been at it, read every 5 s while an agent works.
- **Peek** on a card opens a drawer with that agent's last 40 terminal lines, read again every 2 s while it's open. Read-only; Esc closes it.

## Cost per agent

Each card shows tokens and an estimated cost (`$1.20 today · $8.40 session`). They come from the usage fields of the agent's Claude transcript (the same chain as master's last reply below; subagents' transcripts count too), each message once, priced at Anthropic's API list prices per model (input, output, cache writes at 1.25× or 2× input, cache reads). It's an estimate: a Claude subscription bills differently. Models without a known price are left out and named in the chip's tooltip (`+?`). Read again every minute, only what was appended, off the UI thread.

## This PC's share of the weekly limit

The header shows how much of the subscription's **weekly** limit this laptop used today, since local midnight, for example `this PC today: ≈ 7% of weekly`. Other laptops on the same account aren't counted. Click it, or press Ctrl+U, to turn it on. It is **off by default**.

- **On** puts the app in as Claude Code's status line, in `~/.claude/settings.json`. A copy of the file is kept first, and nothing else in it changes. A status line you already had keeps showing: it runs right after. Claude Code passes the account's weekly figure to a status line on every redraw. The app's line writes the figure to `~/.local/state/herdr-master/weekly/` and does nothing else.
- **How the estimate works.** The account figure includes every laptop, so the app calibrates. It takes two readings at least 2 points apart and compares the rise with this PC's own use in between: every Claude transcript on the PC, weighted by model at API list prices. Other laptops only make a rise bigger, so the app takes a high percentile of those ratios. If anything, the figure leans high.
- **Until it's calibrated.** With no rise of the account figure seen yet, it says `calibrating…`. After the first rise it shows `≈ N% of weekly (provisional)`, from the window where this PC explained the most of a rise; with only 1-point rises (the figure moves in whole points), it can be off by half or double. A first guess over 100% isn't shown. After 5 windows within 4 weeks, `(provisional)` goes and a high percentile of them is used. The tooltip starts with the account's own figure (every laptop) and says how many windows it used.
- **Off** puts the settings file back as it was. If the status line is no longer the app's (you put your own in), it turns off and leaves the file alone, saying so. Backups are kept in the same folder, readable by you only, the last five.

Nothing leaves the PC, and the app asks no server for usage. PROTOCOL.md section 26 has the details.

## While you were away

After 10 minutes without input in the app, or after the machine slept, the next key press or click brings one card at the top: what finished, what's waiting for you (click a line to go there) and what failed (an agent gone from herdr without being closed here, master not coming back, a delivery that failed, a close that didn't go through) since you left. Dismiss removes it. Nothing happened: no card.

## Models and fresh sessions

Every agent the app starts gets `--model`: its role's `"model"` in team.json (`opus`, `sonnet` or `haiku`), and `opus` when there is no team, no role, or anything else, Fable included. The app never uses `/model` and never writes the model in Claude Code's settings. It resumes only by exact session id, never `--continue`.

- **New agent** has a model picker, on the role's model unless you change it. Fable is used only when you pick it there.
- **New task** on a card (fresh session) is refused while the agent works, waits at a prompt, holds a lock or runs background tasks, and says why. Otherwise master is asked to have it hand off, exit it and start it again with only the new task.
- **Start fresh** on a closed session starts that agent without its old conversation (the old one stays in the list).

Rules for master and the resolver (`agent-model.py`) ship in `kit/master/`; PROTOCOL.md section 28.

## New agent

**+ New agent** in the header (Ctrl+N) asks for a job and a folder and sends master `[dashboard] general: new agent: <job> in <folder>` (PROTOCOL.md section 14). Master names the agent and starts it; the app starts nothing itself. An empty folder means your home; a folder that doesn't exist can't be sent.

## Master's questions

Master normally has the header bar, not a card. When `cards/master.json` has questions, they show as a card titled **Master's questions** at the top of "Needs you", answered like any card (`[dashboard] card=master q=…`). That card has no close, rename or task box (PROTOCOL.md section 17).

## Stories

**Stories** in the header (Ctrl+S) lists the speckit stories of a folder you pick (or `HERDR_MASTER_STORIES`). The list shows a priority chip (P0 red, P1 yellow, P2, P3 grey), then id, title, type, status and repos. It's sorted by priority (P0 first, then status, then id) unless you pick id or updated. You can filter by status and by priority (pick several of each, "no priority" included), by type, and with a search over id, title, repo and agent; Enter opens the first match. A story shows its Context, Done when and Log.

- **Set status** changes the `status:` and `updated:` lines and appends `- <date> — <old> → <new>: (from the app) <note>` to the Log. Nothing else in the file changes. `done`, `blocked` and `dropped` need a note, as in the folder's README. INDEX.md is then rebuilt with the folder's own `stories.py reindex`.
- **Priority:** pick P0–P3 in a story, then **Set P…**. Only the `priority:` line changes (added after `status:` if there is none), plus `updated:` and a Log line `- <date> — priority <old> → <new>: (from the app)`.
- The folder is shared with agents working at the same moment. Each write takes the same lock as `stories.py` (`stories/.stories.lock`) and lets go before the reindex. The file is read again before the write, and the write is refused if the file isn't the one you were shown. The file is replaced atomically.
- **Start…** (then confirm) asks master to start an agent for the story: `[dashboard] action=start_story story=<id>` (PROTOCOL.md section 16). Master names and starts it, and puts `"story": "<id>"` in the agent's card. Once that agent is live, the story goes in-progress and the view and list show who is working on it. If no agent shows up within 30 minutes, you can Start it again.
- The app never commits the stories folder to git.

## Team

With a `~/herdr-master/team/team.json` (another file: `"teamFile"` in `~/.config/herdr-master/settings.json`), each card shows its agent's role under the title (`🛠 Internal Tools Engineer · Operations`), and **Team** in the header (Ctrl+T) shows the org chart: the roles by department, who holds each and how that agent is doing, and **Role ↗** to open the role's file (`roles/<id>.md`). Roles nobody holds are greyed as open positions. Click an agent's name to jump to its card on the board (its row opens, scrolls to it, and the card is ringed). The phone page has the same chart under **Team**. Without the file none of this shows. PROTOCOL.md section 19 has the format.

## Tech

When agents propose technology changes with master's `techwatch.py`, **Tech** in the header (Ctrl+E) lists them by agent, with a badge counting those waiting for you. Each request shows what would change (`Jest 29 → Vitest 4`), its kind and effort, why the agent thinks it's good for the company and what it brings, its maturity and risk, and its evidence (links open in the browser, paths like card links). Other agents who back it (`techwatch.py support`) are listed with their notes, and a request filed although it looks like another one says why it isn't a duplicate. Approve, decline, or ask for more info with a note: the app records the decision with `techwatch.py decide` and tells master, who passes it on. **Start research run** in the Tech view asks the agents (all with a team role, or the ones you tick) to look for technology worth proposing now: idle agents at once, busy ones once they're idle (8 hours at most). The header shows who has been asked and who is still waiting. Without the script and its requests none of this shows. PROTOCOL.md sections 20 and 24 have the details.

## Scout

When the scout agent files opportunities with master's `scout.py` (events, competitions, accelerators, grants, investors, programs, perks, calls for startups), **Scout** in the header (Ctrl+O) lists them, soonest deadline first, with a badge counting alerts since you last opened it; those alerts show in a banner at the top. Filter by status (new and interested by default), kind and country (pick one or several; Algeria first, then A to Z, then Online and Unknown, each with its count); each row shows the kind, its countries with their flags, organiser, fit (1-5 dots), the deadline with days left (red under a week), location, cost and source, plus an **unverified** tag when the lead rests on reports rather than the official page. Click a row for the summary, why it fits, eligibility, what we'd get and what it takes, and the links. Mark it Interested, Applied, Dismiss or Done, with a note if you like: the app records it with `scout.py decide` and tells master. **Scan now** asks scout for a scan, queued until it's idle. PROTOCOL.md sections 21 and 23 have the details.

## Decisions

**Decisions** in the header (Ctrl+D) shows the **top 5 decisions** waiting on you, at most one per agent (each agent's most pressing, with "+N more from <agent>" for its others; fewer than 5 rather than two from one agent) (the rest folded under **Later**; questions marked `low` and snoozed ones are always there; questions of one card sharing a `group` count as one, opened to answer each). It draws from: every open card question, every proposed Tech request, and Scout opportunities whose deadline is within 14 days. Most pressing first: blockers, then high, then the rest; within those, the ones keeping more agents idle, then the oldest. Each row shows the agent, the question, how long it has waited, what it blocks, the recommended option and who sits idle. Pick an option (and a note) and **Send answer**: it goes out exactly as the card's Submit would send it, and the card shows the same draft. Tech and Scout rows open that request or opportunity in their own view. The header badge and the window title show the count (red when a blocker is open), and a strip above the cards shows the top one.

**Reminders** keep running with the window closed: `bin/install-reminders` installs `tools/reminders.py` as `~/herdr-master/team/reminders.py` with a systemd user timer that checks every minute. When no agent is working and a decision has waited 30 minutes, a desktop notification names the top three, and again every hour (your choice: 30 min to 4 h) while the stall lasts; a new blocker is told at once. Only between 09:00 and 22:00 unless you change the hours; on/off, the interval and the hours are at the top of the Decisions view. **Snooze** quiets one decision for an hour, for today, or until it changes; it stays listed, last. Nothing goes through an outside service: notify-send on the desktop, and on the phone a browser notification from the open page (tap **Notify me on this phone** in its Decide tab). PROTOCOL.md section 25 has the details.

## Links

**Links** in the header (Ctrl+I) shows what runs on this laptop (from the listening ports; system ports and Claude Code's helpers left out), whether each can be reached over Tailscale and at which address (the one to open from the phone), what `tailscale serve` publishes, this machine and its tailnet peers with their online state, and your saved links (staging sites, dashboards) in `~/.local/state/herdr-master/links.json`, which master and the agents can add to as well. Every entry has a live dot, checked every minute while the view (or the phone's Links tab) is open: a TCP connect or a GET with a short timeout. It only reads: it never runs `tailscale serve`, `funnel` or `up`, opens a port or starts or stops anything.

## The menu

The header keeps only what to read: how many cards need you, the open questions, this PC's share of the weekly limit, and whether everything was delivered. Every view and action is in the menu at the right (☰, or F10): Decisions, Stories, Team, Tech, Scout, Links, New agent, Phone access, desktop notifications, the weekly switch, Look for updates, Update, and the keyboard shortcuts. Rows carry the same badges the buttons had. The ☰ shows the Decisions count, and a dot when something else wants a look: an update, Scout alerts, request files that can't be read, or the phone switched on but not reachable. Arrows move through the menu, Enter picks, Esc or a click outside closes it. The shortcuts (Ctrl+D, Ctrl+S, …) work without opening it.

## Updates from GitHub

**Look for updates** asks GitHub for the latest release of github.com/Zedster07/herdr-master, without an account. The request carries only the app's name and version; nothing about you or this PC. It answers one of three things:
- "Up to date". When this build is newer than the release, as a build of your own can be, it says so and never offers to go back.
- "Update available: X.Y.Z", with the release's notes.
- Why it couldn't tell: offline, GitHub's limit for checks without an account (60 an hour), or no release yet.

The app also checks quietly once a day. When there is an update, a dot shows on ☰ and on the menu row; nothing pops up. A daily check that fails keeps what the last one found.

**Update** downloads the release's `install.sh`, package and checksum into `~/.cache/herdr-master/update-<version>-<time>/`. It takes files only from the project's release downloads. It checks the package against its checksum, then opens a terminal (`xdg-terminal-exec`) running the release's own installer, which checks the package again and asks for your password itself. The app never runs sudo. When the installer finishes, and `/usr/bin/herdr-master` really is the new version, the app offers **Restart now**: it checks the new build starts, then replaces the window. Drafts and the outbox are kept. If this copy runs from somewhere else (a build of your own in `~/.local/bin`), the dialog says the package won't replace it. `HERDR_MASTER_RELEASES_API=` (empty) turns the checks off. `HERDR_MASTER_TERMINAL` names another terminal.

## Answering from the phone

Off until you turn it on with 📱 in the header. It works only over your own Tailscale tailnet, and only while this app runs. Design and threat model: [docs/phone-over-tailscale.md](docs/phone-over-tailscale.md).

1. Install the server part once: `sudo pacman -S qt6-httpserver`, then rebuild (`bin/install-user`).
2. Log in to Tailscale here (`sudo tailscale up`) and on the phone, with the same account.
3. Click 📱 and turn phone access on. The app listens on `127.0.0.1:47615` only, never on another interface. Then, once, run what the dialog shows: `sudo tailscale serve --bg --https=8443 http://127.0.0.1:47615` (without sudo it is refused unless you made yourself the operator with `sudo tailscale set --operator=$USER`). `tailscale serve status` should then say "(tailnet only)". Never use `tailscale funnel` for it: if Funnel is on for that port, the app refuses every request and says so.
4. **Pair a phone**: scan the QR code with the phone's camera within 2 minutes, then name the phone. Each phone gets its own token (30 days, renewed while used). You can revoke it under 📱 at any time.

From the phone you see every card. As on the desktop, picks and notes are a draft (kept on the phone until you send them, and you can still change them), and one **Submit** per card sends all of that card's answers together, as one batch through the same outbox as the desktop's Submit. The whole batch is checked first: if a question changed or was answered meanwhile, nothing is sent and the phone says which. Off by default, and each turned on separately under 📱:
- master's last reply (shown by default);
- free-text messages to master;
- Approve / Deny of permission prompts, after a confirm screen showing the whole prompt;
- Approve / Decline of Tech requests and Scout triage (Interested, Applied, Dismiss), after a confirm screen (0.19). It takes the desktop's own path: the script records it, then master gets the same message as from a click at the desk.

On a phone the page has a bottom tab bar: **Cards**, **Team**, **Tech** and **Scout**. Tap a Tech or Scout row for the details and links. With the Tech and Scout switch on, the row ends with an optional note and the decision buttons, each opening a confirm screen; with it off, the rows are read-only and you decide at the desk. While you type an answer the tab bar steps aside and the answer box and Submit stay above the keyboard.

The phone never sees terminals or Peek, and can't start, close or resume agents. Changes made from a phone are logged in `phone.log` in the state folder, without the answer text.

## Master's last reply

Under the message box, the app shows master's last reply to you, the text it gave at the end of its last finished turn, rendered as Markdown with paths and URLs clickable and listed as link chips. While master works, the previous reply stays, with "master is working…". Click the header to collapse it, drag its top edge to resize it, and Copy puts the Markdown on the clipboard; collapse and height are remembered.

It is read (never written) from master's Claude transcript: the herdr agent named `master` (`HERDR_MASTER_REPLY_AGENT` to change it), its claude pid from `herdr pane process-info`, `~/.claude/sessions/<pid>.json`, then `~/.claude/projects/<cwd>/<session>.jsonl`. Only the end of the file is read, then what's appended. If any step fails, a short notice says which.

## Card titles

Double-click a card's title (or the ✎ that appears on hover) to give it your own title; emoji are fine. Only the label you see changes: the agent keeps its name, so messages to master, card files and herdr's agent stay as they are. Titles are kept in `labels.json` in the state folder and win over master's `label`. Saving one also renames the agent's herdr workspace (when it's that agent's alone) and tells master (`action=renamed`, PROTOCOL.md section 11). ↺ in the field goes back to master's title.

## Keys

| Key | Does |
| --- | --- |
| J / K, or ↓ / ↑ | Next / previous open question, across every card |
| Tab / Shift+Tab | Next / previous question, in card order |
| 1 – 9 | Pick that option on the focused question (again to clear; toggles for multi) |
| ← / → then Space | Move over the options (a white ring), pick or toggle that one |
| T or N | Type a note or answer on the focused question |
| Enter | Submit every drafted answer of the card (on a text question with nothing written: start typing) |
| Enter in a note | Done typing (back to the question) |
| Ctrl+Enter | Submit, also from inside a note |
| Ctrl+V / drop | Attach an image to the box you're typing in |
| / or Ctrl+L | Message master |
| Enter / Shift+Enter | Send / new line in the message box |
| Double-click a card title | Rename the card: Enter saves, Esc cancels, ↺ goes back to master's title |
| Esc | Leave a text box, then the question |
| Ctrl+R | Retry delivery now |
| Ctrl+B | Show or hide idle workspaces and closed sessions |
| Ctrl+N | Ask master for a new agent |
| Ctrl+S | Stories |
| Ctrl+T | Team (with a team.json) |
| Ctrl+E | Tech: the agents' technology requests |
| Ctrl+O | Scout: opportunities to triage |
| Ctrl+D | Decisions: everything waiting on you |
| Ctrl+I | Links: running services, the tailnet, saved links |
| Ctrl+U | This PC's share of the weekly limit: the switch and how it's worked out |
| F10 | The menu: every view and action, Look for updates, Update |
| Esc in Peek | Close the drawer |
| ? | Show every shortcut |
| Q / Ctrl+Q | Quit |

## Sharing it (v0.12)

`kit/build-dist` makes the package for someone else's Omarchy machine, in `~/herdr-master/dist/` with `README-FRIEND.md`. It builds from a clean clone of the committed source. It also puts `install.sh` there (from `kit/install.sh`): it installs the package with pacman, then `herdr`, `claude-code` and `tailscale` only where they have no copy of their own, and starts `tailscaled`. Logging in to Claude and Tailscale is left to the user (it prints the steps).

`kit/publish` puts the committed source on GitHub, and `kit/publish --release` also builds the package and uploads it as release `v<pkgver>` with that installer. The top-level `install.sh` (the curl one-liner) downloads the latest release and runs it. The public repo has its own history: each publish is one commit with exactly HEAD's files. Before pushing, `kit/publish-check` refuses if any committed file, or a file's name, holds a word from `kit/private.json` (not committed: the personal words and PROTOCOL.md's example pairs), a real home path, an email address or one of the generic shapes in `kit/privacy-patterns` (tailnet names, private addresses, token shapes). A binary ships only if `kit/binary-allowlist` names it, and a PNG only without metadata (`kit/png-meta`). Public commits carry the GitHub handle and its noreply address, never the local git identity, and each is checked before the push.

- **What ships:** the app, plus `/usr/share/herdr-master/`: PROTOCOL.md, the watcher, and master's folder (`kit/master/`, with the `herdr-master` and `agent-naming` skills as its project skills in `.claude/skills/`). `kit/make-share` builds that folder. On the author's machine it rewrites PROTOCOL.md's examples into generic ones (pairs in `kit/private.json`), stops the build if any shipped file holds a personal name, a home path or an email address, and refreshes the generic copies in `kit/share/`. Anywhere else (a clone, a `--from-source` build) it ships `kit/share/` as is.
- **First launch of a new user** (no state folder yet at its default place; `--setup` forces it): the app copies master's folder, skills included, into `~/.local/share/herdr-master/master/`, but never over files the user changed. Nothing goes into `~/.claude`. Master's shipped permissions only allow reading and relaying; anything that runs commands or types into a terminal asks. It starts the herdr server, and asks for Claude Code's one-time login and folder trust with **Set up Claude…**. Then it starts the first master in that folder. PROTOCOL.md section 18 has the details.
- **The Stories view** shows nothing until a folder is picked in it. The pick is kept in `~/.config/herdr-master/settings.json`.

## Build, test, install

```sh
bin/build      # qmake6 + make into build/herdr-master
bin/test       # Qt Test suite, offscreen
bin/install    # makepkg -fsi: installs the binary, .desktop entry and icon
```

### Updates without sudo

```sh
bin/build && bin/install-user   # ~/.local/bin, ~/.local/share/{applications,icons,herdr-master}
```

`bin/install-user` installs the build for your user only: `~/.local/bin/herdr-master` (and its two helpers), a `herdr-master.desktop` in `~/.local/share/applications` whose `Exec` is that full path, the icon, and `~/.local/share/herdr-master/build.json`. A running app sees the newer build and shows "Update available" with **Relaunch**, which checks the new build starts, then replaces the window (drafts and the outbox are kept).

**Which one runs:** the launcher (Super + Space) uses the user `.desktop`, so the user build wins there. Typing `herdr-master` in a terminal runs `/usr/bin/herdr-master` (the package), because `~/.local/bin` comes after `/usr/bin` in `PATH`; type `~/.local/bin/herdr-master` for the user build. Both share one state folder and one lock, so only one runs at a time.

**Removing either:** `bin/install-user --uninstall` removes only the user build (the package is used again); `sudo pacman -R herdr-master` removes only the package.

Then launch it from the app launcher (Super + Space, "Herdr Master") or run
`herdr-master`. A second launch focuses the running window instead of opening
another, so the outbox is never delivered twice.

## Testing without bothering master

| Setting | Flag | Environment | Default |
| --- | --- | --- | --- |
| Who receives messages | `--target` | `HERDR_MASTER_TARGET` | `master` |
| State folder (`cards/`, `outbox.jsonl`) | `--state` | `HERDR_MASTER_STATE` | `~/.local/state/herdr-master` |
| herdr binary | | `HERDR_BIN` | `herdr` |
| herdr socket | | `HERDR_SOCKET_PATH` | `~/.config/herdr/herdr.sock` |
| wl-paste | | `HERDR_MASTER_WL_PASTE` | `wl-paste` |
| Claude session files | | `HERDR_MASTER_CLAUDE_SESSIONS` | `~/.claude/sessions` |
| Claude transcripts | | `HERDR_MASTER_CLAUDE_PROJECTS` | `~/.claude/projects` |
| herdr's saved session (read only) | | `HERDR_MASTER_HERDR_SESSION` | `~/.config/herdr/session.json` |

The header shows a **TEST TARGET** badge whenever the target isn't `master`.
`fixtures/cards/` holds made-up cards covering every question kind:

```sh
mkdir -p /tmp/hm && cp -r fixtures/cards /tmp/hm/
HERDR_MASTER_STATE=/tmp/hm HERDR_MASTER_TARGET=some-test-pane build/herdr-master
```
