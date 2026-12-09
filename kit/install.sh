#!/bin/bash
# Installs Herdr Master and everything it needs, in one command:
#
#   bash install.sh            (in the folder with the package)
#   bash install.sh --dry-run  (only says what it would do)
#
# - Herdr Master itself, with pacman, and the packages it depends on.
# - herdr, Claude Code and Tailscale, each only if you don't have it yet. A
#   copy you installed yourself (npm, mise, cargo, ~/.local/bin, ...) is
#   found and used, never replaced or doubled.
# - Tailscale's service (tailscaled), started and enabled if it isn't running.
#
# It doesn't log you in anywhere: the steps that need your own Claude or
# Tailscale account are printed at the end. Run it as yourself (it asks for
# sudo when pacman needs it), not as root: where your tools are depends on
# who you are.
set -uo pipefail

PKG="@PKGFILE@"          # filled in by kit/build-dist
HERDR_MINIMUM="0.9.5"    # the herdr Herdr Master was tested with

dry=0
case "${1:-}" in
  --dry-run|-n) dry=1 ;;
  "") ;;
  -h|--help) sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
  *) echo "Unknown option: $1 (try --help)" >&2; exit 2 ;;
esac

here="$(cd "$(dirname "$0")" && pwd)"
say()  { printf '%s\n' "$*"; }
step() { printf '\n==> %s\n' "$*"; }
fail() { printf '\nStopped: %s\n' "$*" >&2; exit 1; }
run()  {
  printf '    $ %s\n' "$*"
  ((dry)) && return 0
  "$@"
}

((EUID != 0)) || fail "run this as yourself, not as root or with sudo (it uses sudo itself where needed)."
command -v pacman >/dev/null || fail "this needs Arch Linux or Omarchy (pacman wasn't found)."
[[ $PKG != @* ]] || PKG="$(cd "$here" && ls -1 herdr-master-*.pkg.tar.zst 2>/dev/null | sort -V | tail -1)"
[[ -n $PKG && -f $here/$PKG ]] || fail "the package (herdr-master-*.pkg.tar.zst) isn't next to this script in $here."
# Catches a damaged download (the checksum travels with the package, so it
# can't prove who made it).
if [[ -f $here/$PKG.sha256 ]]; then
  expected="$(awk '{print $1; exit}' "$here/$PKG.sha256")"
  actual="$(sha256sum "$here/$PKG" | awk '{print $1}')"
  [[ -n $actual ]] || fail "couldn't compute the checksum of $PKG (sha256sum failed)."
  [[ $actual == "$expected" ]] || fail "$PKG doesn't match $PKG.sha256: it was damaged on the way. Download it again."
else
  say "Note: no $PKG.sha256 beside the package, so the download isn't checked."
fi

# Where a tool is for you: your PATH, then where installers put it for one
# user, then what your interactive shell finds (tools that only your rc file
# puts on PATH). The same places Herdr Master looks.
# Sets FOUND (not a subshell: it also records shells it couldn't ask).
find_tool() {
  local name=$1 dir found
  FOUND=""
  found="$(command -v "$name" 2>/dev/null)" && [[ $found == /* ]] && { FOUND=$found; return 0; }
  for dir in "$HOME/.local/bin" "$HOME/.cargo/bin" "$HOME/.local/share/mise/shims" \
             "$HOME/.local/share/mise/command-wrappers/bin" "$HOME/.claude/local" \
             "$HOME/.npm-global/bin" "$HOME/.bun/bin" /usr/local/bin /usr/bin; do
    [[ -x $dir/$name && ! -d $dir/$name ]] && { FOUND=$dir/$name; return 0; }
  done
  # Exit 1 is "the shell has no such command"; anything else (a timeout, an
  # rc file that fails or starts something) means it couldn't be asked.
  local out rc
  out="$(timeout 5 "${SHELL:-/bin/bash}" -ic "command -v $name" </dev/null 2>/dev/null)"; rc=$?
  found="$(grep -E "^/.*/$name\$" <<<"$out" | head -1)"
  [[ -n $found && -x $found ]] && { FOUND=$found; return 0; }
  ((rc == 0 || rc == 1)) || unsure+=("$name")
  return 1
}
unsure=()

# Before installing a second copy of something the user's shell couldn't
# be asked about: their own copy might be what it would have found.
confirm_install() {
  local name=$1 package=$2 answer
  [[ " ${unsure[*]} " == *" $name "* ]] || return 0
  say "    Your shell (${SHELL:-/bin/bash}) couldn't be asked whether you have $name (it timed out or failed)."
  ((dry)) && { say "    (a real run asks: install $package anyway?)"; return 0; }
  read -r -p "    Install the $package package anyway? If you have $name already, say no. [y/N] " answer </dev/tty || answer=n
  [[ $answer == [yY]* ]]
}

owner() { pacman -Qqo "$1" 2>/dev/null | head -1; }

step "Looking for what you already have"
missing=()
notes=()

find_tool herdr; found_herdr=$?; herdr=$FOUND
if ((found_herdr == 0)); then
  version="$(timeout 5 "$herdr" --version 2>&1 | grep -oiE 'herdr[ v]*[0-9]+\.[0-9]+(\.[0-9]+)?' | grep -oE '[0-9]+\.[0-9]+(\.[0-9]+)?' | head -1)"
  say "    herdr: $herdr (${version:-version unknown}$( o=$(owner "$herdr"); [[ -n $o ]] && echo ", package $o"))"
  if [[ -z $version ]]; then
    notes+=("Your herdr ($herdr) didn't say its version. Herdr Master needs $HERDR_MINIMUM or later.")
  elif [[ "$(printf '%s\n%s\n' "$HERDR_MINIMUM" "$version" | sort -V | head -1)" != "$HERDR_MINIMUM" ]]; then
    notes+=("Your herdr is $version; Herdr Master was tested with $HERDR_MINIMUM. It's left as it is: update it the way you installed it if something doesn't work.")
  fi
else
  say "    herdr: not found, will install the herdr package"
  if confirm_install herdr herdr; then missing+=(herdr); else notes+=("herdr wasn't installed, as you said."); fi
fi

find_tool claude; found_claude=$?; claude=$FOUND
if ((found_claude == 0)); then
  say "    Claude Code: $claude$( o=$(owner "$claude"); [[ -n $o ]] && echo " (package $o)")"
else
  say "    Claude Code: not found, will install the claude-code package"
  if confirm_install claude claude-code; then missing+=(claude-code); else notes+=("claude-code wasn't installed, as you said."); fi
fi

find_tool tailscale; found_tailscale=$?; tailscale=$FOUND
if ((found_tailscale == 0)); then
  say "    Tailscale: $tailscale$( o=$(owner "$tailscale"); [[ -n $o ]] && echo " (package $o)")"
else
  say "    Tailscale: not found, will install the tailscale package"
  if confirm_install tailscale tailscale; then missing+=(tailscale); else notes+=("tailscale wasn't installed, as you said."); fi
fi

step "Installing Herdr Master ($PKG) and what it depends on"
# pacman -U installs the package's dependencies from the repositories too
# (Qt, qrencode, python, ...). No --needed: a rebuilt package with the same
# version replaces the installed one.
run sudo pacman -U "$here/$PKG" || fail "pacman stopped without installing $PKG (you said no, or it failed: see above). If it couldn't download a dependency, run sudo pacman -Syu first, then this again."

# herdr and claude-code come from Omarchy's package repository; on a system
# without it, say where to get them instead of letting pacman fail.
wanted=${#missing[@]}
available=()
for p in "${missing[@]}"; do
  if why="$(pacman -Si "$p" 2>&1 >/dev/null)"; then
    available+=("$p")
  else
    why="${why//$'\n'/ }"
    case $p in
      herdr|claude-code) where="it's in Omarchy's repository; if you have that one, sudo pacman -Syu may be all it needs" ;;
      *) where="sudo pacman -Syu may be all it needs" ;;
    esac
    case $p in
      herdr) other="Or install it from https://herdr.dev." ;;
      claude-code) other="Or install Claude Code from https://claude.com/claude-code." ;;
      *) other="" ;;
    esac
    notes+=("$p couldn't be found in your synced package repositories (pacman: ${why:-no reason given}); $where. $other Then open Herdr Master.")
  fi
done
missing=("${available[@]}")

if ((${#missing[@]})); then
  step "Installing what you don't have yet: ${missing[*]}"
  if run sudo pacman -S --needed "${missing[@]}"; then
    ((dry)) || hash -r
  else
    notes+=("pacman stopped without installing ${missing[*]} (you said no, or it failed: see above). Herdr Master itself is installed; run sudo pacman -S --needed ${missing[*]} later, or use the Install button in the app.")
    [[ " ${missing[*]} " == *" tailscale "* ]] && skip_tailscaled=1
  fi
elif ((wanted == 0)); then
  step "herdr, Claude Code and Tailscale are all there already: nothing else to install"
fi

step "Tailscale's service"
state="$(systemctl is-active tailscaled 2>/dev/null)"
if ((${skip_tailscaled:-0})) || [[ -z $tailscale && " ${missing[*]} " != *" tailscale "* ]]; then
  say "    Tailscale isn't installed, so there's no service to start."
elif [[ $state == active || $state == activating ]] || pgrep -x tailscaled >/dev/null 2>&1; then
  say "    tailscaled is running: left as it is."
elif [[ " ${missing[*]} " == *" tailscale "* ]] || [[ -n "$(owner "$tailscale")" ]]; then
  # The pacman package's service (just installed, or there but off).
  [[ $state == failed ]] && say "    tailscaled had failed; starting it again."
  run sudo systemctl enable --now tailscaled \
    || notes+=("tailscaled couldn't be started (systemctl's message is above). Try: sudo systemctl enable --now tailscaled, and see: journalctl -u tailscaled")
else
  notes+=("Your Tailscale ($tailscale) didn't come from pacman, so its service was left to you: start tailscaled the way you installed it.")
fi

step "Done$( ((dry)) && echo ' (dry run: nothing was changed; this is what a real run would try, and pacman may still refuse there)')"
for n in "${notes[@]}"; do say "  Note: $n"; done
cat <<EOF

Next steps (these need your own accounts, so they're yours to do):

  1. Open Herdr Master from the app launcher (Super + Space).
     It sets itself up and starts herdr. If Claude Code isn't logged in yet,
     click "Set up Claude…" in its banner: log in, trust master's folder,
     then type /exit.

  2. For answering from your phone (optional):
     - Log this computer in to Tailscale:   sudo tailscale up
       (it prints a link: open it and log in with your Tailscale account)
     - Install Tailscale on your phone and log in with the same account.
     - Serve the phone page on your tailnet, once:
         sudo tailscale serve --bg --https=8443 http://127.0.0.1:47615
     - In Herdr Master, click 📱 in the header, turn the phone on, and pair it.

README-FRIEND.md has the details.
EOF
