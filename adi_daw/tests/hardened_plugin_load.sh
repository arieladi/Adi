#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# A build signed with the hardened runtime and ADI's entitlements must still load plug-ins
# from other developers (2 December 2026: with audio-input alone, macOS library validation
# refused every VST3 and CLAP, ADI's own test fixture included).
#   hardened_plugin_load.sh <probe> <adi_app.entitlements> <plug-in binary>...
set -eu
probe=$1 entitlements=$2
shift 2
work=$(mktemp -d "${TMPDIR:-/tmp}/adi-hardened.XXXXXX")
trap 'rm -rf "$work"' EXIT
cp "$probe" "$work/probe"
codesign --force --sign - --options runtime --entitlements "$entitlements" "$work/probe"
codesign -dv "$work/probe" 2>&1 | grep -q 'runtime' || { echo "the probe is not signed with the hardened runtime"; exit 1; }
"$work/probe" "$@"
