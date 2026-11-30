#!/usr/bin/env bash
# Desktop playtest using the local Workshop shell and Quake data.
set -euo pipefail
repo="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
build="${KARST_BUILD_DIR:-$repo/build-drg}"
assets="${KARST_ASSETS:-$repo/run}"
play="${KARST_PLAY_DIR:-$build/karst-play}"
seed="${KARST_SEED:-1}"
if [[ ! "$seed" =~ ^([1-9]|[1-7][0-9]|80)$ ]]; then
    printf "KARST_SEED must be an integer from 1 to 80\n" >&2
    exit 2
fi
for file in "$build/vkquake" "$assets/id1/pak0.pak" "$assets/id1/maps/drgbox.bsp"; do
    if [[ ! -r "$file" ]]; then
        printf 'Karst Survey requires %s\n' "$file" >&2
        exit 1
    fi
done
mkdir -p "$play/id1/maps" "$play/user"
ln -sfn "$(realpath "$assets/id1/pak0.pak")" "$play/id1/pak0.pak"
ln -sfn "$(realpath "$assets/id1/maps/drgbox.bsp")" "$play/id1/maps/drgbox.bsp"
if [[ -f "$assets/id1/pak1.pak" ]]; then
    ln -sfn "$(realpath "$assets/id1/pak1.pak")" "$play/id1/pak1.pak"
fi
cd "$build"
exec ./vkquake -basedir "$play" -userdir "$play/user" -novr -window -width 1600 -height 900 \
    +terrain_karst 1 +terrain_seed "$seed" +terrain_jetpack 0 +terrain_vault 0 +skill 1 \
    +map drgbox +bind f terrain_flare "$@"
