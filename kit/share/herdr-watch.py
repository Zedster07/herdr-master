#!/usr/bin/env python3
"""herdr-watch: stream one line per agent hand-off moment across a herdr session.

Subscribes over the herdr socket to pane.agent_status_changed for every pane
(except the caller's own), plus pane.created / pane.agent_detected / pane.closed
so new panes and newly started agents are picked up automatically.

Prints a line when an agent:
  - finishes a turn   (working -> done | idle)
  - needs the user    (-> blocked)
  - starts working    (only with --verbose)

Meant to run under Claude Code's Monitor tool: each printed line wakes the
master session. Uses only the standard library.
"""
import json
import os
import socket
import subprocess
import sys
import time

SOCK = os.environ.get("HERDR_SOCKET_PATH", os.path.expanduser("~/.config/herdr/herdr.sock"))
SELF = os.environ.get("HERDR_PANE_ID")
VERBOSE = "--verbose" in sys.argv
RECHECK = 60  # seconds between pane-set checks while the socket is quiet


def herdr(*args):
    r = subprocess.run(["herdr", *args], capture_output=True, text=True, timeout=15)
    try:
        return json.loads(r.stdout)["result"]
    except (ValueError, KeyError):
        raise RuntimeError(f"herdr {' '.join(args)} failed: {(r.stderr or r.stdout).strip()[:200]}")


def snapshot():
    """pane_id -> (name, status, title) for every pane."""
    panes = {p["pane_id"]: p for p in herdr("pane", "list")["panes"]}
    names = {a["pane_id"]: a.get("name") for a in herdr("agent", "list")["agents"]}
    return {
        pid: {
            "name": names.get(pid) or pid,
            "status": p.get("agent_status"),
            "title": p.get("terminal_title_stripped") or "",
        }
        for pid, p in panes.items()
        if pid != SELF
    }


def idle_compaction(pid):
    """True if the pane's latest output is Claude Code's idle auto-compaction."""
    try:
        out = subprocess.run(["herdr", "pane", "read", pid, "--source", "visible"],
                             capture_output=True, text=True, timeout=10).stdout
    except Exception:
        return False
    tail = [l for l in out.splitlines() if l.strip()][-15:]
    return any("Compacted while idle" in l for l in tail)


def say(msg):
    print(time.strftime("%H:%M:%S"), msg, flush=True)


SEEN = os.path.expanduser("~/.local/state/herdr-master/watch-seen.json")


def catch_up():
    """Report agents that completed a turn while no watcher was running.

    herdr's completion_seq increases on every completed turn; we remember the
    last value we reported per agent name and announce any that moved on.
    Idle compactions also bump it, so those are filtered like live events."""
    try:
        seen = json.load(open(SEEN))
    except FileNotFoundError:
        seen = {}
    except Exception as e:
        say(f"WATCHER-WARN {SEEN} unreadable ({e}); finishes missed while no watcher ran may be lost")
        seen = {}
    first_run = not seen
    for a in herdr("agent", "list")["agents"]:
        name, pid, seq = a.get("name"), a["pane_id"], a.get("completion_seq")
        if not name or pid == SELF or seq is None:
            continue
        if not first_run and name in seen and seq > seen[name] and a.get("agent_status") in ("done", "idle"):
            if not idle_compaction(pid):
                say(f"MISSED-FINISHED {name} ({pid}) — {a.get('terminal_title_stripped', '')}")
        seen[name] = seq
    os.makedirs(os.path.dirname(SEEN), exist_ok=True)
    with open(SEEN + ".tmp", "w") as f:
        json.dump(seen, f)
    os.replace(SEEN + ".tmp", SEEN)


def catch_up_mark(name):
    """Record an agent's current completion_seq after reporting it live."""
    try:
        seen = json.load(open(SEEN))
    except Exception:
        seen = {}
    for a in herdr("agent", "list")["agents"]:
        if a.get("name") == name and a.get("completion_seq") is not None:
            seen[name] = a["completion_seq"]
    with open(SEEN + ".tmp", "w") as f:
        json.dump(seen, f)
    os.replace(SEEN + ".tmp", SEEN)


def run():
    # Subscribe to every pane known now, then catch up: a turn that finishes
    # in between is reported live or as MISSED (possibly both), never neither.
    state = snapshot()
    s = socket.socket(socket.AF_UNIX)
    s.connect(SOCK)
    # pane.agent_status_changed needs a pane_id, so any new pane must trigger a
    # resubscribe. A resumed agent in a new workspace emits no pane.created or
    # pane.agent_detected (2026-12-04: ecc was missed), so also listen for
    # workspace/tab creation and re-check the pane set every RECHECK seconds.
    topo = ("pane.created", "pane.closed", "pane.agent_detected", "workspace.created", "tab.created")
    subs = [{"type": t} for t in topo]
    subs += [{"type": "pane.agent_status_changed", "pane_id": pid} for pid in state]
    s.sendall((json.dumps({"id": "watch", "method": "events.subscribe",
                           "params": {"subscriptions": subs}}) + "\n").encode())
    catch_up()
    buf = b""
    s.settimeout(5)
    next_check = time.monotonic() + RECHECK
    while True:
        # 1: check the pane set on a clock, not only when the socket is quiet.
        if time.monotonic() >= next_check:
            next_check = time.monotonic() + RECHECK
            # Raises on herdr errors, so main() reconnects and says so.
            now = {p["pane_id"] for p in herdr("pane", "list")["panes"]} - {SELF}
            if now - set(state):
                s.close()
                return  # resubscribe; catch_up() reports any turn finished meanwhile
        try:
            chunk = s.recv(65536)
        except socket.timeout:
            continue
        if not chunk:
            raise ConnectionError("herdr socket closed")
        buf += chunk
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            if not line.strip():
                continue
            msg = json.loads(line)
            ev = msg.get("event")
            data = msg.get("data") or {}
            if ev in topo:
                # Topology changed: resubscribe from a fresh snapshot.
                if ev == "pane.agent_detected":
                    pid = data.get("pane_id")
                    if pid and pid != SELF:
                        say(f"NEW-AGENT {pid} {data.get('agent') or ''}".rstrip())
                s.close()
                return
            if ev != "pane.agent_status_changed":
                continue
            pid = data["pane_id"]
            if pid == SELF:
                continue
            new = data["agent_status"]
            prev = state.get(pid, {}).get("status")
            info = state.setdefault(pid, {"name": pid, "status": None, "title": ""})
            info["status"] = new
            if data.get("title"):
                info["title"] = data["title"].lstrip("✳◐◑◒◓⠂⠐ ").strip()
            if new == prev:
                continue
            if info["name"] == pid:  # name may have been set after the snapshot
                try:
                    info["name"] = {a["pane_id"]: a.get("name") for a in herdr("agent", "list")["agents"]}.get(pid) or pid
                except Exception:
                    pass
            tag = None
            if new == "blocked":
                tag = "BLOCKED"
            elif new in ("done", "idle") and prev == "working":
                tag = "FINISHED"
            elif new == "working" and VERBOSE:
                tag = "WORKING"
            if tag == "FINISHED" and idle_compaction(pid):
                continue  # Claude Code compacting while idle, not a real turn
            if tag == "FINISHED":
                try:
                    catch_up_mark(info["name"])
                except Exception:
                    pass
            if tag:
                say(f"{tag} {info['name']} ({pid}) — {info['title']}")


def main():
    while True:
        try:
            run()
            time.sleep(1)  # topology change: brief pause so a burst of events can't spin
        except Exception as e:  # herdr restart, socket hiccup: back off and resubscribe
            say(f"WATCHER-RECONNECT {type(e).__name__}: {e}")
            time.sleep(5)


if __name__ == "__main__":
    main()
