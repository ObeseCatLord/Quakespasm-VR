#!/usr/bin/env bash
# Desktop playtest using the local Workshop shell and Quake data.
set -euo pipefail
repo="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
default_build="$repo/build-drg"
if [[ -x "$default_build/karst-vaults/vkquake" ]]; then
    default_build="$default_build/karst-vaults"
elif [[ -x "$default_build/karst-full/vkquake" ]]; then
    default_build="$default_build/karst-full"
elif [[ -x "$default_build/karst-relief/vkquake" ]]; then
    default_build="$default_build/karst-relief"
fi
build="${KARST_BUILD_DIR:-$default_build}"
assets="${KARST_ASSETS:-$repo/run}"
play="${KARST_PLAY_DIR:-$build/karst-play}"
seed="${KARST_SEED:-1}"
recipe="${KARST_RECIPE:-7}"
if [[ ! "$recipe" =~ ^[1234567]$ ]]; then
    printf "KARST_RECIPE must be an integer from 1 to 7\n" >&2
    exit 2
fi
if [[ ! "$seed" =~ ^([1-9]|[1-7][0-9]|80)$ ]]; then
    printf "KARST_SEED must be an integer from 1 to 80\n" >&2
    exit 2
fi
relief=()
if (( recipe >= 4 )); then
    names=(warp roughness fit fractures ice)
    values=("${KARST_WARP:-100}" "${KARST_ROUGHNESS:-100}" "${KARST_FIT:-6}" "${KARST_FRACTURES:-1}" "${KARST_ICE:-1}")
    maxima=(150 150 12 1 1)
    for i in "${!names[@]}"; do
        value="${values[i]}"
        if [[ ! "$value" =~ ^(0|[1-9][0-9]{0,2})$ ]] || (( value > maxima[i] )); then
            printf 'KARST_%s needs an integer from 0 to %s\n' "${names[i]^^}" "${maxima[i]}" >&2
            exit 2
        fi
        relief+=("+terrain_relief_${names[i]}" "$value")
    done
fi
if (( recipe >= 5 )); then
    features="${KARST_FEATURES:-63}"
    fiends="${KARST_FIENDS:-12}"
    if [[ ! "$features" =~ ^(0|[1-9][0-9]?)$ ]] || (( features > 63 )); then
        printf 'KARST_FEATURES needs an integer from 0 to 63\n' >&2
        exit 2
    fi
    if [[ ! "$fiends" =~ ^(0|[1-9][0-9]?)$ ]] || (( fiends > 24 )); then
        printf 'KARST_FIENDS needs an integer from 0 to 24\n' >&2
        exit 2
    fi
    relief+=(+terrain_karst_features "$features" +terrain_karst_fiends "$fiends")
fi
menu="${KARST_MENU:-$(( recipe >= 6 ))}"
if [[ "$menu" != 0 && "$menu" != 1 ]]; then
    printf 'KARST_MENU needs 0 or 1\n' >&2
    exit 2
fi
if [[ "$recipe" == 6 ]]; then
    names=(vaults arches bridges ice_joints)
    values=("${KARST_VAULTS:-100}" "${KARST_ARCHES:-100}" "${KARST_BRIDGES:-100}" "${KARST_ICE_JOINTS:-100}")
    for i in "${!names[@]}"; do
        value="${values[i]}"
        if [[ ! "$value" =~ ^(0|[1-9][0-9]{0,2})$ ]] || (( value > 150 )); then
            printf 'KARST_%s needs an integer from 0 to 150\n' "${names[i]^^}" >&2
            exit 2
        fi
        relief+=("+terrain_karst_${names[i]}" "$value")
    done
fi
for file in "$build/vkquake" "$assets/id1/pak0.pak" "$assets/id1/maps/drgbox.bsp"; do
    if [[ ! -r "$file" ]]; then
        printf 'Karst Survey requires %s\n' "$file" >&2
        exit 1
    fi
done
mkdir -p "$play/id1/maps"
ln -sfn "$(realpath "$assets/id1/pak0.pak")" "$play/id1/pak0.pak"
ln -sfn "$(realpath "$assets/id1/maps/drgbox.bsp")" "$play/id1/maps/drgbox.bsp"
if [[ -f "$assets/id1/pak1.pak" ]]; then
    ln -sfn "$(realpath "$assets/id1/pak1.pak")" "$play/id1/pak1.pak"
fi
play="$(realpath "$play")"
capture_root="$play/id1/karst-runs"
mkdir -p "$capture_root"
capture="$(mktemp -d "$capture_root/seed-$seed-XXXXXXXX")"
demo="karst-runs/${capture##*/}/playthrough"
{
    printf 'started_utc=%s\nterrain_seed=%s\nterrain_recipe=%s\nmap=drgbox\nskill=1\n' "$(date -u +%FT%TZ)" "$seed" "$recipe"
    for ((i = 0; i < ${#relief[@]}; i += 2)); do
        printf '%s=%s\n' "${relief[i]#+}" "${relief[i+1]}"
    done
    printf 'menu=%s\n' "$menu"
    printf 'launcher_revision=%s\n' "$(git -C "$repo" rev-parse HEAD 2>/dev/null || printf unknown)"
    printf 'launcher_command='
    printf '%q ' "$0" "$@"
    printf '\n'
    sha256sum "$build/vkquake" "$play/id1/maps/drgbox.bsp" "$play/id1/"pak*.pak
} > "$capture/run.txt"
printf 'Karst recording directory: %s\n' "$capture"
lighting=()
controls=()
if (( recipe >= 5 )); then
    controls=(+bind F8 karst_rebuild +bind F9 karst_next)
fi
if (( recipe >= 4 )); then
    lighting=(+r_terrain_ambient 0.045 +r_terrain_lamp 150)
fi
if [[ "$menu" == 1 ]]; then
    entry=(+cl_startdemos 0 +cl_startmenu 0 +stopdemo +karst_menu_demo "$demo" +menu_karst)
else
    entry=(+record "$demo" drgbox)
fi
cd "$build"
exec ./vkquake -basedir "$play" -userdir "$play" -novr -window -width 1600 -height 900 \
    +terrain_karst "$recipe" +terrain_seed "$seed" +terrain_jetpack 0 +terrain_vault 0 +skill 1 \
    "${lighting[@]}" "${relief[@]}" "${entry[@]}" +bind f terrain_flare "${controls[@]}" "$@" > >(tee "$capture/console.log") 2>&1
