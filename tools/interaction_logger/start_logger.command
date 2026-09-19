#!/bin/sh
# Leave this window open (minimised is fine) - it prints recording status.
cd "$(dirname "$0")"
if [ ! -x ".venv/bin/python" ]; then
  echo ".venv not found - run install.command first"
  exit 1
fi
exec .venv/bin/python logger_daemon.py "$@"
