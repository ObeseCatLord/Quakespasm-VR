#!/usr/bin/env bash
# Desktop (no headset) run of the giant spike: a 200 m death knight on a wide plain to grapple onto.
# Build its data first: tools/giant/build_giant.py (writes run/id1/progs/giant_hknight.mdl and
# run/id1/maps/giant.bsp). Extra arguments go to the engine, e.g. +giant_rate 1.
# 9 takes out the grapple (hold fire to throw and hang on; let go to drop), 1-8 the guns. Every gun
# has endless ammo and you are in god mode; rocket jumps work. giant_info prints where it is.
cd "$(dirname "$0")/.." && exec nix develop -c ./build-drg/vkquake -basedir "$PWD/run" -novr \
  +gl_farclip 32768 +sv_maxvelocity 8000 +workshop_grapple_range 9000 +workshop_grapple_speed 4000 \
  +workshop_grapple_pull 1100 +map giant "$@"
