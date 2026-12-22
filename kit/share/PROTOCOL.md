# Herdr Master ⇄ Dashboard protocol (v1)

Three parties:
- **master**: the Claude Code session named `master` in herdr (pane in workspace "🎩 master"). It reads every agent, writes briefing cards, and relays decisions.
- **agents**: the other herdr agent sessions (for example `docs`, `tests`, `api`, …).
- **dashboard**: the desktop app. Shows one card per agent and lets the user answer. It never talks to agents directly; everything goes through master.

State directory: `~/.local/state/herdr-master/` (below: `$S`).

## 1. Cards: master → dashboard

`$S/cards/<agent>.json`, one file per agent, written atomically by master (write `*.tmp`, then rename). The dashboard watches the folder and re-renders on change. A card whose agent no longer exists in herdr is shown greyed out ("gone").

```json
{
  "v": 1,
  "agent": "api",                       // herdr agent name (unique)
  "label": "🔌 api",                     // workspace label to display
  "pane_id": "wM:p1",
  "topic": "Payments API + retries",    // one line: what this session is about
  "updated_at": "2026-12-03T17:08:00+01:00",
  "seq": 12,                            // increases on every write by master
  "headline": "Retries pass on staging; one timeout left",
  "briefing": "Markdown, 3-10 short lines: what happened in the last run …",
  "state": "needs_you",                 // needs_you | working | waiting | done | info
  "questions": [
    {
      "id": "q-78-47",                  // unique within the card; stable until answered; may come back only after a card without it
      "text": "Raise the timeout to 30 s before the next run?",
      "kind": "single",                 // single | multi | text | confirm
      "type": "decision",               // optional: policy | decision | approval | preference | one-off
      "item": "TICKET-66",          // optional: the work item it is about
      "about": ["infra"],        // optional: names in the HQ map (at most 10)
      "options": [
        {"id": "yes", "label": "Yes, raise it", "recommended": true},
        {"id": "no",  "label": "Leave it at 10 s"}
      ],
      "allow_text": true                // show an extra free-text box with the options
    }
  ],
  "actions": [                          // quick buttons, no question attached
    {"id": "open", "label": "Open in herdr"},           // handled locally: herdr agent focus <agent>
    {"id": "status", "label": "Ask for status", "message": "status of api"}
  ],
  "history": [                          // last few briefings, newest first, max 10
    {"at": "2026-12-03T16:32:00+01:00", "headline": "Retry policy added, first staging run done"}
  ]
}
```

Rules:
- `kind: single` = radio/buttons, one pick. `multi` = checkboxes + Send. `text` = text box only. `confirm` = one primary button (`options[0]`), plus optional Cancel.
- An action with `id: "open"` is local: run `herdr agent focus <agent>` (or `herdr workspace focus` for its workspace). Any other action sends its `message` to master (section 2).
- Questions disappear when master rewrites the card without them. Until then the dashboard marks an answered question "sent, waiting for master" so the user never answers twice by accident.
- `type`, `item`, `about` (v0.2x) are optional and read by the HQ cards feed; the dashboard shows `type` and lets the user change it before answering (HQ plugin spec). An answer carries the type it was given with (`"type"` in each outbox answer item). Old cards and readers ignore them.

## 2. Replies: dashboard → master

Every user input is first **appended** to `$S/outbox.jsonl` (one JSON object per line, never rewritten), then delivered with:

```
herdr agent prompt master "<text>"
```

Message text format (master parses this; keep it exact):

```
[dashboard] card=api q=q-78-47 answer=yes text="and log the slow calls"
[dashboard] card=api action=status
[dashboard] general: <whatever the user typed in the bottom box>
```

- `answer=` holds option ids (comma-separated for `multi`). `text=` is included only if non-empty, quoted, inner quotes escaped as `\"`.
- Outbox line: `{"id": "<uuid>", "at": "<iso>", "card": "api"|null, "q": "q-78-47"|null, "answer": [...], "text": "...", "message": "<exact text sent>", "delivered": true|false, "error": null|"..."}`.
- Delivery: if `herdr agent prompt` fails (master busy, blocked, socket down), keep the line with `delivered:false`, show it as pending, and retry every 10 s until it succeeds. Mark it delivered by appending a new line `{"id": "<same id>", "delivered": true, "at": "..."}` (append-only). Nothing the user types may ever be dropped.
- Master may be mid-turn. `herdr agent prompt` (without `--wait`) is fine then: Claude Code queues the message.

## 3. Live status: herdr → dashboard

The dashboard subscribes itself to herdr's socket (`$HERDR_SOCKET_PATH`, default `~/.config/herdr/herdr.sock`), newline-delimited JSON:

```
{"id":"dash","method":"events.subscribe","params":{"subscriptions":[
  {"type":"pane.created"},{"type":"pane.closed"},{"type":"pane.agent_detected"},
  {"type":"pane.agent_status_changed","pane_id":"wM:p1"}, …one per pane…]}}
```

Events arrive as `{"event":"pane.agent_status_changed","data":{"pane_id":..,"agent_status":"idle|working|blocked|done|unknown","title":..}}`. Use them for the live status dot on each card (working spinner, blocked = red, done = green). On pane.created/closed/agent_detected, re-run `herdr pane list` + `herdr agent list` and resubscribe. Reference implementation: `/usr/share/herdr-master/herdr-watch.py`.

The master session itself (agent `master`) gets a small header bar instead of a card: its live status, plus the count of undelivered outbox lines.

## 4. Clarifications from the v0.1.0 build (2026-12-03)

- A text-only answer (or a note with no option picked) is sent with an empty `answer=`: `[dashboard] card=site q=q-hosting answer= text="the cheapest one"`.
- Only `"` is escaped in `text=`; notes are single-line, `general:` messages may be multi-line.
- Action buttons send `[dashboard] card=<agent> action=<id>` only; master maps the id (e.g. `status` → brief that agent).
- An answered question shows "sent, waiting for master" until master rewrites the card without it; the user can press "Change" to re-answer, so master acts on the latest answer for a given `q`.
- The app also keeps `dashboard-drafts.json` and `dashboard.lock` in `$S`.

## 5. v0.2 changes (2026-12-03, requested by the user)

### 5.1 Card-level Submit (batch answers)
Picking an option no longer sends immediately. Each card collects the user's picks/notes for all its questions as a draft (persisted in `dashboard-drafts.json`, survives restart), and a **Submit** button on the card (Ctrl+Enter when focus is inside the card) sends them all at once. Submit is enabled when at least one question has an answer; unanswered questions are simply left out (master keeps them open). Questions of a submitted batch show "sent, waiting for master" as before.

One batch = ONE `herdr agent prompt master` call whose text is several lines, one per answered question, each in the exact v1 line format:

```
[dashboard] card=api q=q-78-47 answer=yes text="and log the slow calls"
[dashboard] card=api q=q-cache answer=no
```

Outbox: one outbox line per batch, `"answers": [{"q": "...", "answer": [...], "text": "..."}, ...]`, `"message"` = the exact multi-line text sent. Same append-first / retry / delivered-mark rules.

### 5.2 Images
Every text input (question notes and the general box) accepts pasted images (Ctrl+V with an image on the Wayland clipboard: use `wl-paste --list-types` / `wl-paste --type image/png`, or Qt's clipboard) and drag-and-drop of image files. The app saves each one to `$S/attachments/<uuid>.<ext>` (copy, never reference the original), shows a thumbnail chip with a remove ✕ under the input, and on send appends one line per image after the answer/general line it belongs to:

```
[dashboard] general: how can we improve this section?
[dashboard] image=/home/you/.local/state/herdr-master/attachments/2f1c….png
```

Absolute paths only. Master reads them with its file tools. Outbox entries record `"images": ["<abs path>", ...]`.

## 6. v0.3: close cards / resume closed sessions (2026-12-03, requested by the user)

### 6.1 Closed-sessions registry
`$S/closed.json` (owned by the dashboard, written atomically): a list of sessions the user closed from the app, newest first.

```json
[{"agent": "docs", "label": "📚 docs", "topic": "user guide", "headline": "<last card headline>",
  "kind": "claude", "cwd": "/home/you/code/project",
  "session_id": "534d58d7-…", "closed_at": "<iso>"}]
```

The session id comes from the live pane: `herdr pane process-info --pane <pane_id>`, take the foreground process named `claude`, read its pid, then `~/.claude/sessions/<pid>.json` holds `sessionId` (and `cwd`). Capture it immediately before closing. If it can't be found, refuse to close and say why: a session that can't be resumed must not be closed from the app.

### 6.2 Closing a card (✕ on the card)
1. Confirm dialog. If the agent is `working` or `blocked`, the dialog says so in red ("it's running and will be interrupted").
2. Capture the session id (6.1), write the registry entry.
3. Exit Claude: `herdr agent send-keys <agent> ctrl+c` twice if it is working, then `herdr agent prompt <agent> "/exit"`; wait up to 15 s for the pane's agent to go away (`herdr agent get` fails / pane has no agent).
4. Close the topology: if the agent's workspace has only this one pane, `herdr workspace close <workspace_id>`; otherwise `herdr pane close <pane_id>`.
5. Tell master: `[dashboard] card=<agent> action=closed`.
6. The card leaves the grid (its card file stays; master owns it) and appears in the side panel.

### 6.3 Side panel (collapsible, left)
Lists `closed.json` entries (label, topic, last headline, closed time). It only ever contains sessions that are not open: an entry whose agent name is live in herdr is hidden. Clicking an entry resumes it:
1. `herdr workspace create --cwd <cwd> --label "<label>" --no-focus`, then rename tab t1 to the label.
2. `herdr agent start <agent> --kind claude --pane <root_pane> --timeout 120000 -- --resume <session_id>`.
3. On success: remove the entry from `closed.json`, show the card again (live status from the socket), and tell master `[dashboard] card=<agent> action=resumed`.
4. On failure: keep the entry, show the error on it, and close the half-created workspace.
Panel state (collapsed/expanded, width) is remembered. A small count badge shows on the collapsed panel.

The app performs these herdr topology commands itself (an exception to "everything goes through master"), but it still never sends task text to any agent other than master.

## 7. v0.4: idle herdr workspaces + resumable sessions sublist (2026-12-03, requested by the user)

The side panel gets a second section above "Closed sessions": **Idle workspaces** = every herdr workspace that has no live agent in any of its panes (e.g. "website", "my notes", "~"). It refreshes from the herdr socket events (workspace/pane created/closed, agent_detected, status changes).

Each idle workspace entry is expandable into a **sublist of resumable Claude sessions**:
- Candidate folders: every distinct pane `cwd` in that workspace, plus the git root of each (`git -C <cwd> rev-parse --show-toplevel`, if any), plus the workspace's `identity_cwd` from `~/.config/herdr/session.json` (read-only; match by workspace id). Deduplicate.
- Sessions per folder: `~/.claude/projects/<slug>/*.jsonl`, where `<slug>` = the absolute folder path with every char outside `[A-Za-z0-9]` replaced by `-`. Session id = file name without `.jsonl`.
- Title: the last `{"type":"ai-title","aiTitle":…}` line in the file (read the file from the end, files can be 100+ MB; never load whole files). Fallback: first user prompt text, truncated. Also show the last-activity time (file mtime) and the folder.
- Newest first, max 8 per workspace, with "show more".
- **Exclude sessions that are open right now**: the session id of every live claude agent (pane → `herdr pane process-info` → claude pid → `~/.claude/sessions/<pid>.json` → `sessionId`) and every entry in `closed.json` (those already have their own section).
- First row of every sublist: **"New session here"**: starts a fresh claude without `--resume`.

Clicking a session (or "New session here"):
1. Pick the target pane: an agentless pane of that workspace whose cwd equals the session's folder; else the workspace's first agentless pane (the agent then starts in the session's folder via `cd` first: `herdr pane run <pane> "cd '<folder>'"` and wait for the prompt). The pane must be an idle shell at its prompt; if none is, `herdr pane split` one in that workspace with `--cwd <folder> --no-focus`.
2. Agent name = slug of the workspace label (`[a-z][a-z0-9_-]{0,31}`, e.g. "my notes" → `my-notes`, "~" → `home`); if taken, append `-2`, `-3`. The user can rename later.
3. `herdr agent start <name> --kind claude --pane <pane> --timeout 120000 -- --resume <session_id>` (no `--resume` for a new session).
4. On success: the workspace leaves "Idle workspaces"; a **provisional card** appears at once (label = workspace label, topic = session title, headline "resumed, waiting for master's briefing", no questions, live status) until master writes `cards/<name>.json`; tell master `[dashboard] card=<name> action=resumed session=<session_id> workspace=<workspace_id>` (or `action=started` for a new session).
5. On failure (e.g. trust prompt): show the error on the row; leave the pane as it was.

The same provisional card is shown for ANY live agent that has no card file yet, so every running agent always has a card.

## 8. v0.4.1 (2026-12-03): background shells
A live agent has **background shells** when its claude process has child shells started by its Bash tool that outlive the turn (Claude Code shows "· N shells" in its footer, and "N shells still running" after a turn). Detect from the process tree: children/descendants of the claude pid (`herdr pane process-info` → claude pid → `/proc/<pid>/task/*/children`, recursively) whose cmdline contains `.claude/shell-snapshots/`; count = number of such direct `bash -c` children. Fallback: parse "(\d+) shells?" from the pane footer (`herdr pane read --source visible`). Refresh on every status event and every 15 s while an agent has any.
- Card colour: an agent that is idle/done but has background shells gets an **amber** frame/tint and a "N background tasks" badge (theme's yellow/orange, fallback #e0af68). Running green and blocked red still win; a running card shows the badge too.
- Close (✕): if the agent has background shells, the confirm dialog lists them in red and says closing will stop them; default button is Cancel. If the user still confirms and Claude shows its "Background work is running" exit dialog, the app picks "1. Exit and stop tasks" only because the user explicitly confirmed that; otherwise never auto-answer it.
- Bug fix: if the agent does not exit within the timeout, remove the registry entry again (the session is still open), show the error on the card, and tell master `[dashboard] card=<agent> action=close_failed`.

## 9. v0.5.2: per-card new task
Each card has a "New task for <agent>" box. It sends `[dashboard] general: task for <agent>: <text>` (plus image= lines). Master relays the text to that agent as a new task and updates its card.

## 10. v0.6: links on cards (2026-12-03, requested by the user)
Cards get an optional `links` array, written by master from the agent's report: every file, folder, URL or dev server the report mentions that the user may want to open.

```json
"links": [
  {"label": "Plan", "target": "/home/you/code/project/plans/plan.md", "kind": "file"},
  {"label": "Screenshots", "target": "/home/you/Pictures/screenshots/", "kind": "dir"},
  {"label": "Preview site", "target": "http://127.0.0.1:4391/en/", "kind": "url"},
  {"label": "Install v0.5.3", "target": "sudo pacman -U /home/…pkg.tar.zst", "kind": "command"}
]
```
- kinds: `file` (open with `xdg-open`; Shift-click opens the containing folder), `dir` (`xdg-open`), `url` (`xdg-open`; for http://127.0.0.1/localhost URLs, show a small live dot: green if a HEAD/GET answers within 1 s, grey if not, re-checked every 30 s while visible), `command` (never executed: click copies it to the clipboard, with a "copied" toast).
- Render as a "Links" row of chips (icon by kind, label, target as tooltip), between the briefing and the questions. A missing file/dir shows its chip struck through with "not found".
- Also auto-link inside briefing and headline text: absolute paths starting with `/` or `~/` and http(s) URLs become clickable with the same behaviour (backticked or not). Don't double-list ones already in `links`.
- Paths with `~` expand to the user's home. Never open anything automatically, only on click.

## 11. v0.6.4: card titles set by the user (2026-12-04, requested by the user)
The user can retitle a card in the dashboard (double-click the title or its pencil; Enter saves, Esc cancels, an empty title is refused, ↺ resets).
- Only the **display label** changes. The agent's name (the `card=` id, `cards/<agent>.json`, herdr's agent name) never does.
- The dashboard keeps the titles in its own `$S/labels.json` (`{"<agent>": "<label>"}`, written atomically). A saved title wins over the card's `label`; master keeps writing `label` as before, as the fallback. Reset removes the entry.
- On every change (including reset, which sends master's label back) the dashboard sends:
  `[dashboard] card=<agent> action=renamed label="<label>"` (`"` inside escaped as `\"`).
  Master should use that title in its briefings from then on.
- The dashboard also runs `herdr workspace rename <workspace> <label>` so herdr's tabs match, but only when the workspace holds this agent alone. If the agent isn't running, or herdr refuses, the title is kept and a notice says why. A closed session resumes into a workspace with that title.

## 12. v0.7.0: herdr server service and master auto-resume (2026-12-04, requested by the user)
- **Service:** `herdr-server.service` (systemd user unit; shipped in the package as `/usr/lib/systemd/user/herdr-server.service`, enabled with `systemctl --user enable herdr-server`) runs `herdr server` with the graphical session, so panes get `WAYLAND_DISPLAY`. It is skipped cleanly (ExecCondition) when a server already answers, e.g. one started by Omarchy's Hyprland autostart, and restarted on a crash. The socket stays `~/.config/herdr/herdr.sock`.
- **Server down:** the dashboard shows "herdr server not running" with a Start button (`systemctl --user start herdr-server`, else `herdr server` detached). Messages wait in the outbox as always.
- **Master auto-resume:** when herdr is up and has no agent named `master` (checked again after ~10 s, since herdr names agents late), the dashboard resumes master's last Claude session: `workspace create --cwd ~ --label "🎩 master"` (or the existing "🎩 master" workspace if no claude runs there), then `agent start master --kind claude -- --resume <session>`. The session id is the one last seen running (kept in `$S/master-session.json`), else the newest conversation in `~/.claude/projects/<home folder slug>` titled like "Herdr master…". Once per server; on failure a banner says why, with Retry. Other agents are never auto-resumed.
- When it worked, master receives: `[dashboard] action=master_resumed` (no `card=`). Master should re-arm its watchers then.

## 13. v0.8.0: staging locks, desktop notifications (2026-12-04, requested by the user)
- **Staging locks:** `$S/locks.json` (`~/.local/state/herdr-master/locks.json`), written by master or an agent, never by the dashboard. A JSON array (or `{"locks": [...]}`) of:
  `{"id": "tests-2026-12-04-0915", "owner": "tests", "what": "🧪 tests running, staging locked", "until": "2026-12-04T09:47:00+01:00", "created_at": "2026-12-04T09:15:00+01:00"}`.
  `what` is shown as written, followed by `until 09:47 · 12:30 left` and `(owner)`; `until` is ISO 8601 (with an offset, or local time). Write the file atomically (temp file + rename). Clear a lock by removing its entry (or the file) when the run ends. A lock past `until` is ignored and shown greyed for 2 h, then not at all. Entries without `what` or a valid `until` are left out, and the banner names their ids.
- **Desktop notifications:** when a card enters `needs_you` (with an unanswered question) or an agent turns `blocked`, the dashboard shows a desktop notification, unless its window has the focus, Do Not Disturb is on, or the user turned them off. Up to 3 options of the first open single/confirm question are buttons. A click answers exactly as the card's Submit would: the same outbox line and the same `[dashboard] card=<agent> q=<id> answer=<option>` message, so nothing new for master. The same card questions (same question ids) are notified once, also across restarts (`$S/notified.json`); rewriting a card with the same question ids doesn't notify again, new ids do.

## 14. v0.9.0: blocked prompts, activity, Peek, costs, away digest, new agent (2026-12-04, roadmap phase 2)
- **New agent:** the dashboard's New agent form sends master one general message: `[dashboard] general: new agent: <job> in <folder>`. `<job>` is the user's words on one line; `<folder>` is as typed (`~` when left empty) and exists on the machine. Master picks the name and emoji (its naming skill), creates the workspace in that folder, starts the agent with the job, and writes its card as usual. Nothing else is new for master.
- **Approve / Deny on blocked prompts:** the dashboard presses keys in a blocked agent's terminal itself (`herdr agent send-keys <agent> 1` or `esc`), only on the user's click, only for a Claude Code permission dialog whose first option is a plain "Yes", and only after reading the screen again and finding the same prompt. Master gets no message for it; the agent's status moves on as usual. Master and agents should not rely on this to answer for the user.
- **Read-only screen reads:** `herdr agent read` for working agents (every 5 s), blocked agents (every 3 s) and the one in Peek (every 2 s). Transcripts are read (never written) for token counts.

## 15. v0.10.0: answering from the phone over Tailscale (2026-12-04, roadmap phase 3)
- **Nothing new for master** (v0.10.1). On the phone, as on the desktop (section 5.1), picks are a draft per card and one Submit sends every answered question of that card as ONE batch: the same `queueAnswers`, the same outbox line and the same multi-line message (one `[dashboard] card=<agent> q=<id> answer=<option> text="…"` line per question, in the card's question order). A batch is checked whole first and sent whole or not at all. Free-text messages from the phone (opt-in) are ordinary `[dashboard] general: <text>` lines. Master can't tell, and needn't.
- **Approve / Deny from the phone** (opt-in, off by default) uses the same rules as section 14: the dialog's plain "Yes" only, the fingerprint the phone showed, the screen read again first. No message to master.
- The phone never reaches herdr, terminals, Peek, or close/resume/new agent. The app serves it on 127.0.0.1:47615 only, through `tailscale serve` (port 8443), never Funnel. Paired devices are in `$S/phone-devices.json` (hashes only, 0600); `$S/phone.log` records changes made from a phone (no answer text).

## 16. v0.11.0: Stories (2026-12-04, requested by the user)
The dashboard's **Stories** view (header button, Ctrl+S) lists the speckit stories (`S-*.md`) in the folder the user picked in the view (v0.12: none by default, kept as `storiesDir` in `~/.config/herdr-master/settings.json`; `HERDR_MASTER_STORIES` overrides it). It shows id, priority, title, type, status and repos, filtered by status, priority, type and a search. A story's Context, Done when and Log are shown as written.

**What master receives: `[dashboard] action=start_story story=S-0042`.** The user pressed Start on S-0042 and confirmed (two clicks). It is one line, with no `card=`, through the outbox like every other message. The dashboard sends it only for a story that is not `done` or `dropped`, has no live agent on it, and has no Start already waiting.

**What master must do:**
1. Read the story (`stories/S-0042-*.md`, or `python3 stories.py show S-0042` in the stories folder, if it has that tool) and pick the folder or repo from its `repos`.
2. Name and start the agent the usual way (agent-naming skill, workspace, the job = the story: "work on S-0042: <title>; its Context and Done when are in <path>").
3. **Put `"story": "S-0042"` in that agent's card** (`cards/<agent>.json`, a new top-level field). That is how the dashboard learns which agent works on which story. Keep the field on every later write of that card for as long as the agent works on the story. Drop it when it moves on to something else.
4. **Don't change the story's status yourself for the start.** The dashboard does it (it was decided this way so there is one writer for this step). When a card with `"story": "S-0042"` appears and its agent is live in herdr, the dashboard sets the story to `in-progress`, if it isn't already, and appends this to the story's Log:
   `- 2026-12-04 — todo → in-progress: (from the app) agent <agent> started`
   Then it rebuilds INDEX.md with `python3 stories.py reindex`. If the story is already in-progress, it writes nothing.
5. If you can't or won't start it, tell the user as usual. After 30 minutes without such a card, the dashboard drops the waiting Start and the user can press Start again. Nothing is written to the story in that case.

**Priorities (v0.11.1):** `priority:` is P0 (urgent) to P3 (low).
- A missing value, or one that isn't P0–P3, counts as "none": it's sorted last and filtered as "no priority". Case is normalised as in `stories.py` (`p1` is P1).
- The list's default order is priority (P0 first), then status in INDEX.md's group order, then id ascending. The other orders are id (newest first) and updated (last changed first).
- The user can set a priority in the view, written the same way as a status. Only the `priority:` line changes; if there is none, it goes in right after `status:`, where `stories.py` puts it. `updated:` changes too, and one Log line is added: `- <date> — priority <old> → <new>: (from the app)`, with `none` as the old value when there was none.

Later status changes (on-staging, done, …) stay the agents' job, as the stories README says. The user can also change a status in the view:
- Front matter: only the `status:` and `updated:` lines change. If there's no `updated:` line, one is added at the end of the front matter.
- One Log line is appended at the end of the file, in the agents' format: `- <date> — <old> → <new>: (from the app) <note>`. The `(from the app)` marks who wrote it.
- `done`, `blocked` and `dropped` need a note, as in `stories.py`.
- Nothing else in the file changes, and INDEX.md is rebuilt the same way.

**Concurrent writes:** the folder is shared, so the dashboard never overwrites a change it hasn't seen.
- **The lock:** like `stories.py`, the dashboard takes `fcntl.flock(LOCK_EX)` on `stories/.stories.lock` (created if missing) around its re-read, check and write of a story, for both status and priority. It lets go before running `stories.py reindex`, which takes no lock. If the lock is still held after 1.5 seconds (the window waits that long at most), the dashboard writes nothing and says another agent is writing.
- It re-reads the file and refuses if the file differs from the version the user was shown.
- It checks again just before replacing the file. The replace is atomic: a temp file in the same folder, then a rename.
- A refused write changes nothing and says so. The automatic in-progress write re-reads and tries again at the next card update.
- Agents should keep writing with `stories.py`, which takes the same lock and also writes atomically.

The dashboard never commits to git. The README asks for story changes to be committed with the work, so the user or an agent does that.

## 17. v0.11.2: master's own questions (2026-12-04)
Until now `cards/master.json` was never shown: master has the header bar. Now, **whenever `cards/master.json` has questions**, the dashboard shows it as a card titled **"Master's questions"**, at the top of "Needs you", whatever master's live status is.
- Its questions work like any card's: picks are a draft and Submit sends them. The answers come back as the usual `[dashboard] card=master q=<id> answer=<option> text="…"` lines (one batch per Submit, section 5.1). The phone shows and answers it too.
- Use it for anything the user must answer. Questions asked only in master's text reply aren't seen in the app.
- Remove a question from `master.json` once it's answered, as with any card. With no questions left, the card goes away and master is the header bar again. The card's `label` is ignored; the title is always "Master's questions".
- It counts as needing you, whatever `state` master.json says: it adds to the "needs you" count, is notified, and shows on the phone.
- Only `cards/master.json` speaks for master. Another file with `"agent": "master"` is refused and listed as a card error.
- That card has no ✕ (close), no title edit, no task box, and no Approve/Deny for a permission prompt in master's terminal (on the phone too). The backend also refuses to close, rename or task master. Peek works.

## 18. v0.12: shareable install and first-run setup (2026-12-04, requested by the user)
The package (`herdr-master-<ver>-1-x86_64.pkg.tar.zst`) depends on everything the app, its scripts, the watcher and master call (audited in v0.12.3: Qt Quick/Controls/Wayland/HTTP server, `qrencode`, `jq`, `python` (the watcher uses only the standard library), `wl-clipboard`, `libnotify`, `xdg-utils`, `git`, `hyprland`, `xdg-terminal-exec`, `noto-fonts-emoji`). Since v0.12.3 the friend runs one command, `bash install.sh` (beside the package in dist/): it runs `sudo pacman -U` on the package, installs `herdr`, `claude-code` and `tailscale` with `sudo pacman -S --needed` only where no copy is found (same lookup as the app, below; a package missing from the repositories, e.g. herdr without Omarchy's repo, gets a note instead), and `systemctl enable --now tailscaled` when Tailscale is the pacman package and isn't running. It never logs in: `tailscale up`, `tailscale serve` and the Claude login are printed as next steps; `herdr` (0.9.5 or later) and `claude-code` are optdepends since v0.12.2, so a user's own install of either (installer in `~/.local/bin`, cargo, mise, npm) is used rather than shadowed by a second copy in `/usr/bin` (which comes first in Omarchy's PATH) or conflicting with npm's `/usr/bin/claude`. The app looks for each on its PATH, then in `~/.local/bin`, `~/.cargo/bin`, mise's shims and command wrappers, `~/.claude/local`, npm's and bun's folders, then asks the user's interactive shell; a "noherdr"/"missing" banner offers **Install…** (`sudo pacman -S --needed` what's missing) in a terminal. An older herdr, or user settings with `"defaultMode": "bypassPermissions"`, show a non-blocking note. It ships what master needs in `/usr/share/herdr-master/`: `PROTOCOL.md` (a copy of this file without personal details), `herdr-watch.py` (the watcher), and `master/` (master's folder files, with the `herdr-master` and `agent-naming` skills in `master/.claude/skills/`). Nothing of an existing user's state is in it.

**First run, per user** (pacman can't write to `$HOME`). It's on for a user with no `$S` yet (at its default place: a run with `--state` or `HERDR_MASTER_STATE` never sets up), or with `herdr-master --setup`, and remembered in `~/.local/share/herdr-master/setup.json`. An install that existed before v0.12 has no such file and is left exactly as it was.
- **Master's folder:** `master/` is copied to `~/.local/share/herdr-master/master/` (`CLAUDE.md`, `.claude/settings.json`, `.claude/skills/<name>/`). The skills are project skills of that folder: they load in master's session only, and nothing is written under `~/.claude`. A file is written only where it's missing, or where it's still byte-for-byte what the app wrote last time (SHA-256 in `setup.json`), so later versions update it. A file the user edited is kept, and a notice says where the shipped one is. If the shipped files are missing or can't be copied, a banner says so ("files") and no master is started.
- **herdr server:** started if none answers (section 12).
- **Claude Code:** `claude auth status` says whether it's logged in (only its `loggedIn` field is read), and `~/.claude.json` whether master's folder, or a folder above it, is trusted. Until both are true, a banner offers **Set up Claude…**: a terminal running `claude` in master's folder (theme, login, trust the folder, `/exit`). It's checked again every few seconds.
- **The first master:** nothing is started or resumed before Claude Code is logged in and trusts the folder. When herdr has no `master` and there is no session of master's to resume at all (section 12), a new one is started instead of failing: workspace "🎩 master" in `~/.local/share/herdr-master/master`, then `herdr agent start master --kind claude --pane <pane> -- "<prompt>"`, where the prompt says to load the `herdr-master` skill, start the watcher and brief the user. Master's folder `CLAUDE.md` says the same, so it holds after a resume or compaction. When it has started, `$S/master-session.json.started` is written: from then on the newest conversation in master's folder is master's (one from **Set up Claude…**, older than that, never is). From then on it is resumed like any master (section 12).
- **Master's permissions** (`.claude/settings.json`): master reads other agents' screens and transcripts, which can carry text written to mislead it, so only reading, relaying and starting agents run without asking (the user's list): `herdr agent list|get|read|prompt|wait|start`, `herdr pane list|read|process-info`, `herdr workspace list|create`, the watcher, reading this protocol, `$S` and Claude Code's sessions/projects, and editing `$S/cards/**` and `$S/locks.json`. Anything that runs a command or types into a terminal (`pane run`, `send-text`, `send-keys`, `agent send-keys`), closes or renames agents, panes, workspaces or tabs, or edits the app's `settings.json` or `phone-devices.json` always asks the user (an `ask` rule wins over any allow rule). A test checks the shipped file.
- **Stories:** off until the user picks a folder in the view (section 16).
- **Someone else's `master`:** before the app has ever started or resumed master (no `$S/master-session.json` and no `.started` marker), an agent named `master` whose cwd isn't master's folder is the user's own. The app says so in the banner, sends nothing to it (the outbox is held, messages wait in order), never adopts a "🎩 master" workspace it didn't make, and starts its own master when that name is free.

## 19. v0.13: the team (2026-12-07, requested by the user)
The app shows who does what when the user keeps a team file. Optional: without one there is no Team view and no role on the cards (a friend's install starts that way), and no team file ships in the package.
- **File:** `~/herdr-master/team/team.json` unless `~/.config/herdr-master/settings.json` names another as `"teamFile"` (`~/` allowed; a relative path is taken from the home folder); `HERDR_MASTER_TEAM` overrides both (empty: none). A missing file at the default place is silent; one the user named that isn't there gets a notice. A team.json that is removed takes the team with it (cards lose their role, the view closes). Format `{"v": 1, "roles": [{"id", "emoji", "title", "dept", "agent"}]}`, `agent` a herdr agent name or `null` (an open position). A role's file is `roles/<id>.md` beside it. The app only reads these; master (or the user) keeps them. It watches the file, so changes show at once.
- **Checks:** a role needs a `title`, an `id` made of `a-z 0-9 _ -` (it becomes a file name) and an `agent` that is a name or `null`; a repeated id is left out. Left-out roles are named (entry number and id) in a notice and in the view. A file that can't be read or parsed keeps the team shown as it was, with a notice. An agent in two roles: the first names it on its card.
- **Cards:** under the title, `<emoji> <title> · <dept>` of the role whose `agent` is the card's agent.
- **Team view** (header **Team**, Ctrl+T; only with a team): departments in the file's order, each role with its emoji, title, agent and its herdr status (working, blocked, done, idle, or "not running" when herdr has no such agent), and **Role ↗**, which opens the role file. Roles without an agent are greyed: "open position". The agent's name shows its card on the board (v0.13.1: opens the row, scrolls to the card, rings it), or says there is none.
- **Phone:** each card shows its role, and a **Team** section (folded) has the same chart, without the role files' paths.
- **Rows (v0.13.1):** a row wider than the window says so: its scrollbar stays visible, and "N more →" / "← N" on its edges count the cards out of view (a click scrolls a page). Reported by the user: agents in the Team view seemed missing from the board; every card was there, out of view.

## 20. v0.14: tech watch (2026-12-07, requested by the user)
Agents propose technology changes (adopt, upgrade, replace, drop, or a practice) with `~/herdr-master/team/techwatch.py new` (its docstring has the fields). The app shows them in a **Tech** view, and the user approves, declines or asks for more info. Optional: without the script and without requests there is no Tech view (a friend's install), and the package ships neither.
- **Store:** `~/.local/state/herdr-master/techwatch/requests/T-NNNN.json`, one file per request, written atomically by techwatch.py. The app reads `<state folder>/techwatch/requests` (so a test or `--state` run never sees the real one) and never writes there itself. A file is left out, and named in the view, if its `id` isn't `T-<number>` matching the file name, its `agent` isn't a plain name, its `status` isn't proposed / approved / declined / needs-info, or it has no title or technology.
- **Script:** `~/herdr-master/team/techwatch.py`; `HERDR_MASTER_TECHWATCH` overrides (empty: none). Without it the requests can be read but not decided, and the view says so.
- **Tech view** (header **Tech** with a badge counting `proposed` requests, Ctrl+E): requests grouped by agent (emoji, name, role title), newest first. Each shows its title, `current → technology`, kind, effort, scope, the why and the benefit in full, maturity, risk, and its evidence: http(s) links open in the browser, absolute or `~/` paths open the way card links do (section 10), anything else is shown as text. Filter: **Proposed** (the default; it also lists needs-info, as both are undecided), **Approved**, **Declined**, **All**. A request decided while the view is open stays listed until it's closed.
- **Deciding** (proposed or needs-info requests): an optional note, then **Approve**, **Decline** or **Ask for more info** (which needs the note: it's the question). The app runs `python3 ~/herdr-master/team/techwatch.py decide <id> <approve|decline|needs-info> --note=<note>` as an argument list, never through a shell, with the note made one line; `--note=` keeps a note starting with `-` from being read as an option. techwatch.py updates the request and, on approve, adds the technology to the agent's role file under "## Approved stack". If it fails (non-zero exit, can't start, or 20 s without finishing), its error shows on the request and nothing is sent. If it succeeds, this line is appended to `outbox.jsonl` and delivered to master as usual (section 2):

  `[dashboard] tech=<id> agent=<agent> decision=<approve|decline|needs-info> note="<note>"`

  `note` is always present (empty: `note=""`), one line, inner `"` escaped as `\"`. Master relays the decision to the agent. The request shows "sent" if techwatch.py succeeded but the file doesn't show the new status yet, then whether the message is still in the outbox or was delivered.
- **Safeguards:** a request the agent rewrote after the view showed it is refused ("changed since it was shown"), so the user decides what they read. A run whose state folder isn't `~/.local/state/herdr-master` (`--state`, `HERDR_MASTER_STATE`) can't decide unless `HERDR_MASTER_TECHWATCH` names a script for it, since techwatch.py always writes the default store. A decision recorded but not taken by the outbox stays on the request with the reason and **Send to master again**. On quit, a decision being recorded gets 5 s to finish, so it still reaches the outbox. A note typed for a request decided elsewhere is dropped. The Tech badge shows "!" when request files couldn't be read.
- **Decided elsewhere (2026-12-07):** techwatch.py now refuses to re-decide an approved or declined request without `--force` (the app never passes it). If that happens between the app's own check and the script, the script's refusal is shown on the request word for word and nothing is sent.
- **Research run (v0.14.1, requested by the user):** **Start research run** in the Tech view's header asks the agents to look for technology worth proposing now, instead of waiting for the daily timer (which stays as it is). A confirm step lists every agent with a team role except master, all ticked, with its status ("busy: queued until idle", "not running"), and says how many will be prompted now. The app then starts `python3 ~/herdr-master/team/techwatch-daily.py --now --agents a,b,...` (always the ticked agents, so the script never asks one the user didn't see; a ticked agent missing from techwatch's own team.json is named as "not asked"; `HERDR_MASTER_TECHWATCH_DAILY` overrides the script) as an argument list, in its own session (setsid), with stdin from /dev/null and stdout and stderr appended to `techwatch/daily.log`, so it outlives the app. The script prompts idle agents, queues busy ones (working, holding a staging lock, or not ready) and re-checks them every 60 s for up to 8 h; it alone talks to herdr. The app reads `techwatch/run.json` (`{id, started_at, ended_at, state: running|done|gave-up, requested, queued, sent: [{agent, at}], gone}`): while it's running the header shows "Research run: N sent · N queued (names) · N not running" with each sent agent's time, and the button is off; when done or gave-up, a summary with the time, and the button is back. Exit code 3 shows "A research run is already in progress."; any other failure shows the log's lines from that start. A run.json left "running" whose script no longer holds `techwatch/.run.lock` (a reboot) shows as stopped, and a new run can start. The lock held while run.json doesn't show a running run (a run started elsewhere, before its first write) counts as a run going. An error from a start is cleared once a later run shows up. Like decisions, research runs are off in a run with another state folder.
- **Failed prompts (v0.14.2):** run.json may hold `errors` (`{agent: {reason, attempts, at}}`) and `failed` (agents whose prompt failed 3 times while idle). The header shows a queued agent's last error ("bugfix (last error: …)") and "failed: x (reason)"; a finished run with failures is shown in yellow. A run.json without them reads as none.

## 21. v0.15: Scout (2026-12-08, requested by the user)

The scout agent (📡) files opportunities (events, competitions, accelerators, grants, investors, programs, perks, calls for startups) with master's `team/scout.py`; the user triages them in the app's **Scout** tab (Ctrl+O). The app only reads files and runs the two scripts; it makes no network calls.

- **Store (read):** `<state>/scout/opps/O-NNNN.json`, one per opportunity (fields in scout.py's docstring). A file that doesn't parse is read again before it's called unreadable (it may be mid-replace); unreadable or malformed files are listed in the tab, and the header badge shows "!". `verified: false` (the official page couldn't be read; the lead rests on 2+ independent reports) shows an **unverified** tag; missing means true. Only http(s) links open, in the browser; anything else shows as text.
- **List:** soonest deadline first (none last), then best fit. Filters: status (default: new + interested) and kind. Each row: title, kind, org, fit as 1-5 dots, deadline with days left (red under 7 days while new/interested), location, cost, source; expanded: summary, why it fits, eligibility, what we'd get / what it takes, dates, the official page and the evidence.
- **Triage:** Interested, Applied, Dismiss, Done, with an optional note. The app runs `python3 scout.py decide <id> interested|applied|dismiss|done --note=<note>` (an argument list, never a shell; the note on one line; `SCOUT_STATE` set to the folder shown, so a decision lands in the store the user sees). The opportunity's file version must match what was shown, or it's refused ("changed since it was shown"). On success master gets `[dashboard] scout=<id> decision=<decision> note="<note>"` through the outbox; if scout.py fails, its message is shown on the opportunity and nothing is sent. A decision recorded but not queued stays on the row with "Send to master again".
- **Alerts:** `<state>/scout/alerts.jsonl` (`{at, id, title, reason, url}`), appended by scout.py. The **Scout** header button's badge counts alerts newer than the last time the tab was opened; opening it moves them into a banner at the top (newest first; a click shows that opportunity alone) and marks them seen. Seen is kept in the app's own `<state>/dashboard-scout-seen.json` (`{alertsSeenAt, alertsSeen}`: by line count, by time if the file was cut). A half-written last line is read next time.
- **Scan now:** starts `python3 scout-daily.py --now` detached (own session, output appended to `scout/scan.log`); it waits until scout is idle. Exit 3: "A scan is already queued." Other failures show the script's own error lines. The tab shows `scan.json`'s manual state (queued until scout is idle, with the last try's error; sent at …; failed: …; gave up: …) and the last daily scan date. `queued` with nothing holding `scout/.scan.lock` reads as stopped (the script died); the lock held before scan.json shows it reads as queued elsewhere. Off when the app reads another state folder (scout-daily.py only knows the default one) and in the self-test. The daily timer is unchanged.

## 22. v0.16: the phone page on a phone (2026-12-08, requested by the user)

The phone page (served at `https://<tailnet name>:8443/`, see the README) is laid out for phones from 360 px wide, portrait and landscape. The desktop app is unchanged.

- **Tabs:** a bottom tab bar: **Cards** (needs you, blocked, master's reply, message, other cards; count = cards that need you), **Team**, **Tech** (count = proposals not yet being decided) and **Scout** (count = new opportunities). A tab shows only when the desktop has its data; "!" instead of a count when the desktop couldn't read some of its files. The tab is kept for the browser tab (sessionStorage). If a tab goes away, the page says so and shows the cards. "Forget this phone" is at the end of every tab.
- **Tech and Scout are read-only on the phone** (until the v0.19 opt-in, section 25.3). Decisions stay at the desk (no new write route). `/api/state` gains:
  - `tech`: proposed and needs-info requests (id, agent, emoji, title, kind, technology, current, effort, status, why, benefit, maturity, risk, userNote, phase, error, links, moreEvidence) and `techProblems`.
  - `scout`: opportunities with status new, interested or applied, soonest deadline first, closed ones last, at most 100 (fields as in section 21 plus daysLeft (null without a deadline), phase, error, links, moreEvidence); `scoutTotal` (before the cap), `scoutNew`, `scoutProblems`.
  - `links` are web links only (http/https); paths and text evidence stay on the desktop and are counted in `moreEvidence`. Problems are at most 10 lines of 300 characters.
  - Without the store and script, the key is absent and the tab hidden.
- **Rows** unfold on tap and stay open across the 5-second refresh. Links open in a new tab with `rel="noopener noreferrer"`.
- **Keyboard:** while a box on the page has the focus, the tab bar is hidden and the box and its card's Submit are scrolled into view above the keyboard (`interactive-widget=resizes-content`; `visualViewport` resize). Refreshes still wait while you type.
- **Banners** (pairing, errors, notices) are capped at about 4–5 lines and scroll inside; in landscape the header is one line.
- The page makes no new requests: the same `/api/state` poll.

## 23. v0.17: Scout by country (2026-12-08, requested by the user)

- **Data:** each opportunity has `countries`, English country names plus "Online" for remote ones (scout.py, `--country`, `set-country`). Missing means none; the app also takes a lone string. Names are spelled as scout.py's norm_countries does (first letter capital; online/remote/virtual → Online). An entry that isn't a name is listed as a problem, and the opportunity is still read with the rest.
- **Country filter (desktop Scout tab):** chips built from the countries in every opportunity, never a fixed list. Order: Algeria first, then A to Z, then Online, then **Unknown** (opportunities without a country). Each chip shows its count within the status and kind filters shown (so it can be 0). Multi-select: no pick means all countries; an opportunity shows when any of its countries is picked. It combines with status and kind. Picks reset when the tab opens; a country that is gone from every opportunity is dropped from the pick.
- **Rows:** a small tag per country with its flag (from Qt's own territory names, offline; 🌐 for Online; no flag for a name Qt doesn't know), or "country unknown".
- **Phone:** `/api/state` adds `countries` and `flags` per Scout item and `scoutCountries` ({name, flag, count}, in the same order). The Scout tab has a folded "Country: …" line that opens to chips that wrap. Counts are of the items the phone lists; picks are kept for the browser tab. Read-only as before.

## 24. v0.17.1: Tech supporters (2026-12-08, requested by the user)

techwatch.py refuses a duplicate proposal; other agents back the existing request with `techwatch.py support <id> --agent <a> --note "..." [--evidence URL]`, and `new --distinct "why"` files one that only looks like a duplicate.
- **Data:** `supporters: [{agent, at, note, evidence[]}]` and `distinct_note` on a request; missing means none. An entry without a plain agent name, or with fields of the wrong type, isn't shown and is listed as a problem; a repeated agent or the request's own agent is shown once and also listed as a problem. At most 50 supporters are shown.
- **Desktop (Tech tab):** "Not a duplicate: <distinct_note>" under the technology line; "Backed by N agents" with each supporter's emoji and role (from team.json), date, note and evidence links.
- **Phone:** each Tech item in `/api/state` gains `distinctNote` and `supporters` ([{agent, emoji, at, note, links, moreEvidence}], web links only). The row shows "+ 📱 mobile" tags; expanded, the supporters' notes and links. Still read-only.

## 25. v0.18: Decisions, reminders and active links (2026-12-08, requested by the user)

The user wants to know when work is stalled waiting on them, and to see what runs where.

**Decisions inbox.** One list (desktop **Decisions**, Ctrl+D; the phone's **Decide** tab) of:
- every open card question (not answered in `outbox.jsonl`, not answered this run);
- every Tech request with status `proposed` (not being decided);
- every Scout opportunity with status `new` or `interested` whose `deadline` is 0 to 14 days away.

**Optional question fields** (master writes them; missing ones take a default):
- `"priority": "blocker" | "high" | "normal"`. Missing, or any other value, means `normal`; another value is also named as a problem in the view.
- `"blocks": "short text"`: what waits on the answer.
- `"asked_at": ISO time`. Missing (or unreadable, which is said) means the card's `updated_at`.

**Order:** priority first (blocker, high, normal). Then how many agents are idle because of the decision: the card's agent, plus any live herdr agent named as a whole word in `blocks`, counted when herdr says `idle` or `done` (none while herdr can't be read). Then age, oldest first; then the key. Tech and Scout items are `normal` with no idle agents; their age is `created_at` or `found_at`.

**Keys:** `question:<agent>/<qid>`, `tech:<id>`, `scout:<id>`.
- **Fingerprint** (for "until it changes"): for a question, sha1 of its text and its option labels joined by `\n`, first 16 hex; for Tech and Scout, sha1 of the file's bytes, first 16 hex.

**Answering.** A card question is answered from the inbox with the card's own draft (Enter in its note leaves the box, Ctrl+Enter sends, as on the card):
- the same picks and note;
- sent alone, as the card's Submit sends it (same outbox line and message).

On the phone it uses the existing `/api/submit` from the inbox row. Tech and Scout rows open that item in its view; they stay read-only on the phone.

**Count.** The header badge, the window title ("Herdr Master (N)") and the phone tab all count every open decision, snoozed ones included. The badge is red while a blocker is open. A strip above the cards shows the top one.

**Reminder settings and snoozes.** The app writes these atomically in `$S/reminders/`; the script only reads them.
- `settings.json` holds `{v, enabled, interval_minutes, active_from, active_to}`. Defaults: on; 60 minutes (allowed 15-1440, the app offers 30 min / 1 h / 2 h / 4 h); `"09:00"` to `"22:00"`. A window that crosses midnight works; equal times mean all day.
- `snooze.json` holds `{v, snoozes: {key: {mode, until, fingerprint, at}}}`. Modes: `hour`, `today` (until local midnight), or `change` (while the fingerprint is the same).
- A snoozed decision stays in the inbox, last, marked as snoozed; it is only left out of reminders.

**Reminder script.** `tools/reminders.py` in the dashboard repo, installed by `bin/install-reminders` as:
- `~/herdr-master/team/reminders.py`;
- `herdr-reminders.service` and `.timer` in `~/.config/systemd/user`. The timer runs every minute, so this works with the app closed.

It builds the same list in the same order (a test compares the two) and reads agent status with `herdr agent list`. It follows the app's card rules: no `agent` means the file's name; only `master.json` speaks for master; the cards of closed sessions (`$S/closed.json`, agent not running again) are left out. What only the running app knows it writes to `$S/reminders/app.json` (atomic, on change and every 5 minutes): `{v, at, deciding: [tech:/scout: keys being decided], reopened: [[card, question]]}`; the script leaves the deciding ones out and counts the reopened ones as open, and ignores the file when it is older than 10 minutes (the app isn't running). A card that can't be read in a run (being rewritten) is logged and left out of that run; a blocker of it already told stays told.
- **Stall:** herdr readable, no agent `working`, and a decision that isn't snoozed has been open for 30 minutes or more. It sends one notification naming the top 1-3, then again every interval while the stall lasts. The stall resets once any agent works.
- **Blocker:** a `blocker` question that isn't snoozed and hasn't been told yet is told at once, working agents or not.
- **Hours:** notices are sent only inside the active hours. Anything due meanwhile is sent once the hours start.
- **One notice per run:** when a blocker notice and a stall notice are due in the same run, they are sent as one.
- **How it notifies:** `notify-send -a "Herdr Master"` (urgency critical for blockers). Never any outside service.
- **Its state:** `$S/reminders/state.json` (atomic) holds `{v, last_run, enabled, herdr_ok, stalled, stall_since, last_stall_notice, notified_blockers, last_notice {id, at, kind: blocker|stall|blocker+stall, title, body, keys}, error, open, awake}`. It also appends to `reminders.log`.
- **Failures:** if notify-send fails, the error goes into `state.json` and the exit code is 1, and the next run tries again. `state.json` is written before a notice is sent, so a notice it can't record isn't sent (and repeated every minute). An unreadable `settings.json` or `snooze.json`, an impostor master card or a bad `asked_at` go into `state.json` `problems` (and the first into `error`) and the log; the app shows them. While herdr can't be read, the stall and when it was last told stay as they were.
- **Read-only listing:** `reminders.py list` prints the list as JSON and writes nothing.
- **Environment (tests):** `HERDR_MASTER_STATE`, `HERDR_MASTER_HERDR`, `HERDR_MASTER_NOTIFY`, `REMINDERS_NOW`.

The app shows what the script last did: last check, last reminder, problems. A `state.json` with no run for 10 minutes is shown as "the timer doesn't seem to run".

**Phone.** `/api/state` adds:
- `decisions`: `{key, kind, agent, label, emoji, text, askedAt, priority, blocks, idleAgents, recommended, card, questionId | id, deadline, daysLeft, snoozed}`;
- `decisionBlockers`;
- `reminder`: the script's last notice, `{id, at, title, body}`.

The page asks for notification permission only on a tap, then registers `/sw.js`, a service worker that only shows notifications (no cache, no push subscription). It turns a `reminder` id it hasn't seen, younger than 15 minutes, into a notification. While hidden it polls once a minute, and only when notifications are on, so it works only while the browser keeps the page alive. Snoozes and settings are changed on the desktop only.

**Active links** (desktop **Links**, Ctrl+I; the phone's **Links** tab, read-only). They are read while someone looks: the view open, or a phone poll in the last 2 minutes; then again every minute.
- **Services:** `ss -ltnpH`, merged by port. Left out: ports under 1024 with no owner visible, tailscaled's own listeners on the tailnet address, and `claude` processes.
- **Service names:** from known ports and words in the process's command line (never shown). The working folder's name is shown as the project.
- **Scope:** this laptop only, all networks, tailnet only, or a LAN address.
- **Tailnet address:** for all-networks or tailnet services, `http://<MagicDNS name>:<port>/`.
- **Tailscale:** `tailscale status --json` gives this machine and its peers (name, OS, IP, online, last seen). `tailscale serve status --json` gives what is published and where it points; a published address with nothing listening behind it is shown as down.
- **Saved links:** `$S/links.json`, `{v: 1, links: [{label, url, group, note, ...}]}` or a bare list. Entries without a label or an http(s) url are left out and named.
  - The user adds and removes links in the app (removed by address). The file is re-read first, keeps its form and unknown fields (top-level ones too), is written atomically while holding `links.json.lock` (a `QLockFile`; writers may take it too), is redone on the newer version when the file changed meanwhile, and is never overwritten when it isn't valid JSON. Master and agents may add entries.
- **Health** (a service is probed where it listens: `::1` when only there; "checked at" once this round's answers are in; a timeout says nothing about whether it speaks HTTP):
  - a TCP connect (1.5 s) to the service, and to its tailnet IPv4 when reachable;
  - a GET (1.5 s) to tell whether it speaks HTTP (skipped for known non-HTTP ports);
  - a GET (3 s) to published addresses;
  - a GET (5 s; up means any status under 500) to saved links.
- **On the phone:** a saved link to 127.0.0.1 is shown as "opens on the laptop only".
- **Never:** it never runs `tailscale serve`, `funnel` or `up`, never opens a port or changes the firewall, and never starts or stops a service.

### 25.1 v0.18.1: Top decisions, groups, low; Peek on working agents (2026-12-08, requested by the user)

The user wants a few important decisions, not a long list.

- **Priority** gains `"low"`: `"blocker" | "high" | "normal" | "low"` (any other value is read as normal and said). Low ones are never in the top 5 and never counted or reminded.
- **Groups.** Questions of one card with the same `"group"` text are one decision, key `group:<agent>/<group>`: its priority is its most pressing member's, its age its oldest member's, its idle agents all of theirs, its fingerprint sha1 of the members' fingerprints joined by `\n` (first 16 hex). Opened, it shows every question, each answered on its own (same answer path). A group of one is a plain question. A snooze applies to the group's key.
- **Closed sessions.** Agents in `$S/closed.json` are always left out, whatever their questions, unless the agent runs again under its name (then its card is back on the board, and its questions with it, as in the cards list).
- **Tech and Scout** compete by the same rules: a proposed Tech request is normal; a Scout deadline within 3 days is high, otherwise normal.
- **Top 5.** In order (priority, then idle agents, then age), the first 5 that are neither snoozed nor low are "Top decisions". Everything else is "Later (N)", folded: the other open ones, then the low ones, then the snoozed ones.
- **Counts.** The header badge, the window title, the phone tab, the strip and the reminder notices count the top 5 only, plus "and N later" in small text. `/api/state` gives each decision `top: bool`, group items `questionIds`, and `decisionsTop`, `decisionsLater`.
- **Reminders** (`reminders.py`): a stall is counted on open decisions that are neither snoozed nor low; a stall notice says "N top decisions waiting" and names up to 3, then "…and M more in the top N, K later". `reminders.py list` marks `top`. `state.json` adds `top` and `later`.

**Peek on a working agent.** herdr refuses `agent read --source recent` while an agent works (`agent_not_idle`). Peek reads `--source visible` while the agent is working, and when `recent` is refused with `agent_not_idle` it reads `visible` at once; the drawer then says "live screen (history available when idle)". While the agent is idle it reads `recent`. herdr's errors (JSON on stderr) are parsed: the app shows a plain sentence, never the raw JSON.

### 25.2 v0.18.2: one decision per agent in the top (2026-12-08, requested by the user)

- **One per agent.** The top 5 takes, in rank order, each agent's most pressing decision that is neither snoozed nor low, and never a second from the same agent. If fewer than 5 agents have one, the top is shorter: it is never filled with a second from one agent. Everything else is Later.
- **Who a decision counts under:** a card question or group, its card's agent (a group is one decision); a Tech request, the agent that filed it; a Scout opportunity, `scout`. One with no agent counts alone.
- **"+N more from <agent>"** on a top decision: N is the number of that agent's other decisions (any priority, snoozed included). On the desktop it opens Later showing only that agent's decisions ("Show all" goes back); on the phone it folds them under the decision, and the phone's Later lists only agents not in the top, so nothing shows twice. `/api/state` gives each top decision `more`.
- **Counts.** The badge, the title, the phone tab, the strip and the reminder notices count this per-agent top. A blocker notice names only blockers in it, so an agent's 3 blockers make one notice; the others are told when they reach the top.

### 25.3 v0.19.0: deciding Tech and Scout from the phone (2026-12-09, requested by the user)

- **Opt-in, off by default:** a switch under 📱 on the desktop ("Approve / Decline Tech requests and triage Scout opportunities, after a confirm screen"), saved as `"decide": true` in settings.json's `phone` object, like `approve`. Off: the Tech and Scout tabs are read-only as before, and the route answers 403.
- **What the phone can do:** a Tech request (proposed or needs-info): **Approve** or **Decline** (not "needs info"). A Scout opportunity: **Interested** (not once its deadline has passed, as on the desktop), **Applied**, **Dismiss** (not "done"). Each with an optional note, and each behind a confirm screen naming the item, the note and what happens.
- **Route:** `POST /api/decide` `{kind: "tech"|"scout", id, decision, note, version, requestId}`, with the same locks as every phone POST (allowed Tailscale login, paired device, Origin, `X-Herdr-Master`, CSRF token, request id, 10 changes a minute). `version` is required: a request changed since the phone showed it is refused (409). 202 means the desktop started recording it. `/api/state` adds `version` to each Tech and Scout item, `techCantDecide` / `scoutCantDecide` (why not, when the script is missing) and `scope.decide`.
- **Same path, same messages for master:** the desktop's `techwatch.py decide` / `scout.py decide`, then the same `[dashboard] tech=<id> agent=<agent> decision=<approve|decline> note="…"` and `[dashboard] scout=<id> decision=<interested|applied|dismiss> note="…"` lines as a click at the desk (sections 20 and 21). Master can't tell where it came from, and needn't. `$S/phone.log` records the device, the item and the decision, not the note.


## 26. v0.20.0: this PC's share of the weekly limit (2026-12-10, requested by the user)

The header no longer shows "≈ $X today" (API list prices mean nothing on a subscription). In its place: **this PC's Claude use today as a share of the subscription's weekly limit**, not the account's (the account is used from several laptops). Cards keep their per-agent token and cost chips (§14).

**Where the weekly figure comes from.** Claude Code passes a status-line command `rate_limits.seven_day.used_percentage` (0–100, may be fractional) and `resets_at` (epoch seconds). It does this for Pro, Max and Ultra subscribers, after a session's first reply. Claude Code keeps no other local copy of the figure. The app never asks Anthropic's servers for it.

**The switch** (click the header figure or press Ctrl+U; **off by default**):
- On: the app backs up `~/.claude/settings.json` to `$S/weekly/claude-settings.<time>.json`. Backups are mode 600, the last five are kept, and none is made when nothing changed. It then sets the top-level `statusLine` to `{"type":"command","command":"'<~/.local/bin/herdr-master>' --statusline '<$S>'"}`.
  - The edit is textual: nothing else in the file changes.
  - The file is re-read just before writing; if it changed meanwhile (Claude Code saved it), nothing is written.
  - A link is written through to its target.
  - It refuses when the file isn't a JSON object, has `statusLine` twice, or the installed app isn't there.
- A status line the user already had is kept. Its value goes to `$S/weekly/statusline.json` (`{installed, previous, settings, created, at}`), its other fields (padding, refreshInterval) stay, and the recorder runs it with the same input and prints its output.
  - A `previous` that is itself this app's recorder (left over from a reset state folder) is replaced, not chained.
  - The chained command runs with `HERDR_MASTER_IN_STATUSLINE=1`. A recorder started with that set does nothing, so it can never start itself.
- Off: when `statusLine` still has the content that was put in (compared as JSON, since Claude Code rewrites the file in its own layout), it puts the previous value back or removes the member. A file the app created is removed again.
  - Otherwise (someone else's status line now, no status line, no settings file, no record of what was put in) it turns off and leaves the file as it is, saying why.
- The app warns when the settings no longer run the recorder, when the installed binary is gone, when the switch is off but the settings still run the recorder, and when no reading came in 30 minutes after turning it on although Claude was used.

**The recorder**, `herdr-master --statusline <state dir>`:
- No window, about 60 ms. It reads the JSON on stdin.
- It appends `{"t","pct","reset"}` to `$S/weekly/readings.jsonl` in one append-mode write.
- **Stale figures.** Every session redraws with the figure of its own last reply, so idle sessions repeat older, lower figures. Seen live: 49, 58, 67 and 68 within one second. Within a window the figure only goes up. So a reading is kept only when it is the highest of its window so far, in a newer window, or the same top figure 10 minutes after the last kept line. The calibration applies the same rule to what is in the file. The figure arrives as a whole number, which is why a pair needs a 2-point rise. A `used_percentage` outside 0–100 isn't recorded and is reported.
- It then runs the chained status line through `/bin/sh -c`, with stderr discarded, stopping it after 10 s. A failure or non-zero exit is reported.
- Errors go to `$S/weekly/recorder-error.txt`, which the app shows. A good run removes the file. That includes running while `statusline.json` is missing, which means the switch is off but the settings still run the recorder.
- When `readings.jsonl` passes 2 MB, the app renames it over `readings.old.jsonl` and reads both.

**This PC's use:**
- What counts: every `*.jsonl` under `~/.claude/projects` (subagents included) modified in the last 29 days.
- What is read: only `"type":"assistant"` lines with `usage`, from each file's last offset, off the UI thread. The first read takes 7 s warm on 2 GB (42 s from a cold disk). The UI uses a copy made after each read.
- What is reported: unreadable files (counted, the first named), unreadable lines, a missing projects folder, and files read with no calls found (a format change).
- Each API call counts once across files, by `message.id/requestId`.
- Weighting: per model at API list prices, the same table as §14. Unknown models count zero and are named. `<synthetic>` is skipped.

**Calibration** (`Weekly::calibrate`):
- Readings from the last 28 days are sorted by time. An anchor reading slides forward while the figure stands still.
- A new weekly window (`resets_at` moved by more than 1 h), a drop, or a gap over 12 h restarts from the current reading.
- A pair is made when the figure rose by at least 2 points. Its ratio is this PC's use in (anchor, reading] ÷ rise.
- Other laptops only add to a rise, so every ratio is a lower bound. The estimate is the 80th percentile of the ratios, once there are at least 5 pairs.
- **Burst (v0.20.1):** readings within 60 s of each other count as one, at their highest. When the status line comes on, every session reports at once, old figures and new. Each reading also records the reporting `session` (its `session_id`).
- **Provisional (v0.20.1):** with 1-4 pairs, the header shows "≈ N% of weekly (provisional)", using the highest ratio so far. With no 2-point pair yet, pairs from 1-point rises are used, and the tooltip says this can be off by half or double. A provisional figure over 100% isn't shown; it stays "calibrating…". With no pair at all it says "calibrating…", never a number.
- **The account's figure** comes first in the tooltip from the first reading: the latest window's highest figure.
- Today's share: use since local midnight ÷ the estimate, shown as "this PC today: ≈ N% of weekly" (one decimal under 10). If anything it leans high.
- The tooltip and the dialog give the number of windows, how many fall within 25% of the estimate, and the account's latest figure with its reset time.

**Nothing leaves the PC.** The app makes no network calls for this. It changes Claude Code's settings only when the user flips the switch.

## 27. v0.21.0: one menu, and updates from GitHub (2026-12-11, requested by the user)

**The header** keeps the status text: "N need you", "N open questions", this PC's weekly share, and the delivery state. Every view and action moved into one menu (☰ at the right, F10 or the Menu key): Decisions, Stories, Team, Tech, Scout, Links, New agent, Phone access, notifications, the weekly switch, Look for updates, Update, and the keyboard shortcuts.
- Rows keep their badges. Rows for views a user doesn't have (no team.json, no Tech or Scout) are hidden.
- ☰ shows the Decisions count, red when one is a blocker. It also shows a dot for an update, Scout alerts, unreadable request files, or the phone switched on but unreachable.
- All shortcuts still work. Nothing about cards, the outbox or messages to master changed.

**Look for updates** (`Releases`, src/releases.cpp):
- It runs `GET https://api.github.com/repos/Zedster07/herdr-master/releases/latest`, unauthenticated, sending only `User-Agent: herdr-master/<version>`.
- It compares X.Y.Z numerically. A build newer than the release reads "Up to date (this build, A, is newer than the release, B)" and is never offered the release.
- Errors are said plainly: offline, rate-limited (with the reset time), no release, or a tag it can't read.
- The result is kept in `$S/update-check.json`.
- The quiet check runs once a day; the first look is 30 s after start, then hourly until a day has passed. It never pops anything up: a dot on ☰ and on the row. If the quiet check fails, the last good result stays, with a note.

**Update:**
- Only when an update is available.
- It downloads `install.sh`, `herdr-master-*.pkg.tar.zst` and its `.sha256` from the release. The URLs must start with `https://github.com/Zedster07/herdr-master/releases/download/`, with plain file names and at most 300 MB each.
- Files go into `~/.cache/herdr-master/update-<ver>-<time>/` (0700).
- The app checks the sha256 itself, so a damaged package never reaches the terminal.
- It writes `run-update.sh` and opens it with `xdg-terminal-exec bash run-update.sh`. The script runs `bash ./install.sh`, which verifies the checksum again and calls sudo itself for pacman. **The app never runs sudo.**
- Redirects are checked: API redirects stay on the API's host, and downloads go only to github.com or *.githubusercontent.com. Each file must have the size GitHub gave for it.
- The script writes `started`, then `exit-code` (written whole, by rename). It writes 130 when its window is closed or Ctrl+C is pressed. The app watches every 2 s.
- With no `started` after 1 min, it says no terminal ran the installer and gives the command to run. **Stop waiting** in the dialog gives Update back. After 2 h it gives up.
- Exit 0: it runs `/usr/bin/herdr-master --version`, which must be the release's version. Only then does it offer **Restart now**: that binary's `--self-test`, then `--relaunched`, then this window quits, keeping drafts.
- A copy running from elsewhere, such as a user build in `~/.local/bin`, is named in the dialog: the package doesn't replace it.
- Anything else says what happened. Nothing is restarted.
- Trust: the download comes over HTTPS from GitHub. The checksum travels with the package, so it only catches damage.
- Overrides: `HERDR_MASTER_RELEASES_API` ("" turns it off; the self-test turns it off), `HERDR_MASTER_RELEASES_DOWNLOADS`, `HERDR_MASTER_TERMINAL`.

**Tested** against a fake release feed (a local HTTP server): available with notes, up to date, local build newer, rate-limited, no release, unreadable tag, offline, and a failed quiet check keeping the last result. The Update tests cover a fake terminal running a fake installer (installed), an installer failing (exit 3), a damaged package, a missing checksum, and files outside the project's releases.

## 28. v0.22.0: a model for every agent, and fresh sessions (2026-12-11, requested by the user)
- **Model per role.** team.json roles may have `"model"`: `opus`, `sonnet` or `haiku`; `model_policy.default` covers the rest. Whoever starts an agent passes `-- --model <m>`. No team, no role, an unknown value or `fable` in the file: `opus`. Risky work (payments, auth, security, data loss, production): `opus`. Only the user picks Fable, per agent or task. The resolver is `agent-model.py` in master's folder (`agent-model.py <name> [--risky] [--user-picked M]`).
- **Never `/model`** inside a session (it rewrites the user's global default). The app never writes `model` in Claude Code's settings.json.
- **Resume** only by exact session id, never `--continue`. The app's own starts (master auto-resume and first start, resume from the side panel or an idle workspace) all pass the role's model.
- **New agent** (section 14): when the user picks a model, the message ends in ` [model: <m>, picked by the user]`. Without it, master uses the role's model.
- **Fresh session.** The card's New task button sends `[dashboard] card=<name> action=fresh_session model=<m> picked=role|user task="..."`. The app refuses while the agent is working or blocked, holds a live lock in locks.json (`owner` = its name) or has background tasks. Master then: (1) has the agent write its handoff to the story or card, (2) checks again: idle, no lock, no background job, no unrecorded or unpushed work, else stops and tells the user why, (3) `/exit`, then `herdr agent start <name> --kind claude --pane <p> -- --model <m>` without `--resume`, (4) sends a self-contained brief. `picked=role`: opus instead of `<m>` if the task is risky.
- **Start fresh** on a closed session: the app starts it with `--model` and no `--resume`; its closed.json entry stays, and master is told `card=<name> action=started_fresh` (the agent remembers nothing).

## 29. v0.23.0: dismissing the card of an agent that isn't running (2026-12-14, requested by the user)

A card whose agent herdr doesn't run (greyed, "gone") can't be closed: there's no pane to take a session id from. Its ✕ **dismisses** it instead, after a confirm.

- `$S/dismissed.json` (owned by the dashboard, written atomically): `[{agent, label, topic, headline, dismissed_at, told}]`, newest first. The card file is not touched. An unreadable file is never overwritten.
- A dismissed card is left out wherever a closed one is (cards, decisions, phone, reminders). Refused while herdr can't be reached or the agent is running.
- The entry goes for good once the agent is seen running again; its card is then back.
- The side panel lists dismissed cards with **Show again**.
- Master is told only when the card had unanswered questions: `[dashboard] card=<agent> action=dismissed` (the user won't answer them: drop them from the card, don't ask again unless it matters when the agent runs again). Showing such a card again sends `action=restored`.

## 30. v0.23.0: projects (2026-12-14, requested by the user)

One folder per project in `~/herdr-master/projects/` (`HERDR_MASTER_PROJECTS`; empty: none), each with a `project.json`: `{"name", "emoji", "order", "master", "note", "workflow", "plane": {"key", "url"}, "forgejo": {"org", "url"}, "docmost": {"space", "url"}}`. Only `name` is required; the folder's name is the id; no secrets. The app only reads them, and only opens http(s) links.

With at least one, a bar under the header has **All projects** (Ctrl+0) and one button per project (Ctrl+1..9) with its open questions. The project whose `master` is the app's target shows the board; "All projects" and the other projects show a card (master, agents, questions, links). Without any, the window is as before. Per-project state, masters and creating a project come later.

## 31. v0.24.0: a board and a master per project (2026-12-15, requested by the user)

Builds on section 30. Each project now has its own board and its own master.

- **Whose agents.** A project's agents are its `master`, the names in `"agents": [...]` in its `project.json`, and the file names in its `team/` folder (`team/forge.md` is `forge`). An agent no project claims stays with the project whose master is the app's target (the first project today), so a team that has no `project.json` is unchanged. Project masters are named in `project.json`, not `master.json`: their card is `cards/<master>.json`, an ordinary card.
- **The board.** The bar's buttons and Ctrl+1..9 show that project's cards only; the header, the message box and the reply panel talk to its master. "All projects" shows one card per project. The header's "need you" and the badge still count every project.
- **Where messages go.** Every outbox line carries `"target"`: the master of the project the card belongs to (answers, actions, tasks), or of the board shown (free text). A line without one (an older file) goes to the app's target. Delivery to one master that isn't running doesn't hold back the others; each target keeps its own order.
- **Links.** `"gitlab": {"group", "url"}` shows as "GitLab: group"; `"forgejo"` is still read.

## 32. v0.25.0: the HQ plugin (2026-12-16)

An optional plugin that mirrors the app's answers and card events to a company-HQ service on this PC. **Off by default**: with no `"hq"` object in `settings.json` the app makes no network call, starts no timer and shows nothing about it.

- **Settings.** The menu entry shows only once `settings.json` has an `"hq"` object (add `"hq": {"enabled": false}` by hand to see it). `"hq": {"enabled": false, "url": "http://127.0.0.1:7171"}`. The URL must be loopback. The token is read from its own file, `~/.config/herdr-master/hq-token` (one line, `Authorization: Bearer <token>`, mode 600 or 400, owned by you, not a symlink), kept in memory only and sent only as the `Authorization` header.
- **The outbox stays the record.** A line is appended and delivered to master as before; only afterwards is it mirrored to HQ, asynchronously. HQ being down never blocks or changes delivery; the header badge says "HQ ○ offline".
- **Question type.** With the plugin on, a picker on each open question marks it event, policy, decision, approval, preference or one-off. The type is written as an optional `"type"` in the answer items of the outbox line; master's message never carries it. HQ keeps typed answers as proposed; the app never rules anything.
- **Events.** closed, started, resumed, dismissed and restored are mirrored too (in memory only, not written to the outbox).

## 33. v0.26.0: review fixes (2026-12-22)

- **Question ids.** An id is "answered" only by answers given after the question appeared. Once master writes the card without a question, its id may come back as a new question, which starts unanswered.
- **Card files.** `cards/<agent>.json` holds that agent's card only: a card whose `agent` is another name is refused, with the error shown. A deleted card file no longer comes back from the app's last good copy.
- **Outbox.** A line cut short (disk full) no longer swallows the next answer: the next line starts on a new line, and unreadable lines are reported once per start.
- **State files.** A `closed.json` that can't be read is kept as it is (a copy goes to `closed.json.bad`) and closing waits until it is fixed. Unreadable drafts are kept in `dashboard-drafts.json.bad`, and a failed save is said. A `setup.json` that can't be read isn't written over.
- **HQ plugin.** The token file is `~/.config/herdr-master/hq-token`, and the menu entry shows only when `settings.json` has an `"hq"` object.
- **Folders.** The state folder is private (0700). Without `XDG_RUNTIME_DIR`, status files go to `~/.cache/herdr-master`, never `/tmp`.
