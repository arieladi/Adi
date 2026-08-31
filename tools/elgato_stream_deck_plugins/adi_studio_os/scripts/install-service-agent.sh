#!/usr/bin/env bash
# Register (or remove) the LaunchAgent that keeps the Studio OS backend service
# alive. NOTHING ELSE — no plugin copy, no profile regeneration.
#
#   ./scripts/install-service-agent.sh            register + start
#   ./scripts/install-service-agent.sh --status   is it registered and running?
#   ./scripts/install-service-agent.sh --remove    unregister and stop
#
# WHY THIS EXISTS AS ITS OWN SCRIPT
#
# The agent was always part of install-mac.sh, behind an interactive prompt. But
# that script also regenerates the Stream Deck profile, which Adi has explicitly
# ruled out ("Sync the plugin folder only. The full installer also regenerates my
# profile, which I do not want touched"). So on this machine the service has only
# ever been the process deploy-mac.sh last started with `nohup` — and that dies on
# reboot, on logout, and on any SIGTERM to its process group. Twice now the surface
# has silently greyed out for exactly that reason: every OS control, the traffic
# lights, the numpad and the window keys go through the service, and with it gone
# they dim or disappear with nothing on the device to say why.
#
# The plist is byte-for-byte the one install-mac.sh writes, same label, so the two
# routes cannot drift into registering two different agents.
#
# SUPERVISION IS NOT FREE. A launchd-owned service is its own TCC responsible
# process and starts with NO Accessibility grant, so until that grant is given every
# keystroke-driven OS action fails SILENTLY while the surface looks perfectly
# healthy. This script probes for exactly that at the end. Read what it prints.
set -euo pipefail

SUPPORT="$HOME/Library/Application Support/com.elgato.StreamDeck"
PLUGINS="$SUPPORT/Plugins"
SERVICE_DST="$PLUGINS/com.adiariel.studioos.service"
AGENT_ID="com.adiariel.studioos.service"
AGENT_PLIST="$HOME/Library/LaunchAgents/$AGENT_ID.plist"
LOG_DIR="$HOME/Library/Logs/StudioOS"
DOMAIN="gui/$(id -u)"

say()  { printf '\033[36m==>\033[0m %s\n' "$*"; }
warn() { printf '\033[33m!!\033[0m %s\n' "$*"; }
die()  { printf '\033[31mxx\033[0m %s\n' "$*" >&2; exit 1; }

# Prefer the Node the Stream Deck app already ships — identical to install-mac.sh's
# find_node, and it picks the NEWEST version directory rather than a pinned one, so
# an Elgato update that moves NodeJS/20.20.0 does not need this file edited. It
# DOES need the agent re-registered, because the plist stores a resolved path.
find_node() {
  local newest
  newest="$(ls -1d "$SUPPORT/NodeJS"/*/ 2>/dev/null | sort -V | tail -1 || true)"
  if [ -n "$newest" ] && [ -x "${newest}node" ]; then
    printf '%s' "${newest}node"; return 0
  fi
  command -v node 2>/dev/null || return 1
}

case "${1:-}" in
  --status)
    if [ -f "$AGENT_PLIST" ]; then say "plist present: $AGENT_PLIST"
    else warn "no plist — the service is NOT supervised and will die on reboot"; fi
    launchctl print "$DOMAIN/$AGENT_ID" >/dev/null 2>&1 \
      && say "agent registered in $DOMAIN" || warn "agent not registered"
    pgrep -f "studioos.service/index.js" >/dev/null \
      && say "service process is UP" || warn "service process is DOWN"
    exit 0
    ;;
  --remove)
    launchctl bootout "$DOMAIN/$AGENT_ID" 2>/dev/null || true
    rm -f "$AGENT_PLIST"
    say "agent removed. The service is unsupervised again — start it by hand with"
    say "  \"$(find_node || echo node)\" \"$SERVICE_DST/index.js\""
    exit 0
    ;;
  ""|--install) ;;
  *) die "unknown argument: $1 (use --status, --remove, or no argument)" ;;
esac

[ -f "$SERVICE_DST/index.js" ] || die "no deployed service at $SERVICE_DST — run ./scripts/deploy-mac.sh first"
NODE_BIN="$(find_node)" || die "no Node runtime found (expected one under $SUPPORT/NodeJS)"
say "using node: $NODE_BIN"

mkdir -p "$LOG_DIR" "$(dirname "$AGENT_PLIST")"
cat > "$AGENT_PLIST" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>Label</key><string>$AGENT_ID</string>
  <key>ProgramArguments</key>
  <array>
    <string>$NODE_BIN</string>
    <string>$SERVICE_DST/index.js</string>
  </array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>StandardOutPath</key><string>$LOG_DIR/service.log</string>
  <key>StandardErrorPath</key><string>$LOG_DIR/service.log</string>
</dict>
</plist>
PLIST

# Any process already holding port 9011 must go, or launchd's copy cannot bind and
# KeepAlive turns that into a restart loop.
pkill -f "studioos.service/index.js" 2>/dev/null || true
launchctl bootout "$DOMAIN/$AGENT_ID" 2>/dev/null || true
launchctl bootstrap "$DOMAIN" "$AGENT_PLIST"

# VERIFY BY EXECUTING, not by trusting the exit code: poll for the real process.
# 30 s, not 10: launchd enforces a respawn THROTTLE (~10 s minimum between starts),
# so a bootstrap that follows a recent stop can legitimately take longer than a
# short poll allows. A 10 s window made this script die with "registered but not
# running" while launchd was about to start it two seconds later.
for _ in $(seq 1 60); do
  pgrep -f "studioos.service/index.js" >/dev/null && break
  sleep 0.5
done
pgrep -f "studioos.service/index.js" >/dev/null \
  || die "registered but not running — check $LOG_DIR/service.log"
say "service registered and running — it now starts at login and restarts if it dies"

# ---------------------------------------------------------------------------
# THE CHECK THAT MATTERS, AND IT COST A BROKEN AFTERNOON TO LEARN.
#
# "Running" is not "working". macOS attributes Accessibility ("send keystrokes")
# to the RESPONSIBLE PROCESS. A service started from a terminal inherits that
# terminal's grant; a service started by LAUNCHD is its own responsible process
# and has NO grant, so every osascript action fails with
#
#     System Events got an error: osascript is not allowed to send keystrokes. (1002)
#
# The surface then looks completely healthy — tiles lit, dials painted, nothing
# dimmed, because the service IS connected — and not one OS key does anything.
# That is strictly WORSE than the service being down, which at least greys out.
#
# So this asks the SERVICE to perform a real keystroke and reports what came
# back. Never "registered, done".
# ---------------------------------------------------------------------------
probe_keystrokes() {
  local nodebin; nodebin="$(command -v node || true)"
  [ -n "$nodebin" ] || return 2                      # no node with global WebSocket
  "$nodebin" -e '
    const ws = new WebSocket("ws://127.0.0.1:9011");
    const inbox = [];
    ws.addEventListener("message", (e) => { try { inbox.push(JSON.parse(e.data)); } catch {} });
    ws.addEventListener("error", () => process.exit(2));
    ws.addEventListener("open", () => {
      // os.scroll is one arrow key — the least intrusive keystroke there is.
      ws.send(JSON.stringify({ t: "os.scroll", id: 1, axis: "y", delta: 1 }));
      setTimeout(() => {
        const r = inbox.find((m) => m.id === 1);
        process.exit(r && r.result === true ? 0 : 1);
      }, 2500);
    });
  ' 2>/dev/null
}

probe_keystrokes; rc=$?
case $rc in
  0) say "VERIFIED: the service can send keystrokes — OS keys and dials will work" ;;
  2) warn "could not probe (no node with a global WebSocket). Turn a dial, then check:"
     warn "  grep 'not allowed to send keystrokes' $LOG_DIR/service.log" ;;
  *)
     warn "======================================================================"
     warn "REGISTERED, BUT THE SERVICE CANNOT SEND KEYSTROKES."
     warn ""
     warn "Every OS key and dial — scroll, zoom, apps, tabs, the window layouts,"
     warn "the traffic lights and the numpad — will do NOTHING, while the surface"
     warn "still looks perfectly healthy. Grant Accessibility to the binary the"
     warn "agent runs, then re-run this script:"
     warn ""
     warn "  System Settings > Privacy & Security > Accessibility  ->  + and add"
     warn "  $NODE_BIN"
     warn ""
     warn "  open 'x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility'"
     warn ""
     warn "Or step back to the unsupervised process, which inherits the launching"
     warn "terminal's grant and works at once but dies on reboot:"
     warn "  ./scripts/install-service-agent.sh --remove"
     warn "======================================================================"
     ;;
esac
say "logs: $LOG_DIR/service.log"
say "undo: ./scripts/install-service-agent.sh --remove"
