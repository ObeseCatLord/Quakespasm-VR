#!/usr/bin/env bash
set -euo pipefail

root=$(git -C "$(dirname "${BASH_SOURCE[0]}")/.." rev-parse --show-toplevel)
assets=${QSVR_SUPPLY_ASSETS:-/home/obesecatlord/Windows/Games/quakespasm_straight}
binary=${QSVR_SUPPLY_BINARY:-"$root/build-o0/vkquake"}
stage=$(mktemp -d "${TMPDIR:-/tmp}/coop-supply.XXXXXX")
trap 'rm -r -- "$stage"' EXIT

if [[ ! -x "$binary" ]]; then
    printf 'Set QSVR_SUPPLY_BINARY to an unoptimized debug build.\n' >&2
    exit 2
fi

stage_mod() {
    local mod=$1
    if [[ ! -d "$assets/$mod" ]]; then
        printf 'Missing installed mod %s\n' "$mod" >&2
        exit 2
    fi
    mkdir -p "$stage/$mod"
    local asset
    for asset in "$assets/$mod"/{*.pak,progs.dat,maps,progs,gfx,gfx.wad,sound,music,particles}; do
        if [[ -e "$asset" && ! -e "$stage/$mod/${asset##*/}" ]]; then
            ln -s -- "$asset" "$stage/$mod/${asset##*/}"
        fi
    done
}

run_case() {
    local mod=$1 map=$2 pickup=${3:-item_health} think=${4:-SUB_regen}
    stage_mod "$mod"
    SUPPLY_TEST_MOD="$mod" SUPPLY_TEST_CLASS="$pickup" SUPPLY_TEST_THINK="$think" \
        SUPPLY_TEST_REQUIRED_FLAG="${5:-0}" \
        SUPPLY_TEST_SAVE="$stage/round-trip.sav" \
        timeout 30s gdb -nx -q -batch -x "$root/tests/coop_supply_runtime.gdb" --args \
        "$binary" -nohome -basedir "$stage" -game "$mod" -dedicated 2 -port 0 \
        +sv_coop_autosave 0 +coop 1 +map "$map"
}

stage_mod id1
run_case id1 e1m1 item_shells
run_case id1 e1m1
run_case alk alk_bdown
run_case alk alk_caustic item_armor_shard
run_case qbj3 qbj3_annihilazor
run_case qbj3 qbj3_annihilazor item_armor_shard
run_case hrot_jam hrot_fhk1
run_case hrot_jam hrot_draqu item_armor1
run_case dwellv2p2 d1m1 item_armor1
run_case ad ad_azad item_armor1 item_respawn
run_case ad ad_ac item_spikes item_respawn 2
run_case peril3.0 540fathoms item_health item_respawn
run_case mjolnir mj4m1 item_health item_respawn
run_case quoth e1m1quoth
