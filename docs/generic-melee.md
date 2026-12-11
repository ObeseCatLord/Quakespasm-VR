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

The exact supported server programs for HROT Jam, Bonk Jam, Episode Enyo,
Brutalist Jam III, and Dwell's berserk weapon also use validated physical
contact. These profiles follow `sv_immersive_melee`. The default `-1` enables
them for local single-player. A co-op host can opt in with
`sv_immersive_melee 1` or disable them with `sv_immersive_melee 0`.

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
recipe's ready pose. The shared classification controls gestures, physical attack
suppression and steady VR weapon presentation.

Gesture sensing normally uses the grip and the calibrated muzzle point.
Optional `melee_base x y z` and `melee_tip x y z` specify points in scaled
model-local coordinates, before the renderer's held transform. They improve
rotation sensing for long weapons. These points do not change native damage
range. Use the same selected geometry/calibration as the visible weapon;
replacement meshes may need different endpoints. No multiplayer-only offsets
are introduced.

A gesture requests an ordinary attack-button pulse, not direct blade damage.
The strike command's aim points at the first monster the blade passed through
during the swing (within 64 units from the hand by default, or the verified
longer reach for the Altar of Storms longsword and Dwell's berserk axe), so the
mod's straight-ahead melee trace lands on what the blade crossed. That is one
target per swing; several monsters in one swing would need server-side damage.
Native cooldown may reject a pulse; some mods require holding attack or schedule
their own multiple effects. The fallback neither retries until damage occurs
nor replaces these behaviors. Very rapid gestures before a command is sent
coalesce like ordinary input edges. The mod determines the target and reach;
there is no universal physical parry or edge-contact guarantee.

Single weapons sense the dominant hand. Known paired melee weapons sense both
hands independently; simultaneous swings request one native attack input. The
mod chooses its native attack sequence and hand, rather than receiving a new
per-hand damage protocol. Trigger bindings for jump and menu/calibration controls
remain usable; gameplay attack bindings are suppressed for gesture-mode melee.
