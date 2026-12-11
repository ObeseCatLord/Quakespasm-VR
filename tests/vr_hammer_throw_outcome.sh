#!/usr/bin/env bash
set -euo pipefail

root=$(git -C "$(dirname "${BASH_SOURCE[0]}")/.." rev-parse --show-toplevel)
assets=${QSVR_TEST_ASSETS:-/home/obesecatlord/Windows/Games/quakespasm_straight}
binary=${QSVR_TEST_BINARY:-"$root/build-debug/vkquake"}
stage=$(mktemp -d "${TMPDIR:-/tmp}/qsvr-hammer-outcome.XXXXXX")
trap 'rm -rf -- "$stage"' EXIT

[[ -x "$binary" && -f "$assets/id1/pak0.pak" ]] || {
    echo 'missing debug executable or installed id1 PAK' >&2
    exit 2
}

mkdir "$stage/id1"
shopt -s nullglob
for pack in "$assets/id1"/pak*.pak; do
    ln -s -- "$pack" "$stage/id1/${pack##*/}"
done
for game in mjolnir Tershibboleth; do
    mkdir "$stage/$game"
    for asset in "$assets/$game"/{pak*.pak,progs.dat,progs,maps,models,gfx,gfx.wad,sound,textures,sprites,particles,effectinfo.txt}; do
        if [[ -e "$asset" ]]; then
            ln -s -- "$asset" "$stage/$game/${asset##*/}"
        fi
    done
    map=start
    [[ "$game" != mjolnir ]] || map=mj4m1
    THROW_TEST_GAME=$game gdb -nx -q -batch -x "$root/tests/vr_hammer_throw_outcome.gdb" --args \
        "$binary" -basedir "$stage" -game "$game" -dedicated 2 -noudp -nosound \
        +sv_coop_autosave 0 +sv_immersive_melee 1 +map "$map"
done
