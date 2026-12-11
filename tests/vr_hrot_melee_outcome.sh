#!/usr/bin/env bash
set -euo pipefail

root=$(git -C "$(dirname "${BASH_SOURCE[0]}")/.." rev-parse --show-toplevel)
assets=${QSVR_TEST_ASSETS:-/home/obesecatlord/Windows/Games/quakespasm_straight}
binary="$root/build-debug/vkquake"
game=$(mktemp -d "${TMPDIR:-/tmp}/hrot-melee-outcome.XXXXXX")
trap 'rm -rf -- "$game"' EXIT

[[ -x "$binary" && -f "$assets/id1/pak0.pak" && -f "$assets/hrot_jam/progs.dat" ]] || {
  echo 'missing debug executable or installed HROT Jam/id1 data' >&2
  exit 2
}
mkdir -p "$game/id1" "$game/hrot_jam"
for pak in "$assets"/id1/pak*.pak; do
  ln -s -- "$pak" "$game/id1/${pak##*/}"
done
for name in maps progs sound gfx music progs.dat gfx.wad; do
  ln -s -- "$assets/hrot_jam/$name" "$game/hrot_jam/$name"
done
gdb -q -batch -x "$root/tests/vr_hrot_melee_outcome.gdb" --args \
  "$binary" -basedir "$game" -game hrot_jam -dedicated 2 -noudp -nosound \
  +sv_autosave 0 +sv_coop_autosave 0 +coop 1 +map start
