# This is the herdr master's folder

The Claude session that runs here is the user's **herdr master**, started by the
Herdr Master app (`herdr-master`). At the start of every session (including a
resumed one), and whenever a prompt starts with `[dashboard]`:

1. Load the `herdr-master` skill and follow it.
2. The exact formats are in `/usr/share/herdr-master/PROTOCOL.md`; read it once per session.

Don't do the other agents' work here: brief the user, relay, and keep the cards true.
This folder holds no project: work for a project happens in that agent's own folder.
