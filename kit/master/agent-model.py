#!/usr/bin/env python3
"""Which Claude model an agent starts with (Herdr Master, PROTOCOL.md section 28).

  agent-model.py <agent>                 the role's model (opus|sonnet|haiku)
  agent-model.py <agent> --risky         opus: payments, auth, security, data loss, production
  agent-model.py <agent> --user-picked M the model the USER explicitly chose (the only way to get fable)
  agent-model.py --table                 every role and its model
  [--team FILE]                          default: $HERDR_MASTER_TEAM, else the app's "teamFile"
                                         setting, else ~/herdr-master/team/team.json

Prints the alias to pass as `-- --model <alias>` to `herdr agent start`.
No team file, no role, a typo or Fable in the file: opus.
Example: agent-model.py backend --risky  ->  opus
"""
import json
import os
import pathlib
import sys

ALLOWED = {"opus", "sonnet", "haiku"}
PICKABLE = ALLOWED | {"fable"}


def default_team():
    """The team file the app uses: its settings' "teamFile", else the usual place."""
    state = os.environ.get("HERDR_MASTER_STATE") or "~/.local/state/herdr-master"
    settings = pathlib.Path(state).expanduser() / "settings.json"
    try:
        named = str(json.loads(settings.read_text()).get("teamFile") or "").strip()
    except FileNotFoundError:
        named = ""
    except (OSError, ValueError, AttributeError) as e:
        print(f"agent-model: can't read {settings} ({e})", file=sys.stderr)
        named = ""
    if not named:
        return "~/herdr-master/team/team.json"
    # A relative path is taken from the home folder, as the app does.
    return str(pathlib.Path.home() / pathlib.Path(named).expanduser())


def load(path):
    try:
        team = json.loads(path.read_text())
        roles = [r for r in team.get("roles", []) if isinstance(r, dict)]
        policy = team.get("model_policy") or {}
        return roles, str(policy.get("default", "opus"))
    except FileNotFoundError:
        print(f"agent-model: no team file at {path}; using opus", file=sys.stderr)
        return [], "opus"
    except (OSError, ValueError, AttributeError, TypeError) as e:
        print(f"agent-model: can't read {path} ({e}); using opus", file=sys.stderr)
        return [], "opus"


def main(argv):
    path = os.environ.get("HERDR_MASTER_TEAM") or default_team()
    if "--team" in argv:
        i = argv.index("--team")
        if i + 1 >= len(argv):
            print("agent-model: --team needs a file", file=sys.stderr)
            return 2
        path, argv = argv[i + 1], argv[:i] + argv[i + 2:]
    roles, default = load(pathlib.Path(path).expanduser())
    if argv[:1] == ["--table"]:
        for r in roles:
            print(f"{str(r.get('id')):<20} {str(r.get('agent') or '-'):<12} {r.get('model', default)}")
        return 0
    if not argv or argv[0].startswith("-"):
        print(__doc__, file=sys.stderr)
        return 2
    agent, rest = argv[0], argv[1:]
    if "--user-picked" in rest:
        i = rest.index("--user-picked")
        picked = rest[i + 1].lower() if i + 1 < len(rest) else ""
        if picked not in PICKABLE:
            print(f"agent-model: --user-picked needs one of {', '.join(sorted(PICKABLE))}", file=sys.stderr)
            return 2
        print(picked)
        return 0
    if "--risky" in rest:
        print("opus")
        return 0
    model = next((r.get("model", default) for r in roles if r.get("agent") == agent), default)
    model = str(model).strip().lower()
    if model not in ALLOWED:
        print(f"agent-model: '{model}' for {agent} is not allowed automatically; using opus", file=sys.stderr)
        model = "opus"
    print(model)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
