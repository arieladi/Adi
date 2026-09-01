#!/usr/bin/env bash
# Make the Studio OS backend service survive a restart. NOTHING ELSE — no plugin
# copy, no profile regeneration.
#
#   ./scripts/install-service-agent.sh            register + start + VERIFY
#   ./scripts/install-service-agent.sh --status   registered? running? permitted?
#   ./scripts/install-service-agent.sh --remove   unregister, back to unsupervised
#
# WHY THIS IS ITS OWN SCRIPT
#
# The LaunchAgent has always been part of install-mac.sh, behind a prompt. But that
# script also regenerates the Stream Deck profile, which Adi has ruled out ("sync the
# plugin folder only"). So supervision was welded to a script he was right to refuse,
# and the service was only ever whatever deploy-mac.sh last `nohup`'d — which dies on
# reboot, on logout, and on any SIGTERM to its process group. `nohup` ignores SIGHUP
# and does nothing about that. A restart that is not supervised is not a fix.
#
# ============================ THE TRAP, AND IT COST A DAY =====================
#
# "Running" is NOT "working". macOS attributes Accessibility ("send keystrokes") to
# the RESPONSIBLE PROCESS. A service started from a terminal inherits that terminal's
# grant; a service started by LAUNCHD is its own responsible process, so unless the
# binary it runs has its OWN grant, every osascript action fails with
#
#     System Events got an error: osascript is not allowed to send keystrokes. (1002)
#
# and the surface looks PERFECTLY HEALTHY while it happens — tiles lit, dials
# painted, `service online`, `surface COMPLETE`, and not one OS key doing anything.
# That is strictly worse than the service being down, which at least greys out.
#
# So this script does two things no earlier version did:
#   1. it PROBES, by asking the service to send a real keystroke over the socket, and
#   2. if the probe fails it PUTS EVERYTHING BACK — boots the agent out, deletes the
#      plist, restarts the unsupervised copy — so a run of this script can never
#      leave the device less usable than it found it.
#
# Probing by calling service/os.js from a test would prove NOTHING: that measures the
# test runner's grant, not the service's, and that distinction IS the bug.
# =============================================================================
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

# The Node the Stream Deck app already ships — same logic as install-mac.sh, and it
# takes the NEWEST version directory rather than a pinned one. Note the plist stores
# a RESOLVED path, so an Elgato update that ships a new Node needs this script re-run.
find_node() {
  local newest
  newest="$(ls -1d "$SUPPORT/NodeJS"/*/ 2>/dev/null | sort -V | tail -1 || true)"
  if [ -n "$newest" ] && [ -x "${newest}node" ]; then
    printf '%s' "${newest}node"; return 0
  fi
  command -v node 2>/dev/null || return 1
}

start_unsupervised() {
  mkdir -p "$LOG_DIR"
  nohup "$1" "$SERVICE_DST/index.js" >> "$LOG_DIR/service.log" 2>&1 &
  disown
  for _ in $(seq 1 20); do pgrep -f "studioos.service/index.js" >/dev/null && return 0; sleep 0.5; done
  return 1
}

# Ask the SERVICE to perform a real keystroke. 0 = permitted, 1 = denied, 2 = unknown.
probe_keystrokes() {
  local nodebin; nodebin="$(command -v node || true)"
  [ -n "$nodebin" ] || return 2                     # needs a node with global WebSocket
  "$nodebin" -e '
    // RETRY THE CONNECT. The process existing is not the socket accepting: judging a
    // service that has not finished listening reads as "denied" and would roll back a
    // perfectly good install. Only a CONNECTED-then-denied result means denied.
    const connect = (left) => new Promise((resolve) => {
      const ws = new WebSocket("ws://127.0.0.1:9011");
      const inbox = [];
      ws.addEventListener("message", (e) => { try { inbox.push(JSON.parse(e.data)); } catch {} });
      ws.addEventListener("error", () => {
        if (left <= 0) return resolve(2);
        setTimeout(() => connect(left - 1).then(resolve), 1000);
      });
      ws.addEventListener("open", () => {
        ws.send(JSON.stringify({ t: "os.scroll", id: 1, axis: "y", delta: 1 }));  // one arrow key
        setTimeout(() => {
          const r = inbox.find((m) => m.id === 1);
          resolve(r && r.result === true ? 0 : 1);
        }, 2500);
      });
    });
    connect(12).then((code) => process.exit(code));
  ' 2>/dev/null
}

case "${1:-}" in
  --status)
    [ -f "$AGENT_PLIST" ] && say "plist present: $AGENT_PLIST" \
      || warn "no plist — the service is NOT supervised and will die on restart"
    launchctl print "$DOMAIN/$AGENT_ID" >/dev/null 2>&1 \
      && say "agent registered in $DOMAIN" || warn "agent not registered"
    if pgrep -f "studioos.service/index.js" >/dev/null; then
      say "service process is UP"
      probe_keystrokes && prc=0 || prc=$?
      case $prc in
        0) say "and it CAN send keystrokes — OS keys and dials work" ;;
        1) warn "but it CANNOT send keystrokes — grant Accessibility to the binary it runs" ;;
        *) warn "could not probe (no node with a global WebSocket)" ;;
      esac
    else
      warn "service process is DOWN"
    fi
    exit 0
    ;;
  --remove)
    launchctl bootout "$DOMAIN/$AGENT_ID" 2>/dev/null || true
    rm -f "$AGENT_PLIST"
    NODE_BIN="$(find_node)" || die "no Node runtime found"
    start_unsupervised "$NODE_BIN" \
      && say "agent removed; unsupervised service restarted (dies on next restart)" \
      || warn "agent removed, but the service did not come back — start it by hand:
     \"$NODE_BIN\" \"$SERVICE_DST/index.js\""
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

# Anything already on port 9011 must go, or launchd's copy cannot bind and KeepAlive
# turns that into a restart loop.
pkill -f "studioos.service/index.js" 2>/dev/null || true
launchctl bootout "$DOMAIN/$AGENT_ID" 2>/dev/null || true
launchctl bootstrap "$DOMAIN" "$AGENT_PLIST"

# 30 s, not 10: launchd enforces a ~10 s respawn THROTTLE, so a bootstrap that
# follows a recent stop can legitimately take longer than a short poll allows.
for _ in $(seq 1 60); do
  pgrep -f "studioos.service/index.js" >/dev/null && break
  sleep 0.5
done
pgrep -f "studioos.service/index.js" >/dev/null \
  || die "registered but not running — check $LOG_DIR/service.log"
say "service registered and running"

# `probe; rc=$?` ABORTS under `set -e` before rc is assigned — which killed the
# self-revert on its first real run. Capture with && / || instead.
probe_keystrokes && rc=0 || rc=$?
case $rc in
  0)
    say "VERIFIED: it can send keystrokes — OS keys and dials work"
    say "the service now starts at login and restarts if it dies"
    ;;
  2)
    warn "could not probe (no node with a global WebSocket). Turn a dial, then check:"
    warn "  grep 'not allowed to send keystrokes' $LOG_DIR/service.log"
    ;;
  *)
    # SELF-REVERT. Never leave the device worse than we found it.
    warn "the supervised service CANNOT send keystrokes — ROLLING BACK"
    launchctl bootout "$DOMAIN/$AGENT_ID" 2>/dev/null || true
    rm -f "$AGENT_PLIST"
    start_unsupervised "$NODE_BIN" && warn "rolled back: unsupervised service running again" \
                                   || warn "rolled back, but the service is DOWN — start it by hand"
    warn ""
    warn "To make supervision work, grant Accessibility to the binary the agent runs,"
    warn "then re-run this script:"
    warn "  System Settings > Privacy & Security > Accessibility  ->  +  and add"
    warn "  $NODE_BIN"
    warn "  open 'x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility'"
    exit 1
    ;;
esac
say "logs: $LOG_DIR/service.log"
say "undo: ./scripts/install-service-agent.sh --remove"
