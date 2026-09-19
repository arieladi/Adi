#!/bin/sh
# One-time setup: private venv next to this script, then dependencies.
# Double-clickable in Finder, or: sh install.command
set -e
cd "$(dirname "$0")"
if [ ! -x ".venv/bin/python" ]; then
  echo "creating .venv"
  python3 -m venv .venv
fi
.venv/bin/python -m pip install --upgrade pip
.venv/bin/python -m pip install -r requirements.txt
cat <<'MSG'

done. start the logger with start_logger.command

macOS will need three privacy grants before anything is recorded, all under
System Settings > Privacy & Security, all for whichever app you start it from
(Terminal, iTerm, ...) rather than for python itself:

  Screen Recording   Accessibility   Input Monitoring

start_logger.command names the ones that are missing and refuses to run without
them, because every one of them fails silently.
MSG
