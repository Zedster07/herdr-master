# Answering from the phone over Tailscale (design, phase 3)

Status: **built in v0.10.0 and working** (2026-12-04): served at `https://<machine>.<tailnet>.ts.net:8443` by `sudo tailscale serve --bg --https=8443 http://127.0.0.1:47615`, paired with an Android phone, and answers from it delivered to master. `tailscale serve` passes the `Host` and `Tailscale-User-Login` headers through as the app expects with the user's answers below. Written 2026-12-04 for roadmap item 10.

**The user's answers (2026-12-04):**
1. It's the user's own tailnet, not shared; they log in here and on the phone.
2. Approve / Deny from the phone: yes, as an opt-in, with a confirm screen.
3. Free-text messages to master: yes, opt-in, off by default.
4. Master's last reply on the phone: shown (a switch can hide it).
5. qt6-httpserver: OK; the user installs it.
6. Phone notifications: later, not in this version.
7. Only while the desktop app runs.
8. Port 8443 is free.

**Built as designed, plus these:** the request's `Host` must be the tailnet name (or the local port), which stops DNS rebinding; the device cookie is `__Host-` prefixed; a pairing code is 10 characters and is dropped after 5 wrong tries; the QR code is drawn by `qrencode` with the URL given on stdin; and an answer sends exactly what the phone showed (its picks and note). A note or images drafted on the desktop for that question are replaced, as the desktop's Submit would.

## Goal

From the phone, away from the desk: see which cards need you and answer their questions, as the card's Submit would. Nothing more by default. No shell, no terminal, no closing or starting agents, and no Approve / Deny of permission prompts unless the user turns that on.

## What's there today (checked read-only on this machine)

- `tailscale` 1.104.2 is installed and `tailscaled` is active, but **logged out** (`BackendState: NeedsLogin`). No `tailscale serve` config.
- Qt 6.12.0. `qt6-httpserver` is available in the repos (6.12.0-1) but not installed.
- Every answer path already goes through `Backend::queueAnswers` and the outbox (`outbox.jsonl`), with the label check used for notification buttons (`answerFromNotification`, v0.8).

## Shape

```
phone browser ──HTTPS (tailnet only)──> tailscale serve on this machine
                                          │  adds Tailscale-User-Login, terminates TLS
                                          ▼
                     herdr-master (the running app): small HTTP server
                     on 127.0.0.1:<port>, never on another interface
                                          │
                     Backend: same validation, same outbox, same messages to master
```

- **In the app, not a separate service.** The server runs inside herdr-master, so the phone sees exactly the cards, drafts and validation the desktop sees, and answers reuse the existing code. When the app isn't running, the phone page says "the dashboard isn't running" (served by nothing: the request just fails, and the page shows that). A headless mode is possible later (question 7).
- **HTTP server:** `QHttpServer` from `qt6-httpserver` (needs `sudo pacman -S qt6-httpserver`, by the user), bound to `127.0.0.1` only, on a fixed port from `settings.json` (default 47615). No hand-written HTTP parsing.
- **Exposure: `tailscale serve`, never `funnel`.** The app doesn't run `tailscale serve` itself (it changes system networking state). The README gives the one command (`sudo tailscale serve --bg --https=8443 http://127.0.0.1:47615`; sudo, since serve config needs root unless the user is Tailscale's operator) and the app checks `tailscale serve status --json` and `tailscale funnel status` every minute. If that port is reachable through Funnel (the public internet), the server **stops answering at once** and the app shows a red banner. The same happens if Tailscale is logged out.
- **The phone page:** one static HTML/JS page compiled into the binary (qrc), with no external scripts, fonts or CDNs, styled after the app's dark theme. It polls `GET /api/state` every 5 s while visible. It is a web page, not an app, so it needs no store and no install.

## Authentication (two locks, both required)

1. **Who, from Tailscale.** `tailscale serve` adds `Tailscale-User-Login` (and `-Name`) for requests from tailnet users; tagged devices and shared-in nodes get no such header. The app accepts only the logins in `settings.json` → `phone.allowedLogins` (default: the login this machine is signed in as, read from `tailscale status --json`). Anything else gets 403 and nothing more.
2. **Which device, by pairing.** The header alone isn't enough, because any local process can reach `127.0.0.1` and write that header. So each phone is paired:
   - In the app: Settings → Phone → **Pair a phone** shows a QR code holding the page's URL and a one-time code. It's valid for 2 minutes and is used once.
   - The phone opens the URL and the page trades the code for a **device token**: 256 random bits, stored in the phone browser as a `Secure; HttpOnly; SameSite=Strict` cookie, with a 30-day lifetime that renews while in use.
   - The app keeps only the token's SHA-256, with the device name and the last time it was used, in `phone-devices.json` (0600). Tokens are compared in constant time.
   - **Revoke** per device in the app. **Turn off phone access** stops the server and keeps the pairings for later. **Forget all** removes them.
3. Every request needs both: an allowed `Tailscale-User-Login` and a valid device token. Anything that changes state (POST) also needs:
   - an `Origin` that matches the serve URL;
   - a custom header (`X-Herdr-Master: 1`);
   - a per-page CSRF token.

## What the phone can do (scope)

| | Default | Notes |
| --- | --- | --- |
| See cards that need you: label, headline, briefing (text only), open questions and their options | on | Same content the desktop shows; links shown as text, never opened by the app |
| Answer a card's questions (pick options, or type a text answer / note) | on | Picks are a draft on the phone (kept in its browser storage, changeable) until the card's **Submit**: `POST /api/submit {card, answers: [{question, options, labels seen, note}], requestId}`. Every answer is checked first (question still open, each option still there with the same words, the kind's rules), then the batch goes to `queueAnswers` whole, or nothing is sent. The outbox line and the multi-line message are exactly the desktop Submit's (one batch, card order). *(Changed 2026-12-04: the first build sent each question on its own.)* |
| See agent statuses (running / blocked / done) and the header counts | on | Read only |
| See master's last reply | ask (question 4) | Can contain anything master wrote |
| Send master a free-text message | ask (question 3) | `[dashboard] general: …`; powerful, since master acts on it |
| Approve / Deny a blocked permission prompt | **off**, opt-in (question 2) | If on: the same rules as the card (plain "Yes" first, fingerprint, re-read first, 3 s guard), plus a confirm step on the phone showing the full command |
| Approve / Decline a Tech request; Interested / Applied / Dismiss a Scout opportunity (v0.19) | **off**, opt-in | If on: `POST /api/decide {kind, id, decision, note, version, requestId}` behind a confirm step. Only those decisions; `version` required (stale views refused); then the desktop's own `techwatch.py` / `scout.py decide` and the same `[dashboard]` line to master. Logged without the note. |
| Peek, terminal text, images, attachments | never in this version | Terminal text can hold secrets; images need upload handling |
| Close / resume / new agent / rename / settings | never | |
| Shell or any command | never | No endpoint runs anything |

The server has a fixed list of handlers. There is no generic "call a backend method" route, so nothing outside the table above can be reached.

## Reusing the outbox (no protocol change)

- A Submit calls the existing `Backend::queueAnswers(card, answers)` once, with all of the card's drafted answers, as the desktop's Submit does. Delivery, retries, the "undelivered" counter and master's messages are all unchanged. Master can't tell a phone answer from a desk answer, and doesn't need to.
- An answer from the phone also lands on the desktop at once: the card shows it as answered, and the drafts update.
- One addition, local only: `phone.log` in the state folder records each phone request that changes something (time, device name, card, question, option). No answer text is logged.
- If master wants to know, an optional ` via=phone` suffix could be added later. That would be a PROTOCOL change and needs master's ok; it is not part of this design.

## Threat model

| Threat | What stops it |
| --- | --- |
| Someone on the internet | Not reachable: bound to 127.0.0.1, exposed only through `tailscale serve`. Funnel on that port makes the server refuse everything and raise a banner. |
| Another device or user on the tailnet (a shared node, a tagged server, a guest) | `Tailscale-User-Login` allowlist (tagged and shared-in nodes have none), and no device token. |
| A process on this machine forging the Tailscale header | Needs a device token too. A same-user process could read `phone-devices.json`, but it holds only hashes, and such a process could already run `herdr` directly, so this adds no new power. |
| A lost or stolen phone | Revoke the device in the app (or turn phone access off). The token is HttpOnly and ends after 30 days unused. A phone lock screen is assumed. |
| Another website open in the phone browser (CSRF) | SameSite=Strict cookie, `Origin` check, custom header, per-page CSRF token. No CORS. |
| Card text with HTML or script (XSS), since cards are written by master and agents | All text is set with `textContent`, never `innerHTML`; strict CSP (`default-src 'self'; script-src 'self'; object-src 'none'; frame-ancestors 'none'`). |
| Answering a question that changed since the phone loaded it | Same label and open-question checks as notification buttons. The phone page sends what it showed, and the backend refuses on any mismatch. |
| Double tap / replay | Each answer carries a request id, and duplicates are ignored for 10 minutes. A question already answered is refused. |
| Flooding | 10 changes a minute per device, 60 reads a minute; the server answers only on loopback. |
| A wrong Approve from the phone (if opted in) | Off by default. When on, the same fingerprint, re-read and plain-Yes rules as the desktop, plus a confirm screen with the whole command. |
| Secrets leaking through the page | No terminal text, no peek, no images. Briefings and master's reply are shown only as the desktop shows them (question 4 for the reply). |
| Tailscale logged out or the serve config gone | The phone can't connect, and the app shows "phone access: not reachable (Tailscale logged out)". Nothing falls back to another path. |

**Out of scope:** a compromised phone OS or a compromised Tailscale account. Both are already game over for a lot more than this.

## In the desktop app

- **Settings → Phone:**
  - an on/off switch (off by default);
  - the status: "reachable at https://<machine>.<tailnet>.ts.net:8443", or why not;
  - Pair a phone (QR code), and the list of paired devices with Revoke;
  - the opt-in switches (free-text messages, master's reply, Approve / Deny).
- **Header:** a small 📱 marker while phone access is on.
- **Toast:** "Answered from <device>: <card> q2".

## Testing (with fakes, as always)

- Unit tests against the HTTP handlers through `QHttpServer`'s test hooks or a loopback client:
  - auth matrix: header × token × origin × CSRF;
  - scope: every route not in the table returns 404;
  - answer validation and the outbox line, byte for byte against the desktop path;
  - Funnel detection, with a fake `tailscale` binary;
  - rate limits and replay.
- Harness: the phone page in a headless browser if available (Playwright, read-only), or a QML WebView-free check of the JSON plus the page in Firefox via `xdg-open` on the desktop.
- No test touches the real Tailscale config. `tailscale` is faked by `HERDR_MASTER_TAILSCALE=<script>`, like `HERDR_BIN`.
- The review rule as always: silent-failure-hunter, click-path-audit for the phone page, and browser-qa for the page itself.

## Effort

| Part | Estimate |
| --- | --- |
| HTTP server, routes, auth (allowlist, pairing, tokens, CSRF), rate limit, Funnel and login checks | 1 day |
| Phone page (HTML/JS/CSS in qrc, polling, answer UI, confirm screens) | 1 day |
| Settings UI, pairing QR, device list, banners | 0.5 day |
| Tests, harness, reviews, docs (README, PROTOCOL if `via=phone`) | 1 day |
| **Total** | **about 3.5 days of agent time**, shipped as v0.10 |

## Questions for the user

1. **Tailscale is logged out on this machine.** Will you log in (`sudo tailscale up`, your own tailnet) and install Tailscale on the phone? Is it your tailnet alone, or is it shared with other people or devices?
2. **Approve / Deny from the phone:** should it exist as an opt-in at all, or never from the phone?
3. **Free-text messages to master from the phone:** allow (opt-in, off by default), or answers only?
4. **Master's last reply on the phone:** show it, or hide it (it can contain anything)?
5. **OK to install `qt6-httpserver`?** You'd run `sudo pacman -S qt6-httpserver` yourself.
6. **Notifications to the phone** (so it buzzes when a card needs you): out of scope here. Would you want them later, and through what: ntfy over the tailnet, or the Tailscale-only page with a web push?
7. **Only while the dashboard runs, or always?** Phone access only while the desktop app is open (simplest, proposed), or a headless user service so it works with the app closed?
8. ~~Port 8443 for `tailscale serve`~~ Answered 2026-12-04 by master: free (nothing listening), so 8443 it is.
