#!/usr/bin/env bash
# Herdr Master: one-command install, on Omarchy (or Arch with Hyprland).
#
#   curl -fsSL https://raw.githubusercontent.com/Zedster07/herdr-master/main/install.sh | bash
#
# What it does:
#   1. Downloads the latest release's package from GitHub, with its checksum
#      (or, with --from-source or on a CPU without a prebuilt package, builds
#      it from the source with makepkg).
#   2. Runs the package's installer: installs Herdr Master and what it depends
#      on with pacman, then herdr, Claude Code and Tailscale only where you
#      have no copy of your own, and starts tailscaled.
#   3. Opens Herdr Master, which sets itself up on first launch (master's
#      folder, the herdr server) and walks you through the Claude login.
#
# Options (after `bash -s --` when piped):
#   --from-source   build the package here instead of downloading it
#   --dry-run       only say what step 2 would do
#   --no-launch     don't open the app at the end
#
# Running it again updates to the latest release.
#
# Everything is inside main(), called on the last line, so a download cut off
# halfway runs nothing at all.

main() {
  set -euo pipefail

  local repo="Zedster07/herdr-master"
  local from_source=0 launch=1 pass=()
  for a in "$@"; do
    case "$a" in
      --from-source) from_source=1 ;;
      --no-launch)   launch=0 ;;
      --dry-run|-n)  pass+=(--dry-run); launch=0 ;;
      -h|--help)     sed -n '2,24p' "${BASH_SOURCE[0]:-/dev/null}" 2>/dev/null | sed 's/^# \{0,1\}//' \
                       || echo "usage: install.sh [--from-source] [--dry-run] [--no-launch]"; exit 0 ;;
      *) echo "Unknown option: $a (try --help)" >&2; exit 2 ;;
    esac
  done

  say()  { printf '\033[1m==> %s\033[0m\n' "$*"; }
  note() { printf '    %s\n' "$*"; }
  die()  { printf '\033[31mStopped: %s\033[0m\n' "$*" >&2; exit 1; }

  (( EUID != 0 )) || die "run this as yourself, not as root or with sudo: it asks for sudo where it needs it."
  command -v pacman >/dev/null  || die "this needs Arch Linux or Omarchy (pacman wasn't found)."
  command -v curl >/dev/null    || die "curl is needed (sudo pacman -S curl)."
  command -v python3 >/dev/null || die "python is needed (sudo pacman -S python)."
  # pacman and the installer ask questions; under `curl | bash` stdin is the
  # script itself, so they must talk to the terminal instead.
  { : </dev/tty; } 2>/dev/null || die "run this from a terminal: it asks for your password and confirmations."

  # Global, and expanded now: the EXIT trap fires after main has returned,
  # when a local would be gone (and set -u would fail the whole run).
  _hm_tmp="$(mktemp -d -t herdr-master-install.XXXXXX)"
  trap "rm -rf '$_hm_tmp'" EXIT
  local tmp="$_hm_tmp"
  mkdir -p "$tmp/dist"

  local arch; arch="$(uname -m)"
  if (( ! from_source )); then
    say "Looking up the latest release"
    local release
    local code
    code="$(curl -sSL --connect-timeout 15 --max-time 60 -o "$tmp/release.json" -w '%{http_code}' \
              -H 'Accept: application/vnd.github+json' \
              "https://api.github.com/repos/$repo/releases/latest")" \
      || die "couldn't reach GitHub. Check your connection and run this again."
    case "$code" in
      200) ;;
      404) die "there is no release yet at github.com/$repo. Try --from-source." ;;
      403|429) die "GitHub is rate-limiting this address (HTTP $code). Wait an hour, or try --from-source." ;;
      *) die "GitHub answered HTTP $code for the release list." ;;
    esac
    release="$(cat "$tmp/release.json")"
    # tag, then one "name url" line per asset this machine needs.
    local listing
    listing="$(python3 -c '
import json, sys
arch = sys.argv[1]
r = json.load(sys.stdin)
print(r.get("tag_name", "?"))
for a in r.get("assets", []):
    n = a["name"]
    if n == "install.sh" or n.endswith(f"-{arch}.pkg.tar.zst") or n.endswith(f"-{arch}.pkg.tar.zst.sha256"):
        print(n, a["browser_download_url"])
' "$arch" <<<"$release")" || die "couldn't read GitHub's answer about the latest release."
    local tag; tag="$(head -1 <<<"$listing")"
    if ! grep -q "\.pkg\.tar\.zst " <<<"$listing"; then
      note "Release $tag has no prebuilt package for $arch: building it from source instead."
      from_source=1
    elif ! grep -q '^install\.sh ' <<<"$listing" || ! grep -q '\.sha256 ' <<<"$listing"; then
      # Never swap silently for an unverified source build: this is a broken upload.
      die "release $tag is incomplete (its installer or checksum is missing). Try again later, or use --from-source."
    else
      note "Release $tag"
      local name url
      while read -r name url; do
        note "downloading $name"
        curl -fL --connect-timeout 15 --retry 2 --progress-bar -o "$tmp/dist/$name" "$url" </dev/null \
          || die "the download of $name failed."
      done < <(tail -n +2 <<<"$listing")
      local pkg; pkg="$(cd "$tmp/dist" && ls -1 ./*.pkg.tar.zst 2>/dev/null | head -1)"
      [[ -n "$pkg" && -s "$tmp/dist/${pkg#./}.sha256" ]] \
        || die "the package's own checksum file didn't download, so the package can't be checked."
    fi
  fi

  if (( from_source )); then
    say "Building Herdr Master from source"
    command -v git >/dev/null || die "git is needed to build from source (sudo pacman -S git)."
    # makepkg needs the compilers; -s installs the package's own dependencies.
    if ! pacman -Qq base-devel >/dev/null 2>&1; then
      note "installing base-devel (the compilers makepkg needs)"
      sudo pacman -S --needed base-devel </dev/tty || die "couldn't install base-devel."
    fi
    git clone --quiet --depth 1 "https://github.com/$repo" "$tmp/src" || die "couldn't download the source."
    (cd "$tmp/src/pkgbuild" && makepkg -s --needed </dev/tty) || die "the build failed (see above)."
    local pkg; pkg="$(ls "$tmp"/src/pkgbuild/herdr-master-*.pkg.tar.zst 2>/dev/null | sort -V | tail -1)"
    [[ -n "$pkg" ]] || die "makepkg finished but left no package."
    cp "$pkg" "$tmp/dist/"
    (cd "$tmp/dist" && sha256sum "$(basename "$pkg")" >"$(basename "$pkg").sha256")
    cp "$tmp/src/kit/install.sh" "$tmp/dist/install.sh"
  fi

  echo
  bash "$tmp/dist/install.sh" "${pass[@]}" </dev/tty

  if (( launch )) && command -v herdr-master >/dev/null && [[ -n "${WAYLAND_DISPLAY:-}" ]]; then
    say "Opening Herdr Master"
    # Already running, a second start only focuses that window: it keeps the
    # old version until it is closed and opened again.
    if pgrep -x herdr-master >/dev/null 2>&1; then
      note "It was already open: close it and open it again to run the version just installed."
    fi
    setsid -f herdr-master >/dev/null 2>&1 </dev/null
    # setsid -f returns at once whatever happens to the app, so look for it.
    sleep 2
    pgrep -x herdr-master >/dev/null 2>&1 \
      || note "it didn't stay open: start Herdr Master from the app launcher (Super + Space)."
  fi
}

main "$@"
