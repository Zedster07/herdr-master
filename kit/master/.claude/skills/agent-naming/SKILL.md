---
name: agent-naming
description: Name herdr agents and workspace labels. Load this whenever you are about to create, start or rename a herdr agent or workspace ('herdr workspace create --label', 'herdr agent start', 'herdr workspace rename'), or to propose a name or emoji for a new agent. Gives the hard rules, the uniqueness checks, an emoji palette and a pre-flight checklist.
---

# Naming herdr agents

Every agent has two names:
- **NAME**: the id. Used in `herdr agent start <name>`, `herdr agent prompt <name>`, the Herdr Master app's card file `~/.local/state/herdr-master/cards/<name>.json`, messages like `[dashboard] card=<name> ...`, and `~/.local/state/herdr-master/closed.json`.
- **LABEL**: what the user sees on herdr tabs and app cards: `<emoji> <name>`, e.g. `🧪 sim`.

The user wants to follow agents at a glance: one short lowercase word that says what the agent DOES, plus a fitting emoji.

## 1. Hard rules

1. Characters: lowercase `a-z`, `0-9`, `-` only. Length 3–10. One word preferred; a hyphen only if no single word works.
2. Unique against all three sources, live and dead (a closed name's card and history still exist):
   ```bash
   herdr agent list | grep -o '"name":"[^"]*"'           # live agents
   ls ~/.local/state/herdr-master/cards/                    # card files (incl. closed)
   grep '"agent"' ~/.local/state/herdr-master/closed.json   # closed sessions
   herdr workspace list | grep -o '"label":"[^"]*"'       # labels and emojis in use
   ```
   One-shot check for a candidate `X` (no output = free):
   ```bash
   X=scout; { herdr agent list | grep -o '"name":"[^"]*"' | cut -d'"' -f4; ls ~/.local/state/herdr-master/cards/ | sed 's/\.json$//'; grep -o '"agent": *"[^"]*"' ~/.local/state/herdr-master/closed.json | cut -d'"' -f4; } | grep -x "$X"
   ```
3. Reserved: `master`, `dashboard`. Never use them for a new agent.
4. No client, company or personal names unless the user used that name themselves (if the user calls the project `acme`, `acme` is fine; don't invent `acme-site`).
5. One emoji per label, and not one already on a live workspace (check `herdr workspace list`; a leftover workspace like `🎨 logo` still holds its emoji until closed).
6. Label format is exactly `<emoji> <name>`: one emoji, one space, the name.
7. Never rename a live agent's NAME: it breaks its card, its messages and the closed-session record. Changing only the workspace label (`herdr workspace rename`) is fine.

## 2. Method

1. **Name the job, not the tool or the ticket.** What will the user say when they ask about it? "How's the sim going?" → `sim`. Not `playwright`, not `t-1234`, not the repo it reads.
2. **Distinguish siblings by their new job.** A branch of `finance` doing AI demo strategy is `demos`, not `finance2` or `finance-fork`. A number tells the user nothing.
3. **Prefer a vivid noun or verb**: `sim`, `scout`, `forge`, `herald`, `ledger`, `probe`, `relay`. Pronounceable, no unclear abbreviations.
4. **Read it in place**: `herdr agent prompt scout "..."`, `[dashboard] card=scout`, and a card that says `🔭 scout`. If any of those reads oddly or is ambiguous, pick again.
5. **Avoid look-alikes** of existing names (`sims` next to `sim`, `web` next to `website`).
6. **Offer one pick** with a one-line reason, not a menu, unless the user asks for options.

## 3. Emoji guide

Pick by the job's domain. Avoid every emoji on a live workspace; reusing a closed agent's emoji is fine once its workspace is gone.

| Domain | Palette |
|---|---|
| Money, finance, pricing | 💰 💵 📈 🧾 |
| Testing, simulation, QA | 🧪 🔬 🎯 ✅ |
| Web, sites, SEO | 🌐 🕸️ 📰 |
| Infra, hardware, GPU, ops | 🖥 ⚙️ 🔌 🚀 |
| Scheduling, time, queues | ⏰ 📅 ⏳ |
| Building apps, tools | 🛠 🔧 🏗️ |
| AI, demos, models | 🤖 🧠 ✨ |
| Design, brand, logo | 🎨 🖌️ 🏷️ |
| Research, evaluation, scouting | 🔎 🔭 🧭 📚 |
| Writing, docs, comms | ✍️ 📝 📣 |
| Security, review | 🛡️ 🔒 🕵️ |
| Data, analytics | 📊 🗄️ |
| Coordination | 🎩 (taken by master) |

🎩 is always master's. Check `herdr workspace list` for the others in use before choosing.

## 4. Worked examples

| Good | Weaker alternative | Why |
|---|---|---|
| `demos` 🤖 | `billing-fork`, `billing2` | Names the new job (demo planning), not its parent. Readable on a card. |
| `sim` 🧪 | `staging-test`, `simrun2` | Short, says what it does: runs simulations against staging. |
| `overflow` ⏰ | `t-1234` | The feature, not the ticket number. The ticket goes in the brief. |
| `gpu` 🖥 | `quadro`, `node3` | The job domain the user thinks in, not the hardware model. |
| `toolscout` 🔭 | `repo-x` (what was read) | Named after the repo under review; the job was scouting tools. |
| `namer` 🏷️ | `skill-writer` | Says the one thing this agent is for. |
| `logo` 🎨 | `brand-v2` | Plain, one word, matches the deliverable. |

## 5. Checklist before `herdr workspace create --label` and `herdr agent start`

- [ ] Name says the job in one lowercase word (3–10 chars, `a-z0-9-`).
- [ ] Not `master` or `dashboard`; no client/person name the user didn't use.
- [ ] One-shot uniqueness check printed nothing (live agents, cards, closed.json).
- [ ] Not a look-alike of an existing name; not a sibling number (`x2`, `-fork`).
- [ ] Emoji fits the domain and isn't on any live workspace (`herdr workspace list`).
- [ ] Label is exactly `<emoji> <name>`.
- [ ] Same NAME in both commands:
      `herdr workspace create --cwd <dir> --label "<emoji> <name>"` then
      `herdr agent start <name> --kind claude --pane <pane-id> -- --model <model>`.
- [ ] Read aloud: `herdr agent prompt <name> "..."` sounds right.
- [ ] Told the user the pick and the one-line reason.
- [ ] Renaming? Change the label only; never the live agent's NAME.
