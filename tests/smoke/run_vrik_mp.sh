#!/usr/bin/env bash
# Two VR clients on one co-op dedicated server: each must see the other with
# a tracked head and hands, drawn with VRIK (not the default animation), and
# the pose must change over time (the simulated headset moves).
#
#   run_vrik_mp.sh RUNTIME_DIR GAME_DATA_DIR GAME MAP MONADO_PREFIX
#
# GAME_DATA_DIR holds id1/ (registered or rerelease data) and GAME/. It is only
# read: a scratch base links its large files and copies small ones, and never
# links saves, so nothing the engine writes reaches the game data. Needs Xvfb
# and a Vulkan driver (lavapipe works); run it in a container or a private
# display. SMOKE_LOGS keeps the logs. SMOKE_EXPECT_DONOR requires each client's
# vrik_status donor line to name that donor (e.g. "classic player model");
# SMOKE_ALPHA_ARGS and SMOKE_BRAVO_ARGS add per-client arguments.
# SMOKE_EXPECT_WEAPON=1 also requires the other player's body to be drawn
# holding a weapon. SMOKE_EXPECT_CORPSE=1 then has bravo die and respawn, and
# requires alpha to draw the corpse left behind as bravo's avatar.
# SMOKE_MAX_STRETCH (e.g. 1.02) fails when a drawn body's bone length strays
# beyond that posed/bind ratio (the vrik_status "segments" line).
set -uo pipefail

runtime=$(realpath "$1"); data=$(realpath "$2"); game=$3; map=$4; monado=$(realpath "$5")
engine=$runtime/bin/vkquake
[ -x "$engine" ] || { echo "missing $engine" >&2; exit 2; }
[ -d "$data/id1" ] && [ -d "$data/$game" ] || { echo "missing $data/id1 or $data/$game" >&2; exit 2; }
work=$(mktemp -d)
logs=${SMOKE_LOGS:-$work/logs}
mkdir -p "$logs" "$work/base"
pids=()
cleanup() {
	for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null; done
	wait 2>/dev/null
	rm -rf -- "$work"
}
trap cleanup EXIT

# Large data (paks, maps, models) is linked; configs and other small files are
# copied so engine writes land in the scratch copy; saves are left out.
mirror() {
	local src=$1 dst=$2 entry name
	mkdir -p "$dst"
	for entry in "$src"/* "$src"/.[!.]*; do
		[ -e "$entry" ] || continue
		name=$(basename "$entry")
		case "$name" in *.sav|*.log|history.txt) continue ;; esac
		if [ -d "$entry" ] || [ "$(stat -c %s "$entry")" -gt 1048576 ]; then
			ln -s "$entry" "$dst/$name"
		else
			cp -- "$entry" "$dst/$name"
		fi
	done
}
mirror "$data/id1" "$work/base/id1"
[ "$game" = id1 ] || mirror "$data/$game" "$work/base/$game"
# Custom avatar packages are shared across mods, beside id1. They are copied:
# the engine refuses a symlinked player_models folder.
[ -d "$data/player_models" ] && cp -r -- "$data/player_models" "$work/base/player_models"

unset WAYLAND_DISPLAY XDG_SESSION_TYPE XR_RUNTIME_JSON PULSE_SERVER
export SDL_AUDIODRIVER=dummy XDG_CONFIG_HOME=$work/xdg
display=:$((90 + RANDOM % 100))
Xvfb "$display" -screen 0 1280x720x24 -nolisten tcp >"$logs/xvfb.log" 2>&1 &
pids+=($!)
for _ in $(seq 50); do xdpyinfo -display "$display" >/dev/null 2>&1 && break; sleep 0.2; done
export DISPLAY=$display SDL_VIDEODRIVER=x11

wait_for() {
	local end=$((SECONDS + $3))
	while ((SECONDS < end)); do
		grep -qE "$2" "$1" 2>/dev/null && return 0
		sleep 1
	done
	return 1
}
console_log() { echo "$work/home-$1/.local/share/vkQuake/qconsole.log"; }

# Dedicated server, console on a FIFO.
mkdir -p "$work/home-server"; slog=$(console_log server)
mkfifo "$work/server.fifo"
HOME=$work/home-server timeout 1800 "$engine" -dedicated 4 -condebug -basedir "$work/base" -game "$game" \
	-port 26110 ${SMOKE_DEVELOPER:+ +developer 1} +sv_coop_autosave 0 +coop 1 +skill 1 +map "$map" <"$work/server.fifo" >"$logs/server.out" 2>&1 &
pids+=($!)
exec {sfd}>"$work/server.fifo"
sleep 3; echo mapname >&"$sfd"
wait_for "$slog" "\"mapname\" is \"$map\"" 300 || { echo "FAIL server did not load $map"; exit 1; }

# Two clients, each with its own simulated headset and controllers.
start_client() {
	local name=$1 run=$work/xr-$1 json=$monado/share/openxr/1/openxr_monado.json extra=$2
	mkdir -p "$run" "$work/home-$name"
	XDG_RUNTIME_DIR=$run SIMULATED_ENABLE=1 SIMULATED_LEFT=simple SIMULATED_RIGHT=simple \
		XRT_COMPOSITOR_NULL=1 XRT_NO_STDIN=1 IPC_EXIT_ON_DISCONNECT=0 LD_LIBRARY_PATH=$monado/lib \
		"$monado/bin/monado-service" >"$logs/monado-$name.log" 2>&1 &
	pids+=($!)
	wait_for "$logs/monado-$name.log" "service has started" 30 || { echo "FAIL Monado for $name"; exit 1; }
	mkfifo "$work/$name.fifo"
	XDG_RUNTIME_DIR=$run XR_RUNTIME_JSON=$json HOME=$work/home-$name "$engine" -vr -consoleinput -condebug \
		-basedir "$work/base" -game "$game" -window -width 320 -height 240 \
		+name "$name" ${SMOKE_DEVELOPER:+ +developer 1} ${SMOKE_CLIENT_ARGS:-} $extra +connect 127.0.0.1:26110 <"$work/$name.fifo" >"$logs/client-$name.out" 2>&1 &
	pids+=($!)
}
start_client alpha "${SMOKE_ALPHA_ARGS:-}"
exec {afd}>"$work/alpha.fifo"
start_client bravo "${SMOKE_BRAVO_ARGS:-}"
exec {bfd}>"$work/bravo.fifo"

joined=0
for _ in $(seq 120); do
	sleep 5; echo status >&"$sfd"
	if grep -q "players: 2 active" "$slog"; then joined=1; break; fi
done
[ "$joined" = 1 ] || { echo "FAIL both clients did not join"; exit 1; }
# Idle players must not be killed by the map's monsters during the samples.
echo "sv_god all 1" >&"$sfd"
# Large maps take a while to settle on software rendering (SMOKE_SETTLE).
sleep "${SMOKE_SETTLE:-20}"
echo vr_player_rigs >&"$afd"
for round in 1 2; do
	echo "echo VRIK_ROUND_$round" >&"$afd"; echo vrik_status >&"$afd"
	echo "echo VRIK_ROUND_$round" >&"$bfd"; echo vrik_status >&"$bfd"
	sleep "${SMOKE_ROUND:-10}"
done
sleep 5
if [ -n "${SMOKE_EXPECT_CORPSE:-}" ]; then
	echo "sv_god all 0" >&"$sfd"; echo vrik_status >&"$afd"
	echo kill >&"$bfd"; sleep 4
	echo "echo VRIK_DEAD" >&"$afd"; echo "echo VRIK_DEAD" >&"$bfd"
	echo +jump >&"$bfd"; sleep 1; echo -jump >&"$bfd"; sleep 1
	echo +jump >&"$bfd"; sleep 1; echo -jump >&"$bfd"; sleep "${SMOKE_ROUND:-10}"
	echo "echo VRIK_RESPAWNED" >&"$bfd"; echo "status" >&"$sfd"
	echo "echo VRIK_CORPSE" >&"$afd"; echo vrik_status >&"$afd"; sleep 5
fi
failed=0
for client in alpha bravo; do
	log=$(console_log "$client"); cp "$log" "$logs/client-$client.log" 2>/dev/null
	sed -n '/VRIK_ROUND_2/,$p' "$log" | grep -m1 "local sender" | sed "s/^/$client /"
	donor=$(sed -n '/VRIK_ROUND_2/,$p' "$log" | sed -n 's/^vrik_status: donor //p' | head -1)
	echo "$client donor: ${donor:-none}"
	[ "$client" = alpha ] && grep -iE "rig|player" "$log" | grep -iE "vr_player_rigs|uses|rig" | head -5 | sed "s/^/$client rigs: /"
	r1=$(sed -n '/VRIK_ROUND_1/,/VRIK_ROUND_2/p' "$log" | grep "^vrik_status: [0-9]" | head -1)
	r2=$(sed -n '/VRIK_ROUND_2/,$p' "$log" | grep "^vrik_status: [0-9]" | head -1)
	echo "$client round 1: ${r1:-none}"
	echo "$client round 2: ${r2:-none}"
	seg=$(sed -n '/VRIK_ROUND_2/,$p' "$log" | grep -m1 "^vrik_status: segments")
	echo "$client ${seg:-segments: none}"
	if [ -n "${SMOKE_MAX_STRETCH:-}" ] && [ -n "$seg" ] &&
		! awk -v limit="$SMOKE_MAX_STRETCH" '{ for (i = 1; i < NF; ++i) { if ($i == "min") lo = $(i + 1); if ($i == "max") hi = $(i + 1) } }
			END { exit !(lo != "" && hi <= limit && lo >= 2 - limit) }' <<<"$seg"; then
		echo "FAIL $client: the other player's body stretches bones beyond $SMOKE_MAX_STRETCH"; failed=1
	fi
	tracked=$(sed -n 's/.*, tracked \([0-9]*\),.*/\1/p' <<<"$r2"); drawn=$(sed -n 's/.*drawn VRIK \([0-9]*\)[,;].*/\1/p' <<<"$r2")
	armed=$(sed -n 's/.*with weapon \([0-9]*\)[,;].*/\1/p' <<<"$r2")
	if [ -n "${SMOKE_EXPECT_CORPSE:-}" ] && [ "$client" = alpha ]; then
		rc=$(sed -n '/VRIK_CORPSE/,$p' "$log" | grep -m1 "^vrik_status: [0-9]* \"bravo\"")
		echo "alpha after bravo died: ${rc:-none}"
		corpses=$(sed -n 's/.*, corpses \([0-9]*\);.*/\1/p' <<<"$rc")
		[ "${corpses:-0}" -gt 0 ] || { echo "FAIL alpha: bravo's corpse was not drawn as bravo's avatar"; failed=1; }
	fi
	head1=$(grep -o "; head ([^)]*)" <<<"$r1"); head2=$(grep -o "; head ([^)]*)" <<<"$r2")
	if [ -n "${SMOKE_EXPECT_DONOR:-}" ] && [ "$donor" != "$SMOKE_EXPECT_DONOR" ]; then
		echo "FAIL $client: donor is \"${donor:-none}\", expected \"$SMOKE_EXPECT_DONOR\""; failed=1
	elif [ "${tracked:-0}" -eq 0 ] || [[ ! "$r2" =~ "; left (" ]] || [[ ! "$r2" =~ "; right (" ]]; then
		echo "FAIL $client: the other player's tracked head and hands did not arrive"; failed=1
	elif [ "${drawn:-0}" -eq 0 ]; then
		echo "FAIL $client: the other player was never drawn with VRIK (default animation)"; failed=1
	elif [ -n "${SMOKE_EXPECT_WEAPON:-}" ] && [ "${armed:-0}" -eq 0 ]; then
		echo "FAIL $client: the other player's body was drawn without a weapon"; failed=1
	elif [ -z "$head1" ] || [ "$head1" = "$head2" ]; then
		echo "FAIL $client: the other player's head pose did not change between samples"; failed=1
	fi
done
cp "$slog" "$logs/server.log" 2>/dev/null
grep -hE "Host_Error|Sys_Error|Segmentation" "$logs"/*.out "$logs"/*.log 2>/dev/null | head -3 | sed 's/^/FATAL /'
echo "logs: $logs"
[ "$failed" = 0 ] && echo "VRIK multiplayer passed: $game/$map" || { echo "VRIK multiplayer FAILED: $game/$map"; exit 1; }
