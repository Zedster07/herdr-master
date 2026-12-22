#!/usr/bin/env python3
"""Herdr Master decision reminders (PROTOCOL.md section 25). Run every minute by
herdr-reminders.timer (a systemd user timer), so it works with the app closed.

What waits on the user (the same list, in the same order, as the app's Decisions inbox):
  - every open card question (cards/<agent>.json; answered ones are in outbox.jsonl),
  - every proposed Tech request (techwatch/requests/T-NNNN.json),
  - Scout opportunities (new or interested) whose deadline is 0-14 days away.
Order: priority (blocker, high, normal), then how many agents are idle because of it (the
card's agent plus agents named in "blocks", when herdr says idle or done), then age (asked_at,
else the card's updated_at), oldest first.

It sends a desktop notification (notify-send, local only, never any outside service):
  - stall: no herdr agent is working and a decision (not snoozed) is open for 30+ minutes.
    Names the top 1-3; repeated every interval_minutes while the stall lasts.
  - blocker: a blocker question (not snoozed) it hasn't told about yet, at once.
  Both only inside the active hours; both due in one run make one notification.

Files, under $HERDR_MASTER_STATE (default ~/.local/state/herdr-master)/reminders/:
  settings.json  read   {enabled, interval_minutes 15-1440, active_from "HH:MM", active_to "HH:MM"}
                        (the app writes it; defaults: on, 60, 09:00-22:00)
  snooze.json    read   {snoozes: {key: {mode: hour|today|change, until, fingerprint}}} (the app's)
  app.json       read   {at, deciding: [keys], reopened: [[card, question]]}: what the running app
                        knows that the files don't (a Tech or Scout item being decided, an answered
                        question the user reopened); ignored when older than 10 minutes
  ../closed.json read   the app's closed sessions: their cards aren't listed (as in the app)
  state.json     write  (atomically) {last_run, herdr_ok, stalled, stall_since, last_stall_notice,
                        notified_blockers, last_notice {id, at, kind, title, body, keys}, error}
  reminders.log  append notices sent and errors

Usage:
  reminders.py            check and notify (what the timer runs); exit 1 if a notice failed
  reminders.py list       print the decisions as JSON (nothing sent, nothing written)
Environment (tests): HERDR_MASTER_STATE, HERDR_MASTER_HERDR (herdr binary),
HERDR_MASTER_NOTIFY (notify-send binary), REMINDERS_NOW (an ISO time to use as now).
"""
import datetime as dt
import fcntl
import glob
import hashlib
import json
import os
import re
import subprocess
import sys
import uuid

STATE = os.environ.get("HERDR_MASTER_STATE") or os.path.expanduser("~/.local/state/herdr-master")
DIR = os.path.join(STATE, "reminders")
HERDR = os.environ.get("HERDR_MASTER_HERDR") or "herdr"
NOTIFY = os.environ.get("HERDR_MASTER_NOTIFY") or "notify-send"
PRIORITIES = ["blocker", "high", "normal", "low"]
SCOUT_DAYS = 14
SCOUT_HIGH_DAYS = 3  # a deadline this close is high
TOP = 5              # "Top decisions": what the notices count; the rest is "later"
STALL_MINUTES = 30
CLOCK = re.compile(r"^([01][0-9]|2[0-3]):[0-5][0-9]$")
DEFAULTS = {"enabled": True, "interval_minutes": 60, "active_from": "09:00", "active_to": "22:00"}


def now():
    forced = os.environ.get("REMINDERS_NOW")
    t = dt.datetime.fromisoformat(forced) if forced else dt.datetime.now()
    return t.astimezone()


def parse_time(value):
    if not isinstance(value, str) or not value.strip():
        return None
    try:
        return dt.datetime.fromisoformat(value.strip()).astimezone()
    except ValueError:
        return None


def iso(t):
    return t.isoformat(timespec="seconds") if t else None


PROBLEMS = []  # what this run couldn't read; logged and kept in state.json


def read_json(path, default, say=True):
    """The file's JSON; default when missing. Unreadable: default, and said (unless say=False)."""
    try:
        with open(path, "rb") as f:
            return json.loads(f.read())
    except FileNotFoundError:
        return default
    except (OSError, ValueError) as e:
        if say:
            PROBLEMS.append(f"{os.path.relpath(path, STATE)} can't be read: {e}")
        return default


def write_json(path, obj):
    tmp = f"{path}.{os.getpid()}.tmp"
    try:
        with open(tmp, "w") as f:
            json.dump(obj, f, indent=1, ensure_ascii=False)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    except BaseException:
        try:
            os.unlink(tmp)
        except OSError:
            pass
        raise


LISTING = False  # `list` writes nothing, the log included


def log(msg):
    if LISTING:
        return
    try:
        with open(os.path.join(DIR, "reminders.log"), "a") as f:
            f.write(f"{dt.datetime.now():%Y-%m-%d %H:%M:%S} {msg}\n")
    except OSError:
        pass


def settings():
    s = read_json(os.path.join(DIR, "settings.json"), {})
    if not isinstance(s, dict):
        PROBLEMS.append("reminders/settings.json isn't an object; the defaults are used")
        s = {}
    out = dict(DEFAULTS)
    if isinstance(s.get("enabled"), bool):
        out["enabled"] = s["enabled"]
    m = s.get("interval_minutes")
    # As the app reads it (QVariant::toInt): 60, 60.0 and "60" are all 60.
    if isinstance(m, float) and m.is_integer():
        m = int(m)
    elif isinstance(m, str) and m.strip().isdigit():
        m = int(m.strip())
    if isinstance(m, int) and not isinstance(m, bool) and 15 <= m <= 1440:
        out["interval_minutes"] = m
    for k in ("active_from", "active_to"):
        if isinstance(s.get(k), str) and CLOCK.match(s[k]):
            out[k] = s[k]
    return out


def in_hours(t, s):
    a, b = s["active_from"], s["active_to"]
    hm = t.strftime("%H:%M")
    if a == b:
        return True
    return a <= hm < b if a < b else (hm >= a or hm < b)


def answered_keys():
    keys = set()
    try:
        with open(os.path.join(STATE, "outbox.jsonl"), encoding="utf-8") as f:
            for line in f:
                try:
                    o = json.loads(line)
                except ValueError:
                    continue
                card = o.get("card") if isinstance(o, dict) else None
                if not isinstance(card, str) or not card:
                    continue
                if isinstance(o.get("answers"), list):
                    for a in o["answers"]:
                        if isinstance(a, dict) and isinstance(a.get("q"), str):
                            keys.add((card, a["q"]))
                elif isinstance(o.get("q"), str) and o["q"]:
                    keys.add((card, o["q"]))
    except OSError:
        pass
    return keys


def app_state(t):
    """What the running app knows beyond the files: ({deciding keys}, {(card, q) reopened})."""
    a = read_json(os.path.join(DIR, "app.json"), {})
    at = parse_time(a.get("at")) if isinstance(a, dict) else None
    if not at or abs((t - at).total_seconds()) > 600:
        return set(), set()  # the app isn't running (or is stuck): the files alone
    deciding = {k for k in a.get("deciding") or [] if isinstance(k, str)}
    reopened = {(r[0], r[1]) for r in a.get("reopened") or []
                if isinstance(r, list) and len(r) == 2 and all(isinstance(x, str) for x in r)}
    return deciding, reopened


def closed_agents(live):
    """Closed sessions whose agent isn't running again: as the cards list
    (Sessions::closedAgents). An agent started again under its name is back."""
    entries = read_json(os.path.join(STATE, "closed.json"), [])
    out = set()
    for e in entries if isinstance(entries, list) else []:
        if isinstance(e, dict) and isinstance(e.get("agent"), str) and e["agent"] and e.get("session_id"):
            if live is None or e["agent"] not in live:
                out.add(e["agent"])
    # Cards dismissed in the app (their agent wasn't running) are left out the same way.
    entries = read_json(os.path.join(STATE, "dismissed.json"), [])
    for e in entries if isinstance(entries, list) else []:
        if isinstance(e, dict) and isinstance(e.get("agent"), str) and e["agent"]:
            if live is None or e["agent"] not in live:
                out.add(e["agent"])
    return out


def group_item(agent, group, members):
    """Questions of one card sharing a "group": one decision (Decisions::groupItem)."""
    priority, age, asked, blocks, idle = "low", 0, None, [], []
    for m in members:
        if PRIORITIES.index(m["priority"]) < PRIORITIES.index(priority):
            priority = m["priority"]
        if m["ageSeconds"] >= age:
            age = m["ageSeconds"]
        if m["blocks"] and m["blocks"] not in blocks:
            blocks.append(m["blocks"])
        for a in m["idleAgents"]:
            if a not in idle:
                idle.append(a)
    return {"key": f"group:{agent}/{group}", "kind": "group", "agent": agent, "label": members[0]["label"],
            "text": group, "priority": priority, "blocks": "; ".join(blocks)[:300], "idle": len(idle),
            "idleAgents": idle, "ageSeconds": age, "recommended": "", "count": len(members),
            "questions": [m["key"] for m in members],
            "fingerprint": sha16("\n".join(m["fingerprint"] for m in members).encode("utf-8"))}


def live_agents():
    """{name: status}, or None when herdr can't be read."""
    try:
        r = subprocess.run([HERDR, "agent", "list"], capture_output=True, text=True, timeout=15)
        agents = json.loads(r.stdout)["result"]["agents"]
        return {a["name"]: a.get("agent_status", "unknown") for a in agents if isinstance(a, dict) and a.get("name")}
    except Exception as e:  # noqa: BLE001 - any failure means "can't tell"
        log(f"herdr agent list failed: {e}")
        return None


def sha16(data):
    return hashlib.sha1(data).hexdigest()[:16]


def question_fingerprint(q):
    parts = [q.get("text") if isinstance(q.get("text"), str) else ""]
    for o in q.get("options") or []:
        parts.append(o.get("label", "") if isinstance(o, dict) and isinstance(o.get("label"), str) else "")
    return sha16("\n".join(parts).encode("utf-8"))


def named_agents(blocks, known):
    found = []
    if not blocks:
        return found
    for name in sorted(known):
        if name and re.search(r"(?<![A-Za-z0-9_-])" + re.escape(name) + r"(?![A-Za-z0-9_-])", blocks, re.IGNORECASE):
            found.append(name)
    return sorted(found)


def collect(t, live, unreadable=None):
    """The decisions, sorted. unreadable (a set) gets the agents whose card can't be read now."""
    known = sorted(live) if live else []
    deciding, reopened = app_state(t)
    answered = answered_keys() - reopened
    closed = closed_agents(live)

    def idle_of(agents):
        if live is None:
            return []
        out = []
        for a in agents:
            if live.get(a) in ("idle", "done") and a not in out:
                out.append(a)
        return out

    def age(asked):
        return max(0, int((t - asked).total_seconds())) if asked else 0

    items = []
    for path in sorted(glob.glob(os.path.join(STATE, "cards", "*.json"))):
        stem = os.path.basename(path)[:-5]
        card = read_json(path, None, say=False)
        if not isinstance(card, dict):
            # Being rewritten, most likely (the app keeps showing its last good version):
            # logged, and its blockers stay "told" (see run).
            log(f"cards/{stem}.json can't be read now; left out of this run")
            if unreadable is not None:
                unreadable.add(stem)
            continue
        # The app's rules (CardModel::reload): no agent means the file's name; only
        # master.json speaks for master; a closed session's card isn't shown.
        agent = card.get("agent") if isinstance(card.get("agent"), str) and card["agent"] else stem
        if stem == "master":
            agent = "master"
            card = dict(card, label="Master's questions")
        elif agent == "master":
            PROBLEMS.append(f"cards/{stem}.json: only master.json may speak for master")
            continue
        if agent in closed:
            continue
        updated = parse_time(card.get("updated_at"))
        groups = {}
        for q in card.get("questions") or []:
            if not isinstance(q, dict) or not isinstance(q.get("id"), str) or not q["id"]:
                continue
            if (agent, q["id"]) in answered:
                continue
            priority = q.get("priority") if q.get("priority") in PRIORITIES else "normal"
            group = " ".join(q["group"].split()) if isinstance(q.get("group"), str) else ""
            asked = updated
            if "asked_at" in q:
                if parse_time(q.get("asked_at")):
                    asked = parse_time(q["asked_at"])
                else:
                    PROBLEMS.append(f"{agent}/{q['id']}: asked_at can't be read; the card's time is used")
            blocks = " ".join(str(q.get("blocks") or "").split())[:300] if isinstance(q.get("blocks"), str) else ""
            agents = [agent] + [n for n in named_agents(blocks, known) if n != agent]
            idle = idle_of(agents)
            rec = next((o.get("label", "") for o in q.get("options") or [] if isinstance(o, dict) and o.get("recommended") is True), "")
            item = {"key": f"question:{agent}/{q['id']}", "kind": "question", "agent": agent,
                    "label": card.get("label") or agent, "text": q.get("text") or "", "priority": priority,
                    "blocks": blocks, "idle": len(idle), "idleAgents": idle, "ageSeconds": age(asked),
                    "recommended": rec, "fingerprint": question_fingerprint(q)}
            if group:
                groups.setdefault(group, []).append(item)
            else:
                items.append(item)
        # In card order (dicts keep it); a group stays one down to its last question,
        # so its key (snooze, "told") doesn't change as questions are answered.
        for group, members in groups.items():
            items.append(group_item(agent, group, members))
    for path in sorted(glob.glob(os.path.join(STATE, "techwatch", "requests", "T-*.json"))):
        try:
            data = open(path, "rb").read()
            r = json.loads(data)
        except (OSError, ValueError):
            continue
        if not isinstance(r, dict) or r.get("status") != "proposed" or not isinstance(r.get("id"), str):
            continue
        if f"tech:{r['id']}" in deciding:
            continue  # the user decided it in the app; the file follows soon
        agent = r.get("agent") if isinstance(r.get("agent"), str) else ""
        items.append({"key": f"tech:{r['id']}", "kind": "tech", "agent": agent, "label": agent,
                      "text": r.get("title") or "", "priority": "normal", "blocks": "", "idle": 0, "idleAgents": [],
                      "ageSeconds": age(parse_time(r.get("created_at"))), "recommended": "", "fingerprint": sha16(data)})
    today = t.date()
    for path in sorted(glob.glob(os.path.join(STATE, "scout", "opps", "O-*.json"))):
        try:
            data = open(path, "rb").read()
            o = json.loads(data)
        except (OSError, ValueError):
            continue
        if not isinstance(o, dict) or o.get("status") not in ("new", "interested") or not isinstance(o.get("id"), str):
            continue
        if f"scout:{o['id']}" in deciding:
            continue
        try:
            deadline = dt.date.fromisoformat(o.get("deadline") or "")
        except (TypeError, ValueError):
            continue
        days = (deadline - today).days
        if days < 0 or days > SCOUT_DAYS:
            continue
        items.append({"key": f"scout:{o['id']}", "kind": "scout", "agent": "scout", "label": "scout",
                      "text": o.get("title") or "", "priority": "high" if days <= SCOUT_HIGH_DAYS else "normal", "blocks": "", "idle": 0, "idleAgents": [],
                      "ageSeconds": age(parse_time(o.get("found_at"))), "recommended": "", "fingerprint": sha16(data),
                      "daysLeft": days})
    items.sort(key=lambda d: (PRIORITIES.index(d["priority"]), -d["idle"], -d["ageSeconds"], d["key"]))
    return items


def read_snoozes():
    path = os.path.join(DIR, "snooze.json")
    said = len(PROBLEMS)
    s = read_json(path, None)
    if s is None:
        return {}  # missing (nothing snoozed yet), or unreadable and already said
    s = s.get("snoozes") if isinstance(s, dict) else None
    if not isinstance(s, dict):
        if len(PROBLEMS) == said:
            PROBLEMS.append("reminders/snooze.json has no snoozes object; nothing counts as snoozed")
        return {}
    return s


def snoozed(item, snoozes, t):
    s = snoozes.get(item["key"]) if isinstance(snoozes, dict) else None
    if not isinstance(s, dict):
        return False
    if s.get("mode") == "change":
        return s.get("fingerprint") == item["fingerprint"]
    until = parse_time(s.get("until"))
    return until is not None and t < until


def age_text(seconds):
    m = seconds // 60
    if m < 60:
        return f"{m} min"
    h = m // 60
    return f"{h} h" if h < 48 else f"{h // 24} d"


def line(d):
    mark = {"blocker": "⛔ ", "high": "❗ "}.get(d["priority"], "")
    who = d["label"] or d["agent"]
    what = d["text"] if len(d["text"]) <= 90 else d["text"][:89] + "…"
    extra = f" · in {d['daysLeft']} days" if d["kind"] == "scout" else f" · {age_text(d['ageSeconds'])}"
    kind = {"tech": "Tech: ", "scout": "Scout: "}.get(d["kind"], "")
    count = (f" ({d['count']} question{'s' if d['count'] != 1 else ''})" if d["kind"] == "group" else "")
    return f"{mark}{who}: {kind}{what}{count}{extra}"


def split_top(items, snoozes, t):
    """(top, later): the top 5 not snoozed and not low, at most one per agent
    (its most pressing; fewer rather than a second); the rest (Decisions::resort)."""
    top, later, agents = [], [], set()
    for d in items:
        agent = d.get("agent") or "\x01" + d["key"]
        if not snoozed(d, snoozes, t) and d["priority"] != "low" and len(top) < TOP and agent not in agents:
            agents.add(agent)
            top.append(d)
        else:
            later.append(d)
    return top, later


def notify(summary, body, urgent):
    cmd = [NOTIFY, "-a", "Herdr Master", "-u", "critical" if urgent else "normal",
           "-h", "string:desktop-entry:herdr-master", summary, body]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=20)
    if r.returncode != 0:
        raise RuntimeError((r.stderr or r.stdout or f"exit {r.returncode}").strip()[:300])


def run():
    os.makedirs(DIR, exist_ok=True)
    lock = open(os.path.join(DIR, ".lock"), "w")
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        return 0  # another run is going
    t = now()
    s = settings()
    st = read_json(os.path.join(DIR, "state.json"), {})
    st = st if isinstance(st, dict) else {}
    st.update({"v": 1, "last_run": iso(t), "enabled": s["enabled"], "error": None})
    if not s["enabled"]:
        st.update({"stalled": False, "stall_since": None})
        write_json(os.path.join(DIR, "state.json"), st)
        return 0
    live = live_agents()
    unreadable = set()
    items = collect(t, live, unreadable)
    snoozes = read_snoozes()
    # Low ones are never reminded of; the notices count the top 5.
    awake = [d for d in items if not snoozed(d, snoozes, t) and d["priority"] != "low"]
    top, later = split_top(items, snoozes, t)
    snoozed_keys = {d["key"] for d in items if snoozed(d, snoozes, t)}
    open_keys = {d["key"] for d in items}
    # Forgotten once answered; kept while its card is unreadable (mid-write), so it isn't told twice.
    told = [k for k in st.get("notified_blockers") or [] if isinstance(k, str)
            and (k in open_keys or (k.split(":", 1)[0] in ("question", "group")
                                    and k.split(":", 1)[1].split("/")[0] in unreadable))]
    hours = in_hours(t, s)

    # Notices count the top 5 only (as the app's badge): a blocker beyond it is told once it's in.
    new_blockers = [d for d in top if d["priority"] == "blocker" and d["key"] not in told]
    working = live is not None and any(v == "working" for v in live.values())
    old = [d for d in awake if d["ageSeconds"] >= STALL_MINUTES * 60]
    stalled = live is not None and not working and bool(old)
    st["herdr_ok"] = live is not None
    if live is None:
        pass  # can't tell: the stall (and when it was last told) stays as it was
    elif stalled:
        st["stall_since"] = st.get("stall_since") or iso(t)
    else:
        st["stall_since"] = None
        st["last_stall_notice"] = None
    st["stalled"] = stalled
    last = parse_time(st.get("last_stall_notice"))
    stall_due = stalled and (last is None or (t - last).total_seconds() >= s["interval_minutes"] * 60)

    status = 0
    if hours and (new_blockers or stall_due):
        if new_blockers:
            n = len(new_blockers)
            first = new_blockers[0]
            summary = (f"Blocker: {first['label'] or first['agent']} needs you" if n == 1
                       else f"{n} blockers need you")
            if stall_due:
                summary += " · no agent is working"
            kind = "blocker+stall" if stall_due else "blocker"
            shown = new_blockers[:3]
        else:
            shown = top[:3]
            n = len(top)
            summary = f"{n} top decision{'s' if n != 1 else ''} waiting · no agent is working"
            kind = "stall"
        # One per agent in the top: an agent's other open blockers are said on its line.
        def with_more(d):
            extra = sum(1 for x in later if x.get("agent") == d.get("agent") and x["priority"] == "blocker"
                        and x["key"] not in snoozed_keys)
            return line(d) + (f" (+{extra} more blocker{'s' if extra != 1 else ''})" if extra else "")
        body = "\n".join(with_more(d) for d in shown)
        # Counts as the app does: the top 5, then "N later" (low and snoozed ones included).
        others = len(top) - len(shown)
        more = [x for x in (f"{others} more in the top {len(top)}" if others > 0 else "",
                            f"{len(later)} later" if later else "") if x]
        if more:
            body += "\n…and " + ", ".join(more) + " in Herdr Master"
        # A notice it couldn't record would be sent again every minute: state.json must be
        # writable first (this raises, and nothing is sent, when it isn't).
        write_json(os.path.join(DIR, "state.json"), st)
        try:
            notify(summary, body, urgent=bool(new_blockers))
            notice = {"id": uuid.uuid4().hex, "at": iso(t), "kind": kind, "title": summary, "body": body,
                      "keys": [d["key"] for d in shown]}
            st["last_notice"] = notice
            log(f"sent ({kind}): {summary} | {' / '.join(notice['keys'])}")
            if new_blockers:
                told += [d["key"] for d in new_blockers]
            if stall_due:
                st["last_stall_notice"] = iso(t)
        except Exception as e:  # noqa: BLE001 - said in state.json and the log, retried next run
            st["error"] = f"notify-send failed: {e}"
            log(st["error"])
            status = 1
    st["notified_blockers"] = told
    st["open"] = len(items)
    st["awake"] = len(awake)
    st["top"] = len(top)
    st["later"] = len(later)
    st["problems"] = PROBLEMS[:20]
    for p in PROBLEMS:
        log(f"problem: {p}")
    if PROBLEMS and not st.get("error"):
        st["error"] = PROBLEMS[0] + (f" (and {len(PROBLEMS) - 1} more)" if len(PROBLEMS) > 1 else "")
    write_json(os.path.join(DIR, "state.json"), st)
    return status


def main():
    if len(sys.argv) > 1 and sys.argv[1] == "list":
        global LISTING
        LISTING = True
        t = now()
        items = collect(t, live_agents())
        snoozes = read_snoozes()
        top, _ = split_top(items, snoozes, t)
        top_keys = {d["key"] for d in top}
        for d in items:
            d["snoozed"] = snoozed(d, snoozes, t)
            d["top"] = d["key"] in top_keys
        json.dump(items, sys.stdout, indent=1, ensure_ascii=False)
        print()
        return 0
    if len(sys.argv) > 1:
        print(__doc__, file=sys.stderr)
        return 2
    try:
        return run()
    except Exception as e:  # noqa: BLE001 - recorded so the app can show it
        log(f"ERROR {type(e).__name__}: {e}")
        try:
            st = read_json(os.path.join(DIR, "state.json"), {})
            st = st if isinstance(st, dict) else {}
            st.update({"last_run": iso(now()), "error": f"{type(e).__name__}: {e}"})
            write_json(os.path.join(DIR, "state.json"), st)
        except Exception:  # noqa: BLE001
            pass
        raise


if __name__ == "__main__":
    sys.exit(main())
