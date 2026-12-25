#!/bin/bash
# Domotica panel layout: no screen, no network.
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/nuvio-dompainel.XXXXXX")
trap 'rm -rf "$work"' EXIT
cc -O1 -g -Wall -Wextra -Isrc tests/dompainel.c -lm -o "$work/t"
"$work/t"
