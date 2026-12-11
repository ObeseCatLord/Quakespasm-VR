# Immersive melee

With immersive melee enabled in VR options, recognized melee weapons use swings
to request the mod's normal attack input. Basic melee uses a swing in place of
the attack trigger, and the held VR model stays in its ready pose. Native QuakeC
retains damage, range, timing, sounds, effects and its internal attack sequence.
Turning immersive melee off restores
ordinary trigger attacks and animation; desktop input is unchanged. While a
gesture-melee weapon is held the aim laser is hidden.

Standard axe paths and existing known axe/wrench/sword/fist conventions are
recognized by default. Other models use the shared profile opt-in below. A
gesture pulse works without a dedicated server capability.

HROT Jam's supported normal and golden sickles, Episode Enyo's sword, Brutalist
Jam III's melee weapons, and Dwell's berserk axes use native attack input for
swings. Bonk Jam uses tracked contact for floor and wall movement, and its
native hammer fan for enemy hits. The fan reaches 128 units along its center
ray. `sv_immersive_melee -1` enables the Bonk gesture in local single-player.
A co-op host can enable it with `1` or disable it with `0`.

The Altar of Storms longsword retains its trigger hold and release for a charged
attack, and a swing by itself starts a quick attack. Verified Mjolnir hybrids
and the Scourge/MG3 hammers can start their native sequence with a gesture.
Holding the trigger still runs the original sequence, including any combo
stages. Chainsaws keep sustained trigger control.

With the negotiated Mjolnir or Drake throw profile, grip the weapon hand before
pressing the attack trigger, make a tossing motion, and release the trigger
during the stroke. The grip distinguishes a toss from an ordinary trigger
press or hold. Throw direction follows the stroke;
the mod checks the equipped weapon, ammo, and cooldown and handles the
projectile and its return. Peers without the capability retain native input.

Other weapon models can opt in through the existing `vr_weapons.txt` file:

```text
{
    viewmodel progs/v_sword.mdl
    melee 1
    melee_speed 1.0
}
```

`melee 0` disables generic recognition for that model, including the standard
axe convention. `melee_speed` sets the gesture threshold in metres/second,
between 0.25 and 10; its default is 1.75. A swing also needs the hand (the grip
end of the weapon) to travel `vr_melee_swing_distance` metres during the
stroke (archived, default 0.2), so wrist flicks of a long blade do not attack. `melee_frame N` selects the held ready
frame (integer 0..65535, default 0). A frame beyond the selected asset's frame
count uses frame 0. Existing generated split weapon/fist meshes keep their
recipe's ready pose. The shared classification controls gestures, trigger
suppression and steady VR weapon presentation.

Gesture sensing normally uses the grip and the calibrated muzzle point.
Optional `melee_base x y z` and `melee_tip x y z` specify points in scaled
model-local coordinates, before the renderer's held transform. They improve
rotation sensing for long weapons. These points do not change native damage
range. Use the same selected geometry/calibration as the visible weapon;
replacement meshes may need different endpoints. No multiplayer-only offsets
are introduced.

A gesture requests one native attack. Aim assistance considers the hand's path
and directions sampled during that swing. It uses the weapon's gameplay reach
where known, including the full 96 units of Dwell's berserk axes. The 64-unit
default applies only to aim assistance. QuakeC runs its full trace range on
every swing. When two targets in the stroke fit a known native multi-hit fan,
the strike is aimed to put both in that fan. Native traces still decide actual
hits, deduplication and obstructions.
Native cooldown may reject a pulse; some mods require holding attack or schedule
their own multiple effects. The fallback neither retries until damage occurs
nor replaces these behaviors. Very rapid gestures before a command is sent
coalesce like ordinary input edges.

Single weapons sense the dominant hand. Known paired melee weapons sense both
hands independently; simultaneous swings request one native attack input. The
mod chooses its native attack sequence and hand, rather than receiving a new
per-hand damage protocol. Trigger bindings for jump and menu/calibration controls
remain usable; gameplay attack bindings are suppressed for gesture-mode melee.
