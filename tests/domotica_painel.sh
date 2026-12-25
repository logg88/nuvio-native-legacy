#!/bin/bash
# Domotica panel in the player: no screen, no network (Linux linker flags).
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/nuvio-dompanel.XXXXXX")
trap 'rm -rf "$work"' EXIT
case "$(uname)" in
  Darwin) extra="-I/opt/homebrew/include -L/opt/homebrew/lib -Wl,-undefined,dynamic_lookup" ;;
  *)      extra="-no-pie -Wl,--unresolved-symbols=ignore-all" ;;
esac
cc -O1 -g -Wall -Isrc $extra tests/domotica_painel.c -lSDL2 -lpthread -lm -o "$work/t"
timeout 30 "$work/t"
