/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2010-2014 QuakeSpasm developers
Copyright (C) 2016-2021 vkQuake developers

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
*/

/*
 * Minimal native OpenXR button adapter. Mapping and neutral-gate behavior are
 * derived from the pinned Quake VR donor vr.c (1327f795) plus the existing
 * OpenXR migration bridge in vr.c at 3080841333fa94000df7e1fb9e549c7158685dd6.
 * The bridge composes Vive PAD / other profiles STICK into the donor's legacy
 * SteamVR touchpad button, and Index PAD into legacy Axis2. Preserve that
 * composition here rather than inferring bindings from physical control names.
 * Runtime action sampling remains exclusively owned by vr_openxr.cpp. This
 * file consumes one already-completed vrxr_frame_t and emits native Key_Event
 * edges only.
 */

#include "quakedef.h"
#include "menu.h"
#include "pmove.h"
#include "r_vrik.h"
#include "vr_aim.h"
#include "vr_fbt.h"
#include "vr_fbt_filter.h"
#include "vr_fbt_profile.h"
#include "vr_fbt_storage.h"
#include "vr_input.h"
#include "vr_locomotion.h"
#include "vr_throw_gesture.h"
#include "vr_weapon_calibration.h"
#include "vr_weapon_menu.h"
#include "view.h"
#include "world.h"

#include <limits.h>
#include <math.h>
#include <string.h>

typedef struct
{
	qboolean owned[MAX_KEYS];
	qboolean wait_neutral;
	qboolean wheel_touch_wait_release;
	qboolean trigger_down;
	qboolean throw_trigger_captured;
	qboolean identity_valid;
	int menu_trigger_key;
	int	 role;
	int	 profile;
} vr_input_hand_state_t;

typedef struct
{
	keydest_t destination;
	enum m_state_e menu_state;
	qboolean binding_capture;
	qboolean input_grab;
} vr_input_context_t;

static cvar_t vr_lefthanded = {"vr_lefthanded", "0", CVAR_ARCHIVE};
cvar_t vr_haptic = {"vr_haptic", "1", CVAR_ARCHIVE};
static cvar_t vr_joystick_axis_deadzone = {"vr_joystick_axis_deadzone", "0.25", CVAR_ARCHIVE};
static cvar_t vr_joystick_axis_menu_deadzone_extra = {"vr_joystick_axis_menu_deadzone_extra", "0.25", CVAR_ARCHIVE};
static cvar_t vr_joystick_axis_exponent = {"vr_joystick_axis_exponent", "1", CVAR_ARCHIVE};
static cvar_t vr_joystick_deadzone_trunc = {"vr_joystick_deadzone_trunc", "1", CVAR_ARCHIVE};
static cvar_t vr_movement_mode = {"vr_movement_mode", "0", CVAR_ARCHIVE};
cvar_t vr_gorilla = {"vr_gorilla", "0", CVAR_ARCHIVE};
/* Developer test aid (needs "developer 1"): without a headset, 1 supplies idle
 * hands at the body's sides, 2 a scripted knuckle-walk, so monke networking
 * can be exercised on desktop. Never archived. */
static cvar_t vr_gorilla_test_hands = {"vr_gorilla_test_hands", "0", CVAR_NONE};
static cvar_t vr_movement_speed = {"vr_movement_speed", "1", CVAR_ARCHIVE};
static cvar_t vr_snap_turn = {"vr_snap_turn", "0", CVAR_ARCHIVE};
static cvar_t vr_180_snap_turn = {"vr_180_snap_turn", "1", CVAR_ARCHIVE};
static cvar_t vr_turn_speed = {"vr_turn_speed", "2", CVAR_ARCHIVE};
static cvar_t vr_joystick_yaw_multi = {"vr_joystick_yaw_multi", "1", CVAR_ARCHIVE};
static cvar_t vr_vrik = {"vr_vrik", "1", CVAR_ARCHIVE};
static cvar_t vr_immersive_melee = {"vr_immersive_melee", "1", CVAR_ARCHIVE};
/* Physical hand (grip) travel a gesture swing needs, in metres. Wrist flicks
 * move a long blade's tip fast but the hand little. */
static cvar_t vr_melee_swing_distance = {"vr_melee_swing_distance", "0.2", CVAR_ARCHIVE};
cvar_t vr_fbt_enabled = {"vr_fbt_enabled", "0", CVAR_ARCHIVE};
cvar_t vr_weapon_collision = {"vr_weapon_collision", "1", CVAR_ARCHIVE};

qboolean VR_InputVRIKAllowed (void)
{
	const char *game = COM_SkipPath (com_gamedir);
	return vr_vrik.value != 0.0f && (!game || q_strcasecmp (game, "enyo"));
}

/* A VR player opted into hand (monke) movement and this server permits it.
 * The option does nothing outside a live VR session: desktop play, and VR
 * players on refusing servers, keep ordinary movement and weapon behavior.
 * (The developer test aid stands in for a headset on desktop.) */
qboolean VR_GorillaActive (void)
{
	return vr_gorilla.value != 0.0f && cl.vr_gorilla_supported &&
		cl.vr_gorilla_allowed && cl.protocol_qsvr == QSVR_PROTOCOL_PINNED &&
		(V_TrackedSessionActive () ||
		 (developer.value && vr_gorilla_test_hands.value));
}

/* Hand movement plants palms on floors and walls; retracting the held
 * weapon/hand away from geometry would fight that, so it is off meanwhile. */
qboolean VR_WeaponCollisionAuthorized (void)
{
	return cl.protocol_qsvr == QSVR_PROTOCOL_PINNED && !VR_GorillaActive () &&
		(cl.vr_weapon_contact_mode & VR_WEAPON_CONTACT_CAP_COLLISION) != 0 &&
		vr_weapon_collision.value != 0.0f &&
		!VR_WeaponMenu_IsOpenVR () &&
		!VR_WeaponCalibrationAdjustActive ();
}

/* Classification also guards physical attack input when hand tracking is
 * unavailable. Gesture sampling adds its own stricter tracking checks. */
static qboolean VR_InputControllerAim (void);
static const qmodel_t *VR_InputThrowWeapon (void);
static qboolean VR_InputBonkOffered (void)
{
	return cl.protocol_qsvr == QSVR_PROTOCOL_PINNED &&
		cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_BONK &&
		(cl.vr_weapon_contact_mode &
		 (VR_WEAPON_CONTACT_CAP_MELEE | VR_WEAPON_CONTACT_CAP_BONK_HEAD)) ==
		 (VR_WEAPON_CONTACT_CAP_MELEE | VR_WEAPON_CONTACT_CAP_BONK_HEAD);
}
static qboolean VR_InputBonkPhysicalAllowed (void);

static qboolean VR_InputHrotOffered (void)
{
	return cl.protocol_qsvr == QSVR_PROTOCOL_PINNED &&
		cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_HROT &&
		(cl.vr_weapon_contact_mode & VR_WEAPON_CONTACT_CAP_MELEE) != 0;
}

static qmodel_t *VR_InputMeleeViewmodel (void)
{
	const int index = cl.stats[STAT_WEAPON];
	qmodel_t *model;
	if (!V_TrackedSessionActive () || !VR_InputControllerAim () ||
		!isfinite (vr_immersive_melee.value) || vr_immersive_melee.value == 0 ||
		cls.state != ca_connected || cls.signon != SIGNONS || cls.demoplayback ||
		cl.intermission || cl.stats[STAT_HEALTH] <= 0 ||
		index < 1 || index >= MAX_MODELS)
		return NULL;
	model = cl.model_precache[index];
	return model && !model->needload && model->type == mod_alias ? model : NULL;
}

static qboolean VR_InputHrotMeleeAuthorized (void)
{
	const qmodel_t *model = VR_InputMeleeViewmodel ();
	vr_melee_gesture_profile_t profile = {0};

	if (!VR_InputHrotOffered () || cl.stats[STAT_ACTIVEWEAPON] != IT_AXE ||
		!model || model != cl.viewent.model || !Mod_HrotSickleSourceCRC (model))
		return false;
	/* The offer supplies the default. An explicit per-model disable wins. */
	VR_WeaponCalibrationLookupMelee (model->name, &profile);
	return !profile.has_enabled || profile.enabled;
}

static qboolean VR_InputGestureMeleeProfile (vr_melee_gesture_profile_t *profile)
{
	const qmodel_t *model = VR_InputMeleeViewmodel ();
	const mod_held_melee_recipe_t *recipe;

	/* HROT sends physical contact only. Leave the native trigger available
	 * until the outgoing command is checked after CSQC. */
	if (!profile || !model || Mod_HrotSickleSourceCRC (model) || VR_InputThrowWeapon ())
		return false;
	/* This spell displays the axe model but attacks as a ranged weapon. */
	if (cl.stats[STAT_ACTIVEWEAPON] == VR_NE_RUINS_ANCIENT_LIGHTNING &&
		VR_ProgsIdentityCurrent ()->family == VR_PROGS_FAMILY_NE_RUINS)
		return false;
	recipe = Mod_GetHeldMeleeRecipe (model->name);
	if (recipe && recipe->contact_profile == VR_WEAPON_CONTACT_PROFILE_BONK &&
		!VR_InputBonkOffered ())
		return false;
	return VR_WeaponCalibrationLookupMelee (model->name, profile);
}

qboolean VR_InputGestureMeleeActive (void)
{
	vr_melee_gesture_profile_t profile;
	return VR_InputGestureMeleeProfile (&profile);
}

static qboolean VR_InputMeleeAuthorized (void)
{
	if (VR_InputHrotOffered ())
		return VR_InputHrotMeleeAuthorized ();
	return cl.protocol_qsvr == QSVR_PROTOCOL_PINNED &&
		(cl.vr_weapon_contact_mode & VR_WEAPON_CONTACT_CAP_MELEE) != 0 &&
		(cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_STOCK ||
		 cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_ALK ||
		 cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_COPPER) &&
		vr_immersive_melee.value != 0.0f;
}
static qboolean VR_InputDwellMeleeAuthorized (void)
{
	return cl.protocol_qsvr == QSVR_PROTOCOL_PINNED &&
		(cl.vr_weapon_contact_mode & VR_WEAPON_CONTACT_CAP_MELEE) != 0 &&
		cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_DWELL &&
		vr_immersive_melee.value != 0.0f;
}

static qboolean VR_InputQBJ3MeleeAuthorized (void)
{
	return cl.protocol_qsvr == QSVR_PROTOCOL_PINNED &&
		(cl.vr_weapon_contact_mode & VR_WEAPON_CONTACT_CAP_MELEE) != 0 &&
		cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_QBJ3 &&
		isfinite (vr_immersive_melee.value) && vr_immersive_melee.value != 0.0f;
}

static qboolean VR_InputHeldMeleeAuthorized (void)
{
	return cl.protocol_qsvr == QSVR_PROTOCOL_PINNED &&
		(cl.vr_weapon_contact_mode & VR_WEAPON_CONTACT_CAP_MELEE) != 0 &&
		(cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_QBJ3 ||
		 cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_ENYO ||
		 VR_InputBonkOffered ()) &&
		isfinite (vr_immersive_melee.value) && vr_immersive_melee.value != 0.0f;
}

/* Only these existing mod-specific streams have matching client and server
 * outcomes. Ordinary axes keep their native gesture attack. */
static qboolean VR_InputPhysicalMeleeAllowed (void)
{
	vr_melee_gesture_profile_t profile;
	return (VR_InputQBJ3MeleeAuthorized () || VR_InputDwellMeleeAuthorized () ||
		(cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_ENYO &&
		 VR_InputHeldMeleeAuthorized ())) && VR_InputGestureMeleeProfile (&profile);
}

static qboolean VR_InputUsesNativeSwordCharge (void)
{
	const qmodel_t *model = VR_InputMeleeViewmodel ();
	return model && cl.stats[STAT_ACTIVEWEAPON] == IT_AXE &&
		!strcmp (model->name, "progs/v_lsword.mdl") &&
		VR_ProgsIdentityCurrent ()->family == VR_PROGS_FAMILY_NE_RUINS;
}

qboolean VR_InputUsesNativeMeleeTrigger (void)
{
	const qmodel_t *model = VR_InputMeleeViewmodel ();
	return VR_InputUsesNativeSwordCharge () || VR_InputThrowWeapon () ||
		(model && VR_WeaponCalibrationNativeHybridMelee (model->name));
}

static const qmodel_t *VR_InputThrowWeapon (void)
{
	const qmodel_t *model = VR_InputMeleeViewmodel ();
	if (!model || model != cl.viewent.model || cl.protocol_qsvr != QSVR_PROTOCOL_PINNED ||
		!(cl.vr_weapon_contact_mode & VR_WEAPON_CONTACT_CAP_THROW))
		return NULL;
	if (cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_DRAKE)
		return !strcmp (model->name, "progs/v_hammer.mdl") ? model : NULL;
	if (cl.vr_weapon_contact_profile != VR_WEAPON_CONTACT_PROFILE_MJOLNIR)
		return NULL;
	return cl.stats[STAT_ACTIVEWEAPON] == 262144 &&
		(!strcmp (model->name, "progs/violentrumble/v_hammer.mdl") ||
		 !strcmp (model->name, "progs/violentrumble/v_hammerpw.mdl")) ? model : NULL;
}

extern cvar_t vr_aimmode;

static vr_input_hand_state_t vr_input_hands[2];
static qboolean vr_input_emitted[MAX_KEYS];
/* A calibration commit consumes only the dominant trigger, through release.
 * Keep other buttons and movement under the normal input owner. */
static qboolean vr_input_adjust_trigger_suppressed;
static qboolean vr_input_context_valid;
static vr_input_context_t vr_input_context;
static unsigned int vr_input_reset_generation;
static unsigned int vr_input_dispatch_epoch;
static unsigned int vr_input_menu_panel_dispatch_epoch;
static unsigned int vr_input_commands_depth;
static qboolean vr_input_move_wait_neutral;
static qboolean vr_input_turn_wait_neutral;
static int vr_input_last_snap;
static qboolean vr_input_turn180_queued;
/* Explicit tracking-yaw rebases must break physical contact history. */
static qboolean vr_input_contact_discontinuity;
static qboolean vr_input_calibration_contact_adjusting;
static const qmodel_t *vr_input_native_melee_held;
static qboolean vr_input_gorilla_discontinuity = true;
static vec3_t vr_input_roomscale_last_position;
static qboolean vr_input_roomscale_position_valid;

static struct
{
	vr_throw_gesture_t motion;
	const qmodel_t *model;
	int weapon, modelindex, hand, profile;
	char serial[sizeof (((vrxr_device_t *)0)->serial)];
	vr_throw_result_t intent;
	double intent_time;
	vec3_t grip, direction, last_controller;
} vr_input_throw;

static qboolean VR_InputThrowIntentValid (const vrxr_frame_t *frame);
static int VR_InputBindingKey (int key, const vr_input_context_t *context);

void VR_InputResetThrow (void)
{
	memset (&vr_input_throw, 0, sizeof (vr_input_throw));
}

/* Generic fallback owns input intent only; native QC still owns combat. */
typedef struct
{
	qboolean valid, consumed, pending;
	qmodel_t *model;
	aliashdr_t *geometry;
	qmodel_t *edge_model;
	aliashdr_t *edge_geometry;
	int edge_source, edge_pose, geometry_format, edge_format;
	int modelindex, weapon, skin, hand, controller_profile, endpoint;
	unsigned int generation;
	vr_melee_gesture_profile_t profile;
	vec3_t held, muzzle, previous[2], direction;
	float held_scale, gun_scale, gun_pitch, gun_height, gun_angle, entity_scale, units;
	double sample_time, intent_time;
	uint64_t sample_id;
	float arc;
	float base_arc; /* grip-side travel this stroke, metres */
} vr_input_generic_melee_t;
static vr_input_generic_melee_t vr_input_generic_melee[2];

static vr_fbt_manager_t vr_input_fbt_manager;
static qboolean vr_input_fbt_initialized;
static vr_fbt_profile_t vr_input_fbt_profile;
static qboolean vr_input_fbt_profile_valid;
static uint64_t vr_input_fbt_snapshot_id;
static uint64_t vr_input_fbt_last_seen_sample_id;
static uint64_t vr_input_fbt_next_ephemeral_identity = 1;
static double vr_input_fbt_snapshot_time;
static qboolean vr_input_fbt_have_snapshot_time;
typedef struct
{
	vr_fbt_filter_output_t output;
	uint64_t sample_id;
	double output_time;
	qboolean present;
} vr_input_fbt_cached_target_t;

static vr_fbt_filter_t vr_input_fbt_filter;
static vr_input_fbt_cached_target_t vr_input_fbt_cached_targets[VR_FBT_ROLE_COUNT];
static uint64_t vr_input_fbt_filter_last_sample_id;
static qboolean vr_input_fbt_sender_ready;
static vr_input_fbt_calibration_state_t vr_input_fbt_calibration_state;
static vr_fbt_profile_capture_t vr_input_fbt_capture;
static vr_fbt_profile_t vr_input_fbt_preview_profile;
static qboolean vr_input_fbt_preview_valid;
static char vr_input_fbt_calibration_name[VR_FBT_PROFILE_NAME_MAX];
static qboolean vr_input_fbt_menu_calibration_name;
static uint64_t vr_input_fbt_capture_last_sample_id;
static struct
{
	unsigned int role_mask;
	uint64_t sample_id;
	vec3_t tracker_tracking[VR_FBT_ROLE_COUNT];
	vec3_t tracker_axis_tracking[VR_FBT_ROLE_COUNT][3];
} vr_input_fbt_visual_raw_snapshot;
static struct
{
	uint64_t sample_id;
	const qmodel_t *model;
	int modelindex;
	int weapon;
	int hand;
	int role;
	int profile;
	int device_hand;
	int skin;
	unsigned int reset_generation;
	const aliashdr_t *geometry;
	char model_name[MAX_QPATH];
	char serial[256];
} vr_input_pending_contact_identity;
static struct
{
	uint64_t sample_id;
	const qmodel_t *model;
	const mod_akimbo_pair_recipe_t *recipe;
	int modelindex;
	int weapon;
	unsigned int reset_generation;
	struct
	{
		int role;
		int profile;
		int device_hand;
		char serial[256];
	} hands[2];
	qboolean valid;
} vr_input_pending_akimbo_identity;
static void VR_InputFBTPrepareCalibrationVisualSnapshot (const vrxr_frame_t *frame);
static qboolean VR_InputFBTMapTrackingVector (const vec3_t tracking,
	float presentation_yaw, float body_yaw, vec3_t root);
static qboolean VR_InputAkimboRecipeIsDwell (
	const mod_akimbo_pair_recipe_t *recipe, const qmodel_t *model);
static qboolean VR_InputAkimboRecipeIsQBJ3Fist (
	const mod_akimbo_pair_recipe_t *recipe, const qmodel_t *model);
static qboolean VR_InputAkimboRecipeIsBerserk (
	const mod_akimbo_pair_recipe_t *recipe, const qmodel_t *model);
static qboolean VR_InputAkimboMeleeAuthorized (
	const mod_akimbo_pair_recipe_t *recipe, const qmodel_t *model);
static qboolean VR_InputAkimboHandDevicesAccepted (
	const vrxr_frame_t *frame);
static struct
{
	uint64_t identity;
	qboolean connected;
} vr_input_fbt_slots[VRXR_MAX_DEVICES];

#define VR_INPUT_WIRE_MIN (-32768.0f)
#define VR_INPUT_WIRE_MAX 32767.0f
/* Match the server's contact envelope; reject an over-limit sample, never clamp. */
#define VR_INPUT_CONTACT_SPEED_MAX 20.0f
/* Keep producer samples within PM_VR_ROOMSCALE_MAX_DELTA in pmove.c. */
#define VR_INPUT_ROOM_SCALE_MAX_DELTA_UNITS 16.0f

static void VR_InputFBTResetFilterState (void)
{
	VR_FBT_FilterInit (&vr_input_fbt_filter);
	memset (vr_input_fbt_cached_targets, 0, sizeof (vr_input_fbt_cached_targets));
	/* A profile/reference reset must not make the already-reconciled sample
	 * eligible for a second filter update. */
	vr_input_fbt_filter_last_sample_id = vr_input_fbt_last_seen_sample_id;
	vr_input_fbt_sender_ready = false;
}

static void VR_InputFBTCancelCalibration (void)
{
	memset (&vr_input_fbt_capture, 0, sizeof (vr_input_fbt_capture));
	memset (&vr_input_fbt_preview_profile, 0, sizeof (vr_input_fbt_preview_profile));
	vr_input_fbt_preview_valid = false;
	vr_input_fbt_calibration_state = VR_INPUT_FBT_CALIBRATION_IDLE;
	vr_input_fbt_calibration_name[0] = '\0';
	vr_input_fbt_menu_calibration_name = false;
	vr_input_fbt_capture_last_sample_id = 0;
	memset (&vr_input_fbt_visual_raw_snapshot, 0,
		sizeof (vr_input_fbt_visual_raw_snapshot));
}

static vr_input_context_t VR_InputCurrentContext (void)
{
	vr_input_context_t context;
	context.destination = key_dest;
	context.menu_state = key_dest == key_menu ? m_state : m_none;
	context.binding_capture = M_WaitingForKeyBinding ();
	context.input_grab = Key_InputGrabActive ();
	return context;
}

static qboolean VR_InputSameContext (const vr_input_context_t *a, const vr_input_context_t *b)
{
	return a->destination == b->destination &&
		a->menu_state == b->menu_state &&
		a->binding_capture == b->binding_capture &&
		a->input_grab == b->input_grab;
}

static qboolean VR_InputContextMatchesCurrent (const vr_input_context_t *expected)
{
	const vr_input_context_t current_context = VR_InputCurrentContext ();
	return VR_InputSameContext (expected, &current_context);
}

static float VR_InputFiniteCvar (const cvar_t *var, float fallback)
{
	return isfinite (var->value) ? var->value : fallback;
}

static float VR_InputDeadzone (float extra)
{
	float deadzone = VR_InputFiniteCvar (&vr_joystick_axis_deadzone, 0.25f);
	if (deadzone < 0.0f)
		deadzone = 0.0f;
	else if (deadzone > 1.0f)
		deadzone = 1.0f;

	if (!isfinite (extra) || extra < 0.0f)
		extra = 0.0f;
	if (extra > 1.0f)
		extra = 1.0f;
	return deadzone + extra;
}

static float VR_InputStrongestAxis (const vrxr_input_t *input, int axis)
{
	float best = 0.0f;
	const float stick = input->stick[axis];
	const float pad = input->pad[axis];

	if (isfinite (stick))
		best = stick;
	if (isfinite (pad) && fabsf (pad) > fabsf (best))
		best = pad;
	return best;
}

static qboolean VR_InputAxesFinite (const vrxr_input_t *input)
{
	return isfinite (input->stick[0]) && isfinite (input->stick[1]) &&
		   isfinite (input->pad[0]) && isfinite (input->pad[1]);
}

static float VR_InputFilteredAxis (const vrxr_input_t *input, int axis, float extra)
{
	const float raw = VR_InputStrongestAxis (input, axis);
	const float magnitude = fabsf (raw);
	const float deadzone = VR_InputDeadzone (extra);
	float		value;

	if (!isfinite (raw) || raw == 0.0f || magnitude < deadzone)
		return 0.0f;

	value = magnitude;
	if (VR_InputFiniteCvar (&vr_joystick_deadzone_trunc, 1.0f) == 0.0f)
	{
		const float base = VR_InputDeadzone (0.0f);
		const float denom = 1.0f - base;
		if (denom <= 0.0f)
			return 0.0f;
		value = (value - base) / denom;
	}

	{
		const float exponent = VR_InputFiniteCvar (&vr_joystick_axis_exponent, 1.0f);
		if (exponent >= 0.0f)
			value = powf (value, exponent);
	}

	if (!isfinite (value) || value <= 0.0f)
		return 0.0f;
	return raw < 0.0f ? -value : value;
}

static float VR_InputTriggerValue (const vrxr_input_t *input)
{
	if (input->pressed & VRXR_BUTTON_TRIGGER)
		return 1.0f;
	return isfinite (input->trigger) ? input->trigger : 0.0f;
}

static int VR_InputRoleForPhysicalHand (int physical_hand)
{
	const qboolean lefthanded = VR_InputFiniteCvar (&vr_lefthanded, 0.0f) != 0.0f;
	return lefthanded ? 1 - physical_hand : physical_hand;
}

/* Index pad coordinates belong to wheel selection when the dedicated XR
 * right-thumb source is bound to the wheel. Filter only private motion/key
 * samples; the completed XR frame remains intact for the wheel and other
 * consumers. */
static void VR_InputFilterWheelPadAxes (vrxr_input_t *input, int physical_hand)
{
	if (input->profile == VRXR_PROFILE_INDEX &&
		VR_InputRoleForPhysicalHand (physical_hand) == VR_INPUT_ROLE_RIGHT &&
		keybindings[K_VR_RTHUMB] && !strcmp (keybindings[K_VR_RTHUMB], "+vr_weaponmenu"))
		input->pad[0] = input->pad[1] = 0.0f;
}

static int VR_InputPhysicalHandForRole (int role)
{
	return VR_InputRoleForPhysicalHand (0) == role ? 0 : 1;
}

int VR_InputDominantPhysicalHand (void)
{
	return VR_InputPhysicalHandForRole (VR_INPUT_ROLE_RIGHT);
}

void VR_InputTriggerHaptic (int logical_role, float duration_seconds, float amplitude)
{
	if (!vr_haptic.value ||
		(logical_role != VR_INPUT_ROLE_LEFT && logical_role != VR_INPUT_ROLE_RIGHT) ||
		!GL_OpenXRFrame ())
		return;

	/* GL_OpenXRFrame gates desktop and unattached sessions. VRXR_Haptic also
	 * checks that the active OpenXR session is running and focused. */
	VRXR_Haptic (VR_InputPhysicalHandForRole (logical_role), duration_seconds, amplitude);
}

static int VR_InputMovementMode (void)
{
	const float value = VR_InputFiniteCvar (&vr_movement_mode, 0.f);
	return value >= VR_MOVEMENT_MODE_FOLLOW_HEAD && value <= VR_MOVEMENT_MODE_RAW_INPUT ?
		(int)value : VR_MOVEMENT_MODE_FOLLOW_HEAD;
}

static qboolean VR_InputControllerAim (void)
{
	return vr_aimmode.value == VR_AIMMODE_CONTROLLER;
}

static void VR_InputMotionSettingsChanged (cvar_t *var)
{
	(void)var;
	VR_InputInvalidateMotion ();
}

static const char *VR_InputFBTRoleName (vr_fbt_role_t role)
{
	switch (role)
	{
	case VR_FBT_ROLE_HIP: return "hip";
	case VR_FBT_ROLE_LEFT_FOOT: return "left_foot";
	case VR_FBT_ROLE_RIGHT_FOOT: return "right_foot";
	default: return "unknown";
	}
}

static qboolean VR_InputFBTParseRole (const char *text, vr_fbt_role_t *role)
{
	if (!text || !role)
		return false;
	if (!strcmp (text, "hip"))
		*role = VR_FBT_ROLE_HIP;
	else if (!strcmp (text, "left_foot"))
		*role = VR_FBT_ROLE_LEFT_FOOT;
	else if (!strcmp (text, "right_foot"))
		*role = VR_FBT_ROLE_RIGHT_FOOT;
	else
		return false;
	return true;
}

qboolean VR_InputFBTGetRoleStatus (vr_fbt_role_t role,
	vr_fbt_role_status_t *status)
{
	return vr_input_fbt_initialized && status &&
		VR_FBT_GetRoleStatus (&vr_input_fbt_manager, role, status);
}

static qboolean VR_InputFBTCandidateAssignedElsewhere (
	const vr_fbt_candidate_status_t *candidate, vr_fbt_role_t requested_role,
	const vr_fbt_role_status_t roles[VR_FBT_ROLE_COUNT])
{
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
	{
		const vr_fbt_role_status_t *assigned = &roles[role];
		if ((vr_fbt_role_t)role == requested_role)
			continue;
		if (assigned->identity_kind == VR_FBT_IDENTITY_SERIAL &&
			candidate->has_safe_serial &&
			VR_FBT_SerialIsSafe (assigned->serial) &&
			!strcmp (assigned->serial, candidate->serial))
			return true;
		if (assigned->identity_kind == VR_FBT_IDENTITY_EPHEMERAL &&
			!candidate->has_safe_serial && candidate->ephemeral_identity &&
			assigned->ephemeral_identity == candidate->ephemeral_identity)
			return true;
	}
	return false;
}

static qboolean VR_InputFBTCandidateIsEligible (
	const vr_fbt_candidate_status_t *candidate, vr_fbt_role_t requested_role,
	const vr_fbt_role_status_t roles[VR_FBT_ROLE_COUNT])
{
	if (!candidate->connected)
		return false;
	if (candidate->has_safe_serial)
	{
		if (candidate->serial_ambiguous ||
			!VR_FBT_SerialIsSafe (candidate->serial))
			return false;
	}
	else if (!candidate->ephemeral_identity || candidate->ephemeral_ambiguous)
		return false;
	return !VR_InputFBTCandidateAssignedElsewhere (candidate, requested_role,
		roles);
}

static qboolean VR_InputFBTCandidateMatchesRole (
	const vr_fbt_candidate_status_t *candidate,
	const vr_fbt_role_status_t *role)
{
	if (role->identity_kind == VR_FBT_IDENTITY_SERIAL)
		return candidate->has_safe_serial &&
			VR_FBT_SerialIsSafe (role->serial) &&
			!strcmp (candidate->serial, role->serial);
	if (role->identity_kind == VR_FBT_IDENTITY_EPHEMERAL)
		return !candidate->has_safe_serial && candidate->ephemeral_identity &&
			candidate->ephemeral_identity == role->ephemeral_identity;
	return false;
}

qboolean VR_InputFBTCycleRole (vr_fbt_role_t requested_role, int direction)
{
	vr_fbt_role_status_t roles[VR_FBT_ROLE_COUNT];
	unsigned int candidate_ordinals[VR_FBT_MAX_CANDIDATES];
	unsigned int candidate_devices[VR_FBT_MAX_CANDIDATES];
	unsigned int candidate_count, eligible_count = 0;
	int current_option = -1, target_option, option_count;
	if (!vr_input_fbt_initialized || requested_role < 0 ||
		requested_role >= VR_FBT_ROLE_COUNT || !direction)
		return false;
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
		if (!VR_FBT_GetRoleStatus (&vr_input_fbt_manager,
			(vr_fbt_role_t)role, &roles[role]))
			return false;

	candidate_count = VR_FBT_GetCandidateCount (&vr_input_fbt_manager);
	if (candidate_count > VR_FBT_MAX_CANDIDATES)
		candidate_count = VR_FBT_MAX_CANDIDATES;
	for (unsigned int ordinal = 0; ordinal < candidate_count; ++ordinal)
	{
		vr_fbt_candidate_status_t candidate;
		unsigned int insertion;
		if (!VR_FBT_GetCandidate (&vr_input_fbt_manager, ordinal, &candidate) ||
			!VR_InputFBTCandidateIsEligible (&candidate, requested_role, roles))
			continue;
		insertion = eligible_count;
		while (insertion > 0 &&
			candidate.device_index < candidate_devices[insertion - 1])
		{
			candidate_ordinals[insertion] = candidate_ordinals[insertion - 1];
			candidate_devices[insertion] = candidate_devices[insertion - 1];
			--insertion;
		}
		candidate_ordinals[insertion] = ordinal;
		candidate_devices[insertion] = candidate.device_index;
		++eligible_count;
	}

	if (roles[requested_role].identity_kind == VR_FBT_IDENTITY_NONE)
		current_option = 0;
	else
	{
		for (unsigned int ordinal = 0; ordinal < eligible_count; ++ordinal)
		{
			vr_fbt_candidate_status_t candidate;
			if (VR_FBT_GetCandidate (&vr_input_fbt_manager,
				candidate_ordinals[ordinal], &candidate) &&
				VR_InputFBTCandidateMatchesRole (&candidate,
					&roles[requested_role]))
			{
				current_option = (int)ordinal + 1;
				break;
			}
		}
	}

	/* Option zero is always unassigned, including when no safe candidate exists. */
	option_count = (int)eligible_count + 1;
	if (current_option < 0)
		target_option = direction < 0 && eligible_count ?
			(int)eligible_count : 0;
	else
		target_option = (current_option +
			(direction < 0 ? option_count - 1 : 1)) % option_count;

	if (target_option == 0)
	{
		if (roles[requested_role].identity_kind == VR_FBT_IDENTITY_NONE ||
			!VR_FBT_UnassignRole (&vr_input_fbt_manager, requested_role))
			return false;
	}
	else if (!VR_FBT_AssignCandidate (&vr_input_fbt_manager, requested_role,
		candidate_ordinals[target_option - 1]))
		return false;

	VR_InputFBTResetFilterState ();
	VR_InputFBTCancelCalibration ();
	return true;
}

qboolean VR_InputFBTGetCalibrationStatus (
	vr_input_fbt_calibration_status_t *status)
{
	double now;
	vr_fbt_profile_capture_progress_t progress;
	if (!vr_input_fbt_initialized || !status)
		return false;
	memset (status, 0, sizeof (*status));
	status->state = vr_input_fbt_calibration_state;
	status->profile_valid = vr_input_fbt_profile_valid;
	if (vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_IDLE)
		q_strlcpy (status->profile_name, vr_input_fbt_calibration_name,
			sizeof (status->profile_name));
	else if (vr_input_fbt_profile_valid)
		q_strlcpy (status->profile_name, vr_input_fbt_profile.name,
			sizeof (status->profile_name));
	if (vr_input_fbt_capture.started)
	{
		now = Sys_DoubleTime ();
		if (!isfinite (now))
			now = vr_input_fbt_snapshot_time;
		VR_FBT_ProfileCaptureGetProgress (&vr_input_fbt_capture, now, &progress);
		status->required_role_mask = progress.required_role_mask;
		memcpy (status->accepted, progress.accepted, sizeof (status->accepted));
		memcpy (status->rejected, progress.rejected, sizeof (status->rejected));
		status->snapshot_rejected = progress.snapshot_rejected;
		status->elapsed_seconds = progress.elapsed_seconds;
	}
	return true;
}

/* A reference-space or input reset invalidates samples and session-only IDs.
 * Keep only explicit safe-serial bindings, which are independent of tracking
 * origin and can be reconciled against the next OpenXR snapshot. */
static void VR_InputFBTReset (void)
{
	char serials[VR_FBT_ROLE_COUNT][VR_FBT_SERIAL_MAX];
	qboolean bound[VR_FBT_ROLE_COUNT] = {false};

	memset (serials, 0, sizeof (serials));
	if (vr_input_fbt_initialized)
	{
		for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
		{
			vr_fbt_role_status_t status;
			if (VR_FBT_GetRoleStatus (&vr_input_fbt_manager, (vr_fbt_role_t)role, &status) &&
				status.identity_kind == VR_FBT_IDENTITY_SERIAL &&
				VR_FBT_SerialIsSafe (status.serial))
			{
				memcpy (serials[role], status.serial, sizeof (serials[role]));
				bound[role] = true;
			}
		}
	}

	VR_FBT_Init (&vr_input_fbt_manager);
	vr_input_fbt_initialized = true;
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
		if (bound[role])
			VR_FBT_BindSerial (&vr_input_fbt_manager, (vr_fbt_role_t)role,
				serials[role]);
	vr_input_fbt_snapshot_id = 0;
	vr_input_fbt_last_seen_sample_id = 0;
	vr_input_fbt_next_ephemeral_identity = 1;
	vr_input_fbt_snapshot_time = 0.0;
	vr_input_fbt_have_snapshot_time = false;
	memset (vr_input_fbt_slots, 0, sizeof (vr_input_fbt_slots));
	VR_InputFBTResetFilterState ();
	VR_InputFBTCancelCalibration ();
}

static void VR_InputFBTEnabledChanged (cvar_t *var)
{
	(void)var;
	VR_InputFBTReset ();
}

static qboolean VR_InputFBTApplyProfileBindings (const vr_fbt_profile_t *profile,
	vr_fbt_manager_t *staged)
{
	if (!profile || !staged || !vr_input_fbt_initialized)
		return false;

	/* Build the complete assignment on a copy. A rejected serial must leave the
	 * live roles and profile selection untouched. Manager roles are keyed only
	 * by safe serials; tracker indexes and enumeration order are never used. */
	*staged = vr_input_fbt_manager;
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
		if (!VR_FBT_UnassignRole (staged, (vr_fbt_role_t)role))
			return false;

	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
	{
		const vr_fbt_profile_role_entry_t *entry = &profile->roles[role];
		if (entry->present &&
			(!VR_FBT_SerialIsSafe (entry->serial) ||
			 !VR_FBT_BindSerial (staged, (vr_fbt_role_t)role, entry->serial)))
			return false;
	}
	return true;
}

static qboolean VR_InputFBTSelectProfile (const vr_fbt_profile_t *profile,
	qboolean persist_selection)
{
	vr_fbt_manager_t staged;
	vr_fbt_storage_error_t storage_error = VR_FBT_STORAGE_OK;
	qboolean selection_not_durable = false;

	if (!profile || !vr_input_fbt_initialized ||
		!VR_FBT_StorageNameIsSafe (profile->name) ||
		profile->schema_version != VR_FBT_PROFILE_SCHEMA_VERSION ||
		profile->calibration_algorithm != VR_FBT_PROFILE_CALIBRATION_ALGORITHM ||
		strcmp (profile->avatar_fingerprint,
			VR_FBT_PROFILE_AVATAR_FINGERPRINT))
		return false;

	if (!VR_InputFBTApplyProfileBindings (profile, &staged))
	{
		Con_Printf ("FBT: profile bindings were rejected; current profile kept\n");
		return false;
	}

	/* Persist only after compatibility and every role binding have succeeded.
	 * A visible but non-durable replacement still selects this profile now. */
	if (persist_selection &&
		!VR_FBT_StorageSaveSelected (profile->name, &storage_error))
	{
		if (storage_error != VR_FBT_STORAGE_ERR_COMMITTED_NOT_DURABLE)
		{
			Con_Printf ("FBT: could not select profile (%d); current profile kept\n",
				(int)storage_error);
			return false;
		}
		selection_not_durable = true;
	}

	vr_input_fbt_manager = staged;
	vr_input_fbt_profile = *profile;
	vr_input_fbt_profile_valid = true;
	VR_InputFBTResetFilterState ();
	VR_InputFBTCancelCalibration ();
	if (selection_not_durable)
		Con_Warning ("FBT: selected profile is visible but not crash-durable\n");
	return true;
}

/* Save the profile before changing selected.cfg. A failed selected-name write
 * can leave a new profile file visible, but never changes the live selection. */
static qboolean VR_InputFBTSaveAndSelectProfile (const vr_fbt_profile_t *profile,
	vr_fbt_profile_error_t *profile_error,
	vr_fbt_storage_error_t *storage_error, qboolean *not_durable,
	qboolean *profile_visible)
{
	char selected[VR_FBT_PROFILE_NAME_MAX];
	vr_fbt_manager_t staged;
	qboolean already_selected = false;

	if (not_durable)
		*not_durable = false;
	if (profile_visible)
		*profile_visible = false;
	if (profile_error)
		*profile_error = VR_FBT_PROFILE_OK;
	if (storage_error)
		*storage_error = VR_FBT_STORAGE_OK;
	if (!profile || !profile_error || !storage_error || !not_durable ||
		!profile_visible || !VR_InputFBTApplyProfileBindings (profile, &staged))
		return false;
	if (VR_FBT_StorageLoadSelected (selected, sizeof (selected), storage_error))
		already_selected = !strcmp (selected, profile->name);
	if (!VR_FBT_StorageSaveProfile (profile, profile_error, storage_error))
	{
		if (*storage_error != VR_FBT_STORAGE_ERR_COMMITTED_NOT_DURABLE)
			return false;
		*not_durable = true;
	}
	*profile_visible = true;
	if (!already_selected &&
		!VR_FBT_StorageSaveSelected (profile->name, storage_error))
	{
		if (*storage_error != VR_FBT_STORAGE_ERR_COMMITTED_NOT_DURABLE)
			return false;
		*not_durable = true;
	}
	vr_input_fbt_manager = staged;
	vr_input_fbt_profile = *profile;
	vr_input_fbt_profile_valid = true;
	VR_InputFBTResetFilterState ();
	VR_InputFBTCancelCalibration ();
	return true;
}

static void VR_InputFBTProfileSave_f (void)
{
	vr_fbt_storage_error_t storage_error = VR_FBT_STORAGE_OK;
	vr_fbt_profile_error_t profile_error = VR_FBT_PROFILE_OK;
	qboolean not_durable, profile_visible;

	if (Cmd_Argc () != 1)
	{
		Con_Printf ("usage: vr_fbt_profile_save\n");
		return;
	}
	if (!vr_input_fbt_profile_valid)
	{
		Con_Printf ("FBT: no accepted profile to save; calibrate and accept one first\n");
		return;
	}
	if (!VR_InputFBTSaveAndSelectProfile (&vr_input_fbt_profile,
		&profile_error, &storage_error, &not_durable, &profile_visible))
	{
		Con_Printf ("FBT: profile save failed (%d); current profile kept%s\n",
			(int)storage_error, profile_visible ? "; saved file remains visible" : "");
		return;
	}
	if (not_durable)
		Con_Warning ("FBT: saved profile is visible but not crash-durable\n");
	Con_Printf ("FBT: saved accepted profile %s\n", vr_input_fbt_profile.name);
}

static void VR_InputFBTLoadSelectedProfile (void)
{
	char selected[VR_FBT_PROFILE_NAME_MAX];
	vr_fbt_profile_t loaded;
	vr_fbt_storage_error_t storage_error;
	vr_fbt_profile_error_t profile_error;

	if (!VR_FBT_StorageLoadSelected (selected, sizeof (selected), &storage_error))
		return;
	if (!VR_FBT_StorageLoadProfile (selected, &loaded, &profile_error,
		&storage_error))
	{
		Con_Printf ("FBT: saved profile %s could not be loaded (%d)\n",
			selected, (int)storage_error);
		return;
	}
	if (!VR_InputFBTSelectProfile (&loaded, false))
		Con_Printf ("FBT: saved profile %s is incompatible; current bindings kept\n",
			selected);
}

static void VR_InputFBTProfileSelect_f (void)
{
	vr_fbt_profile_t loaded;
	vr_fbt_storage_error_t storage_error;
	vr_fbt_profile_error_t profile_error;
	const char *name;

	if (Cmd_Argc () != 2 || !VR_FBT_StorageNameIsSafe (Cmd_Argv (1)))
	{
		Con_Printf ("usage: vr_fbt_profile_select <[A-Za-z0-9_-]{1,32}>\n");
		return;
	}
	name = Cmd_Argv (1);
	if (!VR_FBT_StorageLoadProfile (name, &loaded, &profile_error,
		&storage_error))
	{
		Con_Printf ("FBT: could not load profile %s (%d); current profile kept\n",
			name, (int)storage_error);
		return;
	}
	if (VR_InputFBTSelectProfile (&loaded, true))
		Con_Printf ("FBT: selected profile %s\n", loaded.name);
}

static void VR_InputFBTProfileReset_f (void)
{
	vr_fbt_manager_t staged;

	if (Cmd_Argc () != 1)
	{
		Con_Printf ("usage: vr_fbt_profile_reset\n");
		return;
	}
	if (!vr_input_fbt_initialized)
		return;
	staged = vr_input_fbt_manager;
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
		VR_FBT_UnassignRole (&staged, (vr_fbt_role_t)role);
	vr_input_fbt_manager = staged;
	memset (&vr_input_fbt_profile, 0, sizeof (vr_input_fbt_profile));
	vr_input_fbt_profile_valid = false;
	VR_InputFBTResetFilterState ();
	VR_InputFBTCancelCalibration ();
	Con_Printf ("FBT: cleared runtime profile and bindings; saved files were not removed\n");
}

static void VR_InputFBTProfileList_f (void)
{
	/* Bound raw directory entries as well as the number of names sent to the
	 * console. Sys_FindFirst/Next use native OS iteration on each platform. */
	enum { ENTRY_LIMIT = 4096, OUTPUT_LIMIT = 128 };
	char directory[MAX_OSPATH];
	const char *write_root;
	findfile_t *find;
	int path_length;
	int count = 0;
	int examined = 0;
	qboolean truncated = false;

	if (Cmd_Argc () != 1)
	{
		Con_Printf ("usage: vr_fbt_profile_list\n");
		return;
	}

	if (vr_input_fbt_profile_valid)
	{
		unsigned int roles = 0;
		for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
			roles += vr_input_fbt_profile.roles[role].present != 0;
		Con_Printf ("FBT: selected profile %s (%u calibrated role%s)\n",
			vr_input_fbt_profile.name, roles, roles == 1 ? "" : "s");
	}
	else
		Con_Printf ("FBT: no selected calibration profile\n");

	write_root = COM_GetWriteRoot ();
	if (!write_root || !write_root[0])
	{
		Con_Printf ("FBT: could not enumerate saved profiles\n");
		return;
	}
	path_length = q_snprintf (directory, sizeof (directory), "%s/vrik/profiles",
		write_root);
	if (path_length < 0 || (size_t)path_length >= sizeof (directory))
	{
		Con_Printf ("FBT: could not enumerate saved profiles\n");
		return;
	}

	Con_Printf ("FBT: saved profiles:");
	find = Sys_FindFirst (directory, NULL);
	while (find && examined < ENTRY_LIMIT)
	{
		const size_t length = strlen (find->name);
		if (!(find->attribs & FA_DIRECTORY) && length > 4 &&
			!q_strcasecmp (find->name + length - 4, ".cfg") &&
			length - 4 < VR_FBT_PROFILE_NAME_MAX)
		{
			char name[VR_FBT_PROFILE_NAME_MAX];
			memcpy (name, find->name, length - 4);
			name[length - 4] = '\0';
			if (VR_FBT_StorageNameIsSafe (name))
			{
				if (count < OUTPUT_LIMIT)
					Con_Printf (" %s", name);
				else
					truncated = true;
				++count;
			}
		}
		++examined;
		find = Sys_FindNext (find);
	}
	if (find)
	{
		/* Sys_FindNext closes the handle at end-of-directory; close it here
		 * when the raw-entry limit stopped iteration early. */
		Sys_FindClose (find);
		truncated = true;
	}
	Con_Printf ("%s%s\n", count ? "" : " none",
		truncated ? " (listing truncated)" : "");
	Con_Printf ("FBT: use vr_fbt_profile_select <name> to load one\n");
}

static qboolean VR_InputFBTMatrixFinite (const float matrix[3][4])
{
	for (int row = 0; row < 3; ++row)
		for (int column = 0; column < 4; ++column)
			if (!isfinite (matrix[row][column]))
				return false;
	return true;
}

static qboolean VR_InputFBTVectorFinite (const float vector[3])
{
	return isfinite (vector[0]) && isfinite (vector[1]) && isfinite (vector[2]);
}

static uint64_t VR_InputFBTNewEphemeralIdentity (void)
{
	uint64_t identity = vr_input_fbt_next_ephemeral_identity++;
	if (!identity)
		identity = vr_input_fbt_next_ephemeral_identity++;
	return identity;
}

static void VR_InputFBTCopySafeSerial (char destination[VR_FBT_SERIAL_MAX],
	const char source[256])
{
	size_t length = 0;
	memset (destination, 0, VR_FBT_SERIAL_MAX);
	while (length < 256 && source[length])
		++length;
	if (length == 0 || length >= VR_FBT_SERIAL_MAX)
		return;
	memcpy (destination, source, length);
	destination[length] = '\0';
	if (!VR_FBT_SerialIsSafe (destination))
		destination[0] = '\0';
}

/* Build candidates from one completed, immutable OpenXR frame. Device slots
 * 0..2 belong to the head and hands; tracker identity is never inferred from
 * slot order and remains session-scoped when no safe runtime serial exists. */
static void VR_InputFBTReconcile (const vrxr_frame_t *frame)
{
	vr_fbt_candidate_t candidates[VR_FBT_MAX_CANDIDATES];
	unsigned int candidate_count = 0;
	double snapshot_time;
	uint64_t snapshot_id;

	if (!vr_fbt_enabled.value || !frame || !vr_input_fbt_initialized ||
		!frame->sample_id || frame->sample_id == vr_input_fbt_last_seen_sample_id)
		return;

	/* sample_id, not this adapter call's timestamp or frame address, is the
	 * freshness boundary. The manager time is local monotonic observation time. */
	snapshot_time = Sys_DoubleTime ();
	if (!isfinite (snapshot_time))
		snapshot_time = vr_input_fbt_have_snapshot_time ? vr_input_fbt_snapshot_time : 0.0;
	if (vr_input_fbt_have_snapshot_time && snapshot_time < vr_input_fbt_snapshot_time)
		snapshot_time = vr_input_fbt_snapshot_time;
	snapshot_id = vr_input_fbt_snapshot_id + 1;
	if (!snapshot_id)
		snapshot_id = 1;

	for (unsigned int device_index = 3; device_index < VRXR_MAX_DEVICES; ++device_index)
	{
		const vrxr_device_t *device = &frame->devices[device_index];
		vr_fbt_candidate_t *candidate;
		qboolean connected;
		qboolean pose_valid;

		if (device->kind != VRXR_DEVICE_TRACKER)
		{
			vr_input_fbt_slots[device_index].identity = 0;
			vr_input_fbt_slots[device_index].connected = false;
			continue;
		}
		if (candidate_count >= VR_FBT_MAX_CANDIDATES)
			break;

		candidate = &candidates[candidate_count++];
		memset (candidate, 0, sizeof (*candidate));
		candidate->device_index = device_index;
		candidate->snapshot_id = snapshot_id;
		candidate->snapshot_time = snapshot_time;
		connected = device->connected != 0;
		pose_valid = connected && device->valid && device->tracked &&
			VR_InputFBTMatrixFinite (device->matrix);
		candidate->connected = connected;
		candidate->pose_valid = pose_valid;
		candidate->tracking_result = pose_valid ? VR_FBT_TRACKING_RESULT_RUNNING_OK : 0;

		VR_InputFBTCopySafeSerial (candidate->serial, device->serial);
		if (connected)
		{
			if (!vr_input_fbt_slots[device_index].connected ||
				!vr_input_fbt_slots[device_index].identity)
				vr_input_fbt_slots[device_index].identity = VR_InputFBTNewEphemeralIdentity ();
			vr_input_fbt_slots[device_index].connected = true;
			if (!candidate->serial[0])
				candidate->ephemeral_identity = vr_input_fbt_slots[device_index].identity;
		}
		else
		{
			vr_input_fbt_slots[device_index].identity = 0;
			vr_input_fbt_slots[device_index].connected = false;
		}

		if (pose_valid)
		{
			memcpy (candidate->device_to_absolute_tracking, device->matrix,
				sizeof (candidate->device_to_absolute_tracking));
			if (device->velocity_valid && VR_InputFBTVectorFinite (device->velocity))
				memcpy (candidate->velocity, device->velocity, sizeof (candidate->velocity));
			if (device->angular_velocity_valid && VR_InputFBTVectorFinite (device->angular_velocity))
				memcpy (candidate->angular_velocity, device->angular_velocity,
					sizeof (candidate->angular_velocity));
		}
	}

	if (VR_FBT_Reconcile (&vr_input_fbt_manager, snapshot_id, snapshot_time,
		candidates, candidate_count))
	{
		vr_input_fbt_snapshot_id = snapshot_id;
		vr_input_fbt_last_seen_sample_id = frame->sample_id;
		vr_input_fbt_snapshot_time = snapshot_time;
		vr_input_fbt_have_snapshot_time = true;
	}
}

static const char *VR_InputFBTStateName (vr_fbt_state_t state)
{
	switch (state)
	{
	case VR_FBT_STATE_UNASSIGNED: return "unassigned";
	case VR_FBT_STATE_CONNECTED_INVALID: return "connected-invalid";
	case VR_FBT_STATE_TRACKING: return "tracking";
	case VR_FBT_STATE_PREDICTING: return "predicting";
	case VR_FBT_STATE_LOST: return "lost";
	default: return "unknown";
	}
}

static void VR_InputFBTIdentityLabel (const vr_fbt_role_status_t *role,
	const vr_fbt_candidate_status_t *candidate, char *label, size_t label_size)
{
	const char *serial = role ? role->serial : candidate->serial;
	const qboolean safe = role ? role->identity_kind == VR_FBT_IDENTITY_SERIAL :
		candidate->has_safe_serial;
	uint32_t hash = 2166136261u;
	const unsigned char *cursor = (const unsigned char *)serial;

	if (!safe)
	{
		q_snprintf (label, label_size, "session-only");
		return;
	}
	while (*cursor)
	{
		hash ^= *cursor++;
		hash *= 16777619u;
	}
	q_snprintf (label, label_size, "serial#%08x", (unsigned int)hash);
}

static double VR_InputFBTAge (double then, double now)
{
	return isfinite (then) && isfinite (now) && then > 0.0 && now >= then ? now - then : 0.0;
}

static void VR_InputFBTList_f (void)
{
	double now;
	if (Cmd_Argc () != 1)
	{
		Con_Printf ("usage: vr_fbt_list\n");
		return;
	}
	now = Sys_DoubleTime ();
	if (!isfinite (now))
		now = vr_input_fbt_snapshot_time;
	Con_Printf ("FBT: %s, %u tracker candidate%s, snapshot %llu age %.3fs\n",
		vr_fbt_enabled.value ? "enabled" : "disabled",
		VR_FBT_GetCandidateCount (&vr_input_fbt_manager),
		VR_FBT_GetCandidateCount (&vr_input_fbt_manager) == 1 ? "" : "s",
		(unsigned long long)vr_input_fbt_manager.last_snapshot_id,
		VR_InputFBTAge (vr_input_fbt_manager.last_snapshot_time, now));
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
	{
		vr_fbt_role_status_t status;
		char identity[20];
		if (!VR_FBT_GetRoleStatus (&vr_input_fbt_manager, (vr_fbt_role_t)role, &status))
			continue;
		if (status.identity_kind == VR_FBT_IDENTITY_NONE)
		{
			Con_Printf ("  role %s: unassigned\n", VR_InputFBTRoleName ((vr_fbt_role_t)role));
			continue;
		}
		VR_InputFBTIdentityLabel (&status, NULL, identity, sizeof (identity));
		if (status.device_index == UINT_MAX)
			Con_Printf ("  role %s: %s offline %s tracking %d snapshot %llu age %.3fs\n",
				VR_InputFBTRoleName ((vr_fbt_role_t)role), VR_InputFBTStateName (status.state),
				identity, status.tracking_result,
				(unsigned long long)vr_input_fbt_manager.last_snapshot_id,
				VR_InputFBTAge (status.last_reconciled_time, now));
		else
			Con_Printf ("  role %s: %s index %u %s tracking %d snapshot %llu age %.3fs\n",
				VR_InputFBTRoleName ((vr_fbt_role_t)role), VR_InputFBTStateName (status.state),
				status.device_index, identity, status.tracking_result,
				(unsigned long long)vr_input_fbt_manager.last_snapshot_id,
				VR_InputFBTAge (status.last_reconciled_time, now));
	}
	for (unsigned int index = 0; index < VR_FBT_GetCandidateCount (&vr_input_fbt_manager); ++index)
	{
		vr_fbt_candidate_status_t status;
		char identity[20];
		const char *state;
		if (!VR_FBT_GetCandidate (&vr_input_fbt_manager, index, &status))
			continue;
		state = !status.connected ? "disconnected" : !status.pose_valid ? "connected-invalid" :
			status.tracking_result == VR_FBT_TRACKING_RESULT_RUNNING_OK ? "tracking" : "predicting";
		VR_InputFBTIdentityLabel (NULL, &status, identity, sizeof (identity));
		Con_Printf ("  candidate %u: %s index %u %s tracking %d snapshot %llu age %.3fs\n",
			index, state, status.device_index, identity, status.tracking_result,
			(unsigned long long)status.snapshot_id,
			VR_InputFBTAge (status.snapshot_time, now));
	}
}

static qboolean VR_InputFBTParseDecimal (const char *text, unsigned int *value)
{
	unsigned int parsed = 0;
	const unsigned char *cursor = (const unsigned char *)text;
	if (!text || !*text || !value)
		return false;
	while (*cursor)
	{
		unsigned int digit;
		if (*cursor < '0' || *cursor > '9')
			return false;
		digit = *cursor++ - '0';
		if (parsed > (UINT_MAX - digit) / 10)
			return false;
		parsed = parsed * 10 + digit;
	}
	*value = parsed;
	return true;
}

static int VR_InputFBTFindConnectedDevice (unsigned int device_index)
{
	for (unsigned int index = 0; index < VR_FBT_GetCandidateCount (&vr_input_fbt_manager); ++index)
	{
		vr_fbt_candidate_status_t status;
		if (VR_FBT_GetCandidate (&vr_input_fbt_manager, index, &status) &&
			status.device_index == device_index && status.connected)
			return (int)index;
	}
	return -1;
}

static void VR_InputFBTAssign_f (void)
{
	const char *selector;
	const char *serial = NULL;
	vr_fbt_role_t role;
	unsigned int device_index;
	int candidate = -1;
	qboolean explicit_index = false;

	if (Cmd_Argc () != 3 || !VR_InputFBTParseRole (Cmd_Argv (2), &role))
	{
		Con_Printf ("usage: vr_fbt_assign <index:<decimal>|serial:<safe>|device-index|safe-serial> <hip|left_foot|right_foot>\n");
		return;
	}
	selector = Cmd_Argv (1);
	if (!strncmp (selector, "index:", 6))
	{
		explicit_index = true;
		selector += 6;
	}
	else if (!strncmp (selector, "serial:", 7))
		serial = selector + 7;

	if (!serial && VR_InputFBTParseDecimal (selector, &device_index))
	{
		candidate = VR_InputFBTFindConnectedDevice (device_index);
		if (candidate >= 0)
		{
			if (!VR_FBT_AssignCandidate (&vr_input_fbt_manager, role, (unsigned int)candidate))
			{
				Con_Printf ("FBT: tracker is ambiguous or already assigned to another role\n");
				return;
			}
		}
		else if (explicit_index)
		{
			Con_Printf ("FBT: device index %u is not a connected tracker candidate\n", device_index);
			return;
		}
		else
			serial = selector;
	}
	else if (!serial)
	{
		if (explicit_index)
		{
			Con_Printf ("FBT: index selector requires a full decimal device index\n");
			return;
		}
		serial = selector;
	}

	if (serial)
	{
		unsigned int matches = 0;
		if (!VR_FBT_SerialIsSafe (serial))
		{
			Con_Printf ("FBT: serial selector must contain a safe serial\n");
			return;
		}
		for (unsigned int index = 0; index < VR_FBT_GetCandidateCount (&vr_input_fbt_manager); ++index)
		{
			vr_fbt_candidate_status_t status;
			if (VR_FBT_GetCandidate (&vr_input_fbt_manager, index, &status) &&
				status.has_safe_serial && !strcmp (status.serial, serial))
			{
				candidate = (int)index;
				++matches;
			}
		}
		if (matches > 1)
		{
			Con_Printf ("FBT: safe serial is ambiguous among current tracker candidates\n");
			return;
		}
		if (matches == 1)
		{
			if (!VR_FBT_AssignCandidate (&vr_input_fbt_manager, role, (unsigned int)candidate))
			{
				Con_Printf ("FBT: tracker is ambiguous or already assigned to another role\n");
				return;
			}
		}
		else if (!VR_FBT_BindSerial (&vr_input_fbt_manager, role, serial))
		{
			Con_Printf ("FBT: safe serial is already assigned to another role\n");
			return;
		}
	}
	Con_Printf ("FBT: assigned %s\n", VR_InputFBTRoleName (role));
}

static void VR_InputFBTUnassign_f (void)
{
	vr_fbt_role_t role;
	if (Cmd_Argc () != 2 || !VR_InputFBTParseRole (Cmd_Argv (1), &role))
	{
		Con_Printf ("usage: vr_fbt_unassign <hip|left_foot|right_foot>\n");
		return;
	}
	if (!VR_FBT_UnassignRole (&vr_input_fbt_manager, role))
	{
		Con_Printf ("FBT: unable to unassign role\n");
		return;
	}
	Con_Printf ("FBT: unassigned %s\n", VR_InputFBTRoleName (role));
}

static qboolean VR_InputHandIdentityAccepted (const vrxr_frame_t *frame, int hand)
{
	const vr_input_hand_state_t *state;
	const vrxr_input_t *input;

	if (!frame || hand < 0 || hand > 1)
		return false;
	state = &vr_input_hands[hand];
	input = &frame->hands[hand];
	return state->identity_valid && input->active &&
		state->role == VR_InputRoleForPhysicalHand (hand) && state->profile == input->profile;
}

static qboolean VR_InputHandAccepted (const vrxr_frame_t *frame, int hand)
{
	return VR_InputHandIdentityAccepted (frame, hand) &&
		!vr_input_hands[hand].wait_neutral;
}

qboolean VR_InputPhysicalHandAccepted (const vrxr_frame_t *frame,
	int physical_hand)
{
	return VR_InputHandAccepted (frame, physical_hand);
}

static void VR_InputClearPendingContactRecord (usercmd_t *pending)
{
	if (pending)
		memset (&pending->vr_contact, 0, sizeof (pending->vr_contact));
	memset (&vr_input_pending_contact_identity, 0,
		sizeof (vr_input_pending_contact_identity));
}

static void VR_InputClearPendingAkimboRecord (usercmd_t *pending)
{
	if (pending)
	{
		pending->vr_akimbo_active = false;
		pending->vr_akimbo_berserk = false;
		memset (pending->vr_akimbo_muzzle, 0,
			sizeof (pending->vr_akimbo_muzzle));
		memset (pending->vr_akimbo_angles, 0,
			sizeof (pending->vr_akimbo_angles));
	}
	memset (&vr_input_pending_akimbo_identity, 0,
		sizeof (vr_input_pending_akimbo_identity));
}

static qboolean VR_InputCalibrationContactAdjustmentActive (void)
{
	const qboolean active = VR_WeaponCalibrationAdjustActive ();

	if (active != vr_input_calibration_contact_adjusting)
	{
		vr_input_calibration_contact_adjusting = active;
		vr_input_contact_discontinuity = true;
		VR_InputClearPendingContactRecord (&cl.pendingcmd);
	}
	return active;
}

static void VR_InputClearPendingRecord (usercmd_t *pending)
{
	if (!pending)
	{
		VR_InputClearPendingContactRecord (NULL);
		VR_InputClearPendingAkimboRecord (NULL);
		return;
	}
	VectorCopy (vec3_origin, pending->vr_handpos);
	VectorCopy (vec3_origin, pending->vr_handrot);
	pending->vr_handpos_relative = false;
	pending->vr_active = false;
	VR_InputClearPendingAkimboRecord (pending);
	pending->vr_pending_move[0] = pending->vr_pending_move[1] = pending->vr_pending_move[2] = 0.0f;
	pending->vr_pending_angles[0] = pending->vr_pending_angles[1] = pending->vr_pending_angles[2] = 0.0f;
	pending->vr_pending_move_valid = false;
	pending->vr_pending_angles_valid = false;
	memset (&pending->vr_gorilla, 0, sizeof (pending->vr_gorilla));
	VR_InputClearPendingContactRecord (pending);
}

static void VR_InputGateMovement (usercmd_t *pending)
{
	vr_input_move_wait_neutral = true;
	if (pending)
	{
		pending->vr_pending_move[0] = pending->vr_pending_move[1] = pending->vr_pending_move[2] = 0.0f;
		pending->vr_pending_move_valid = false;
	}
}

static void VR_InputGateTurn (void)
{
	vr_input_turn_wait_neutral = true;
	vr_input_last_snap = 0;
}

static qboolean VR_InputMotionContextAccepted (const vrxr_frame_t *frame)
{
	if (!frame || !frame->focused || !frame->devices[0].valid ||
		cls.state != ca_connected || cls.signon != SIGNONS || cls.demoplayback ||
		cl.intermission || cl.paused || key_dest != key_game || Key_InputGrabActive () ||
		!vr_input_context_valid || !VR_InputContextMatchesCurrent (&vr_input_context))
		return false;
	return true;
}

static qboolean VR_InputWireVec (const float value[3])
{
	return value && isfinite (value[0]) && isfinite (value[1]) && isfinite (value[2]) &&
		value[0] >= VR_INPUT_WIRE_MIN && value[0] <= VR_INPUT_WIRE_MAX &&
		value[1] >= VR_INPUT_WIRE_MIN && value[1] <= VR_INPUT_WIRE_MAX &&
		value[2] >= VR_INPUT_WIRE_MIN && value[2] <= VR_INPUT_WIRE_MAX;
}

/* One completed XR sample, in the same world/body basis as the ordinary
 * private hand command. The movement solver owns contact; input only samples. */
static void VR_InputPrepareGorillaSample (usercmd_t *pending,
	const vrxr_frame_t *frame)
{
	vr_gorilla_input_t sample = {0};
	vec3_t head_horizontal, velocity;
	float viewheight, head_height, mapping_yaw, units_per_metre;

	if (!pending || !frame || !vr_gorilla.value ||
		!cl.vr_gorilla_supported || !cl.vr_gorilla_allowed ||
		cl.protocol_qsvr != QSVR_PROTOCOL_PINNED ||
		VR_WeaponMenu_IsOpenVR () || VR_WeaponCalibrationAdjustActive () ||
		!VR_InputControllerAim () || !VR_InputMotionContextAccepted (frame) ||
		CL_AngleLocked () || cl.stats[STAT_HEALTH] <= 0 ||
		!V_TrackedPlayerBase (&viewheight) ||
		!R_TrackedHeadBodyOffset (head_horizontal) ||
		!R_TrackedHeadEyeHeight (viewheight, &head_height) ||
		!V_TrackedMappingYaw (&mapping_yaw))
		goto unavailable;
	units_per_metre = V_VRUnitsPerMetre ();
	if (!isfinite (units_per_metre) || units_per_metre <= 0.0f)
		goto unavailable;
	VectorCopy (head_horizontal, sample.head);
	sample.head[2] = head_height;
	for (int hand = 0; hand < 2; ++hand)
	{
		const vrxr_device_t *device = &frame->devices[hand + 1];
		if (!VR_InputHandAccepted (frame, hand) || !device->valid ||
			!device->tracked || !device->velocity_valid ||
			!V_TrackedRawGripBodyOffset (hand, sample.hand[hand]) ||
			!VR_InputFBTMapTrackingVector (device->velocity,
				mapping_yaw, 0.0f, velocity))
			goto unavailable;
		/* Raw grip body mapping is head-relative horizontally; restore
		 * the same body-to-head offset carried by the sample's head. */
		VectorAdd (sample.hand[hand], head_horizontal, sample.hand[hand]);
		VectorScale (velocity, units_per_metre, sample.velocity[hand]);
		if (!VR_InputWireVec (sample.hand[hand]) ||
			!VR_InputWireVec (sample.velocity[hand]) ||
			DotProduct (sample.velocity[hand], sample.velocity[hand]) >
				VR_GORILLA_MAX_HAND_SPEED * VR_GORILLA_MAX_HAND_SPEED)
			goto unavailable;
		{
			vec3_t reach;
			VectorSubtract (sample.hand[hand], sample.head, reach);
			if (DotProduct (reach, reach) >
				VR_GORILLA_MAX_REACH * VR_GORILLA_MAX_REACH)
				goto unavailable;
		}
	}
	if (!VR_InputWireVec (sample.head) ||
		DotProduct (sample.head, sample.head) > 160.0f * 160.0f)
		goto unavailable;
	if (frame->reference_changed)
		vr_input_gorilla_discontinuity = true;
	sample.flags = VR_GORILLA_HANDS;
	pending->vr_gorilla = sample;
	return;

unavailable:
	vr_input_gorilla_discontinuity = true;
}

static qboolean VR_InputContactIsValid (const vr_weapon_contact_t *contact)
{
	const unsigned int shape = contact ? contact->flags & ~VR_WEAPON_CONTACT_HEAD_PRESENT : 0;
	const unsigned int hand_flags = contact ? contact->flags &
		(VR_WEAPON_CONTACT_LEFT_VALID | VR_WEAPON_CONTACT_RIGHT_VALID) : 0;
	const qboolean bilateral = hand_flags ==
		(VR_WEAPON_CONTACT_LEFT_VALID | VR_WEAPON_CONTACT_RIGHT_VALID);
	int hand;

	if (!contact ||
		(!bilateral && hand_flags != VR_WEAPON_CONTACT_LEFT_VALID &&
		 hand_flags != VR_WEAPON_CONTACT_RIGHT_VALID) ||
		(shape != hand_flags && shape !=
		(hand_flags | VR_WEAPON_CONTACT_IMMERSIVE_MELEE)) ||
		(bilateral && shape != (hand_flags |
			VR_WEAPON_CONTACT_IMMERSIVE_MELEE)) ||
		contact->modelindex < 1 || contact->modelindex > 0xffff ||
		!isfinite (contact->weapon) || contact->weapon < 0.0f ||
		contact->weapon > VR_INPUT_WIRE_MAX)
		return false;

	if (contact->flags & VR_WEAPON_CONTACT_HEAD_PRESENT)
	{
		if (!VR_InputBonkOffered () || bilateral ||
			!(shape & VR_WEAPON_CONTACT_IMMERSIVE_MELEE))
			return false;
		for (int axis = 0; axis < 3; ++axis)
			if (!isfinite (contact->head_angles[axis]) ||
				contact->head_angles[axis] < -180.0f || contact->head_angles[axis] >= 180.0f)
				return false;
	}
	for (hand = 0; hand < 2; ++hand)
	{
		const unsigned int hand_flag = hand == 0 ?
			VR_WEAPON_CONTACT_LEFT_VALID : VR_WEAPON_CONTACT_RIGHT_VALID;
		if (!(hand_flags & hand_flag))
			continue;
		if (!VR_InputWireVec (contact->grip[hand]) ||
			!VR_InputWireVec (contact->base[hand]) ||
			!VR_InputWireVec (contact->tip[hand]) ||
			!isfinite (contact->speed[hand]) || contact->speed[hand] < 0.0f ||
			contact->speed[hand] > VR_INPUT_CONTACT_SPEED_MAX)
			return false;
	}
	return true;
}

static qboolean VR_InputSelectedStockAxe (int *modelindex_out,
	qmodel_t **model_out, int *skin_out, aliashdr_t **geometry_out,
	stockaxe_edge_t *edge_out)
{
	const int modelindex = cl.stats[STAT_WEAPON];
	const qboolean alkaline = cl.vr_weapon_contact_profile ==
		VR_WEAPON_CONTACT_PROFILE_ALK;
	const qboolean copper = cl.vr_weapon_contact_profile ==
		VR_WEAPON_CONTACT_PROFILE_COPPER;
	const qboolean hrot = VR_InputHrotOffered ();
	const char *modelname = alkaline ? "progs/v_alkaxe20fps.mdl" :
		"progs/v_axe.mdl";
	qmodel_t *model;
	aliashdr_t *geometry;
	stockaxe_edge_t edge;
	const int skin = cl.viewent.skinnum;

	if (modelindex_out)
		*modelindex_out = 0;
	if (model_out)
		*model_out = NULL;
	if (skin_out)
		*skin_out = -1;
	if (geometry_out)
		*geometry_out = NULL;
	if (edge_out)
		memset (edge_out, 0, sizeof (*edge_out));

	if (!modelindex_out || !model_out || !skin_out || !geometry_out ||
		!edge_out || modelindex < 1 || modelindex >= MAX_MODELS)
		return false;
	model = cl.model_precache[modelindex];
	if (!model || model->needload || model != cl.viewent.model ||
		(!hrot && !copper && strcmp (model->name, modelname)) || skin < 0)
		return false;
	geometry = (aliashdr_t *)Mod_Extradata_CheckSkin (model, skin);
	if (!geometry || geometry->poseverttype != PV_QUAKE1 ||
		!(hrot ? Mod_GetHrotSickleEdge (model, geometry, skin, &edge) :
		  copper ? Mod_GetCopperAxeEdge (model, skin, &edge) :
		  alkaline ? Mod_GetAlkalineAxeEdge (model, skin, &edge) :
			Mod_GetStockAxeEdge (model, skin, &edge)) || !edge.valid)
		return false;

	*modelindex_out = modelindex;
	*model_out = model;
	*skin_out = skin;
	*geometry_out = geometry;
	*edge_out = edge;
	return true;
}

/* Hold only the selected VR viewmodel. Native QC frames and interpolation
 * history remain available for gameplay, desktop and other entities. */
qboolean VR_InputMeleeReadyPose (const entity_t *entity,
	const aliashdr_t *geometry, int *pose_out)
{
	const qmodel_t *model = VR_InputMeleeViewmodel ();
	vr_melee_gesture_profile_t profile;
	int ready_frame, pose, surfaces = 0;
	if (entity != &cl.viewent || !geometry || !pose_out || !model ||
		entity->model != model || geometry->numframes < 1)
		return false;
	if (VR_InputUsesNativeSwordCharge () && ((in_attack.state & 1) ||
		vr_input_native_melee_held == model))
		return false;
	if (Mod_HrotSickleSourceCRC (model))
	{
		stockaxe_edge_t edge;
		if (!VR_InputHrotMeleeAuthorized () ||
			geometry != Mod_Extradata_CheckSkin (entity->model, entity->skinnum) ||
			!Mod_GetHrotSickleEdge (model, geometry, entity->skinnum, &edge))
			return false;
		ready_frame = HROT_SICKLE_READY_FRAME;
	}
	else
	{
		if (!VR_InputGestureMeleeProfile (&profile) ||
			geometry != Mod_Extradata_CheckSkin (entity->model, entity->skinnum))
			return false;
		ready_frame = profile.ready_frame;
		if (ready_frame < 0 || ready_frame >= geometry->numframes)
			ready_frame = 0;
	}
	pose = geometry->frames[ready_frame].firstpose;
	for (const aliashdr_t *surface = geometry; surface; surface = surface->nextsurface)
	{
		const int count = (surface->poseverttype == PV_QUAKE3 ||
			surface->poseverttype == PV_MD5 ||
			surface->poseverttype == PV_MD5_8) ? surface->numframes : surface->numposes;
		if (++surfaces > MAX_SURFACES || pose < 0 || pose >= count)
			return false;
	}
	*pose_out = pose;
	return true;
}

static qboolean VR_InputSelectedHeldMelee (int *modelindex_out,
	qmodel_t **model_out, int *skin_out, aliashdr_t **geometry_out)
{
	const int modelindex = cl.stats[STAT_WEAPON];
	qmodel_t *model;
	aliashdr_t *geometry;
	const mod_held_melee_recipe_t *recipe;

	if (modelindex_out)
		*modelindex_out = 0;
	if (model_out)
		*model_out = NULL;
	if (skin_out)
		*skin_out = -1;
	if (geometry_out)
		*geometry_out = NULL;
	if (!modelindex_out || !model_out || !skin_out || !geometry_out ||
		modelindex < 1 || modelindex >= MAX_MODELS ||
		cl.stats[STAT_ACTIVEWEAPON] != 4096 || cl.viewent.skinnum < 0)
		return false;
	model = cl.model_precache[modelindex];
	if (!model || model->needload || model->type != mod_alias ||
		model != cl.viewent.model)
		return false;
	recipe = Mod_GetHeldMeleeRecipe (model->name);
	if (!recipe || recipe->contact_profile != cl.vr_weapon_contact_profile)
		return false;
	geometry = (aliashdr_t *)model->extradata[PV_QUAKE1];
	if (!geometry || geometry->poseverttype != PV_QUAKE1 ||
		geometry->numverts != recipe->source_vertices ||
		geometry->numtris != recipe->source_triangles ||
		geometry->numframes != recipe->frames ||
		cl.viewent.skinnum >= geometry->numskins)
		return false;
	*modelindex_out = modelindex;
	*model_out = model;
	*skin_out = cl.viewent.skinnum;
	*geometry_out = geometry;
	return true;
}


static qboolean VR_InputBonkPhysicalAllowed (void)
{
	int index, skin;
	qmodel_t *model;
	aliashdr_t *geometry;
	vr_melee_gesture_profile_t profile;
	vec3_t base, tip, delta;
	return VR_InputBonkOffered () && VR_InputGestureMeleeProfile (&profile) &&
		VR_InputSelectedHeldMelee (&index, &model, &skin, &geometry) &&
		V_HeldMeleeEdgeOffsets (base, tip, delta);
}

static qboolean VR_InputAliasTransformPoint (const float model_matrix[16],
	const vec3_t point, vec3_t transformed)
{
	if (!model_matrix || !point || !transformed ||
		!isfinite (point[0]) || !isfinite (point[1]) || !isfinite (point[2]))
		return false;
	transformed[0] = model_matrix[0] * point[0] + model_matrix[4] * point[1] +
		model_matrix[8] * point[2] + model_matrix[12];
	transformed[1] = model_matrix[1] * point[0] + model_matrix[5] * point[1] +
		model_matrix[9] * point[2] + model_matrix[13];
	transformed[2] = model_matrix[2] * point[0] + model_matrix[6] * point[1] +
		model_matrix[10] * point[2] + model_matrix[14];
	return isfinite (transformed[0]) && isfinite (transformed[1]) &&
		isfinite (transformed[2]);
}

static qboolean VR_InputRenderOffsetToBody (const vec3_t render_offset,
	float presentation_yaw, float mapping_yaw, vec3_t body_offset)
{
	vec3_t yaw_angles = {0.0f, presentation_yaw, 0.0f};
	vec3_t forward, right, up, tracking_offset;
	if (!render_offset || !body_offset || !isfinite (presentation_yaw) ||
		!isfinite (mapping_yaw) || !VR_InputWireVec (render_offset))
		return false;
	AngleVectors (yaw_angles, forward, right, up);
	/* Undo the visible renderer's yaw basis, then enter the raw command's
	 * mapping-yaw body frame. Both maps are proper rotations (determinant +1). */
	tracking_offset[0] = DotProduct (render_offset, right);
	tracking_offset[1] = DotProduct (render_offset, up);
	tracking_offset[2] = -DotProduct (render_offset, forward);
	return VR_InputWireVec (tracking_offset) &&
		VR_InputFBTMapTrackingVector (tracking_offset, mapping_yaw, 0.0f,
			body_offset) && VR_InputWireVec (body_offset);
}

/* Both command and presentation use this exact selected-axe edge. The alias
 * matrix has a zero lerp origin, so neither stair nor wall translation enters
 * the physical offsets. */
static qboolean VR_InputStockAxeRenderEdgeOffsets (int hand,
	aliashdr_t *geometry, const stockaxe_edge_t *edge,
	vec3_t render_base, vec3_t render_tip)
{
	lerpdata_t lerpdata;
	vec3_t hand_angles, model_angles, raw_base, raw_tip;
	float model_matrix[16];

	if (hand < 0 || hand > 1 || !geometry || !edge || !edge->valid ||
		!render_base || !render_tip || !isfinite (vr_gunmodelpitch.value) ||
		!V_TrackedPresentationHandAngles (hand, hand_angles) ||
		!VR_LocomotionHandRotToViewmodelAngles (hand_angles,
			model_angles, vr_gunmodelpitch.value))
		return false;
	memset (&lerpdata, 0, sizeof (lerpdata));
	VectorCopy (model_angles, lerpdata.angles);
	if (R_AliasViewmodelHandMatrix (&cl.viewent, geometry, &lerpdata,
		model_matrix, hand) < 0)
		return false;
	for (int axis = 0; axis < 3; ++axis)
	{
		if (!isfinite (geometry->scale[axis]) ||
			geometry->scale[axis] == 0.0f ||
			!isfinite (geometry->scale_origin[axis]))
			return false;
		raw_base[axis] = (edge->base[axis] -
			geometry->scale_origin[axis]) / geometry->scale[axis];
		raw_tip[axis] = (edge->tip[axis] -
			geometry->scale_origin[axis]) / geometry->scale[axis];
	}
	return VR_InputAliasTransformPoint (model_matrix, raw_base, render_base) &&
		VR_InputAliasTransformPoint (model_matrix, raw_tip, render_tip);
}

/* Return physical edge offsets in the command body frame. */
static qboolean VR_InputMeleeEdgeBodyOffsets (int hand,
	aliashdr_t *geometry, const stockaxe_edge_t *edge, qboolean held_mesh,
	float presentation_yaw, float mapping_yaw,
	vec3_t body_base, vec3_t body_tip)
{
	vec3_t render_base, render_tip;

	if (hand < 0 || hand > 1 || !geometry || !body_base || !body_tip ||
		(!held_mesh && (!edge || !edge->valid)))
		return false;
	if (held_mesh)
	{
		vec3_t hand_angles;
		if (!V_TrackedPresentationHandAngles (hand, hand_angles) ||
			!V_HeldMeleeRawEdgeOffsets (hand_angles,
				render_base, render_tip))
			return false;
	}
	else if (!VR_InputStockAxeRenderEdgeOffsets (hand, geometry, edge,
		render_base, render_tip))
		return false;
	return VR_InputRenderOffsetToBody (render_base, presentation_yaw,
		mapping_yaw, body_base) &&
		VR_InputRenderOffsetToBody (render_tip, presentation_yaw,
		mapping_yaw, body_tip);
}

qboolean VR_InputStockAxePresentationEdgeOffsets (int hand,
	vec3_t render_base, vec3_t render_tip)
{
	qmodel_t *model;
	aliashdr_t *geometry;
	stockaxe_edge_t edge;
	int modelindex, skin;

	if (!render_base || !render_tip || !VR_InputMeleeAuthorized () ||
		!VR_InputSelectedStockAxe (&modelindex, &model, &skin,
			&geometry, &edge))
		return false;
	return VR_InputStockAxeRenderEdgeOffsets (hand, geometry, &edge,
		render_base, render_tip);
}

static qboolean VR_InputContactSpeedBound (const vrxr_device_t *device,
	const vec3_t offset, float units_per_metre, float *speed)
{
	float linear_speed, angular_speed, radius;

	if (!device || !offset || !speed || !isfinite (units_per_metre) ||
		units_per_metre <= 0.0f || !device->velocity_valid ||
		!device->angular_velocity_valid ||
		!isfinite (device->velocity[0]) ||
		!isfinite (device->velocity[1]) ||
		!isfinite (device->velocity[2]) ||
		!isfinite (device->angular_velocity[0]) ||
		!isfinite (device->angular_velocity[1]) ||
		!isfinite (device->angular_velocity[2]) ||
		!VR_InputWireVec (offset))
		return false;
	linear_speed = sqrtf (device->velocity[0] * device->velocity[0] +
		device->velocity[1] * device->velocity[1] +
		device->velocity[2] * device->velocity[2]);
	angular_speed = sqrtf (device->angular_velocity[0] *
		device->angular_velocity[0] + device->angular_velocity[1] *
		device->angular_velocity[1] + device->angular_velocity[2] *
		device->angular_velocity[2]);
	radius = sqrtf (offset[0] * offset[0] + offset[1] * offset[1] +
		offset[2] * offset[2]) / units_per_metre;
	/* Rotation-invariant upper bound for a rigid point's physical speed. This
	 * is collision contact speed, not a melee strike-speed estimate. */
	*speed = linear_speed + angular_speed * radius;
	return isfinite (linear_speed) && isfinite (angular_speed) &&
		isfinite (radius) && isfinite (*speed) && *speed >= 0.0f &&
		*speed <= VR_INPUT_CONTACT_SPEED_MAX;
}

static qboolean VR_InputContactPointSpeed (const vrxr_device_t *device,
	const vec3_t body_offset, float mapping_yaw,
	float units_per_metre, float *speed)
{
	vec3_t linear_body, angular_body, offset_metres, rotational_velocity;
	vec3_t point_velocity;
	if (!device || !body_offset || !speed ||
		!isfinite (mapping_yaw) || !isfinite (units_per_metre) ||
		units_per_metre <= 0.0f || !device->velocity_valid ||
		!device->angular_velocity_valid || !VR_InputWireVec (body_offset) ||
		!isfinite (device->velocity[0]) || !isfinite (device->velocity[1]) ||
		!isfinite (device->velocity[2]) ||
		!isfinite (device->angular_velocity[0]) ||
		!isfinite (device->angular_velocity[1]) ||
		!isfinite (device->angular_velocity[2]) ||
		!VR_InputFBTMapTrackingVector (device->velocity, mapping_yaw,
			0.0f, linear_body) ||
		!VR_InputFBTMapTrackingVector (device->angular_velocity,
			mapping_yaw, 0.0f, angular_body))
		return false;

	for (int axis = 0; axis < 3; ++axis)
		offset_metres[axis] = body_offset[axis] / units_per_metre;
	rotational_velocity[0] = angular_body[1] * offset_metres[2] -
		angular_body[2] * offset_metres[1];
	rotational_velocity[1] = angular_body[2] * offset_metres[0] -
		angular_body[0] * offset_metres[2];
	rotational_velocity[2] = angular_body[0] * offset_metres[1] -
		angular_body[1] * offset_metres[0];
	for (int axis = 0; axis < 3; ++axis)
		point_velocity[axis] = linear_body[axis] + rotational_velocity[axis];
	*speed = sqrtf (point_velocity[0] * point_velocity[0] +
		point_velocity[1] * point_velocity[1] +
		point_velocity[2] * point_velocity[2]);
	return isfinite (offset_metres[0]) && isfinite (offset_metres[1]) &&
		isfinite (offset_metres[2]) && isfinite (rotational_velocity[0]) &&
		isfinite (rotational_velocity[1]) && isfinite (rotational_velocity[2]) &&
		VR_InputWireVec (point_velocity) && isfinite (*speed) && *speed >= 0.0f &&
		*speed <= VR_INPUT_CONTACT_SPEED_MAX;
}

static qboolean VR_InputGestureMeleeKnownPairSelection (void)
{
	const int modelindex = cl.stats[STAT_WEAPON];
	qmodel_t *model;
	const mod_akimbo_pair_recipe_t *recipe;

	if (modelindex < 1 || modelindex >= MAX_MODELS)
		return false;
	model = cl.model_precache[modelindex];
	if (!model || model->needload || model->type != mod_alias)
		return false;
	recipe = Mod_GetAkimboPairRecipe (model->name);
	return VR_InputAkimboRecipeIsBerserk (recipe, model);
}

/* Gesture geometry is classified by each loader's name/payload admission,
 * independently of the server's physical-contact profile. Classic caches
 * contain pose 0 only; an authored nonzero ready pose must not borrow them. */
static qboolean VR_InputGenericMeleeCachedEdge (qmodel_t *model,
	aliashdr_t *geometry, int skin, int pose, stockaxe_edge_t *edge)
{
	qboolean found;
	if (geometry->poseverttype == PV_QUAKE1)
		found = pose == 0 && (Mod_GetStockAxeEdge (model, skin, edge) ||
			Mod_GetCopperAxeEdge (model, skin, edge) ||
			Mod_GetAlkalineAxeEdge (model, skin, edge));
	else
		found = Mod_GetMD5StockAxeEdge (model, geometry, pose, pose, edge);
	return found && edge->valid;
}

/* Resolve only missing authored endpoints. Source identity belongs to the
 * existing stroke history, including at final merge; readiness transitions
 * must never become displacement. No physical-contact capability is needed. */
static qboolean VR_InputGenericMeleeEndpoints (vr_input_generic_melee_t *identity,
	vec3_t render[2])
{
	stockaxe_edge_t edge = {0};
	vec3_t known[2], authored[2], angles;
	entity_t *held;
	qboolean have_known = false;

	identity->geometry_format = identity->geometry->poseverttype;
	if (!V_TrackedPresentationHandAngles (identity->hand, angles))
		return false;
	if (!identity->profile.has_base || !identity->profile.has_tip)
	{
		held = V_HeldMeleeEntity ();
		if (held && V_HeldMeleeRawEdgeOffsets (angles, known[0], known[1]))
		{
			identity->edge_source = 2; // prepared held-tool owner
			identity->edge_model = held->model;
			identity->edge_geometry = (aliashdr_t *)held->model->extradata[PV_QUAKE1];
			identity->edge_pose = held->frame;
			have_known = true;
		}
		else if (VR_InputMeleeReadyPose (&cl.viewent, identity->geometry,
			&identity->edge_pose) && VR_InputGenericMeleeCachedEdge (identity->model,
			identity->geometry, identity->skin, identity->edge_pose, &edge))
		{
			if (!VR_InputStockAxeRenderEdgeOffsets (identity->hand, identity->geometry,
				&edge, known[0], known[1]))
				return false;
			identity->edge_source = 1; // selected cached blade
			identity->edge_model = identity->model;
			identity->edge_geometry = identity->geometry;
			have_known = true;
		}
		if (have_known)
			identity->edge_format = identity->edge_geometry->poseverttype;
	}
	if (identity->profile.has_base || identity->profile.has_tip)
	{
		edge.valid = true;
		VectorCopy (identity->profile.base, edge.base);
		VectorCopy (identity->profile.tip, edge.tip);
		if (!VR_InputStockAxeRenderEdgeOffsets (identity->hand, identity->geometry,
			&edge, authored[0], authored[1]))
			return false;
	}
	if (identity->profile.has_base)
		VectorCopy (authored[0], render[0]);
	else if (have_known)
		VectorCopy (known[0], render[0]);
	else
		VectorClear (render[0]);
	if (identity->profile.has_tip)
		VectorCopy (authored[1], render[1]);
	else if (have_known)
		VectorCopy (known[1], render[1]);
	else if (!VR_WeaponCalibrationCurrentMuzzle (identity->muzzle) ||
		!VR_LocomotionMuzzleOffsetToWorld (identity->muzzle, angles,
			identity->gun_scale, identity->gun_pitch, identity->hand == 0, render[1]))
		return false;
	return true;
}

static qboolean VR_InputGenericMeleeIdentity (const vrxr_frame_t *frame,
	int hand, vr_input_generic_melee_t *identity, vec3_t render[2])
{
	const int modelindex = cl.stats[STAT_WEAPON];
	vec3_t unused_render[2];

	memset (identity, 0, sizeof (*identity));
	if (VR_InputUsesNativeMeleeTrigger () && ((in_attack.state & 1) ||
		vr_input_native_melee_held == cl.viewent.model))
		return false;
	if (VR_InputThrowWeapon () && (vr_input_throw.motion.holding ||
		vr_input_throw.intent != VR_THROW_IDLE))
		return false;
	if (modelindex > 0 && modelindex < MAX_MODELS && cl.model_precache[modelindex])
	{
		const mod_held_melee_recipe_t *recipe =
			Mod_GetHeldMeleeRecipe (cl.model_precache[modelindex]->name);
		if (recipe && recipe->contact_profile == VR_WEAPON_CONTACT_PROFILE_BONK)
			return false;
	}

	if (!VR_InputMotionContextAccepted (frame) || !frame->sample_id ||
		!frame->should_render || frame->reference_changed ||
		!isfinite (frame->sample_time_seconds) ||
		!isfinite (vr_immersive_melee.value) || vr_immersive_melee.value == 0 ||
		!VR_InputControllerAim () || !V_TrackedSessionActive () || CL_AngleLocked () ||
		VR_WeaponMenu_IsOpenVR () || VR_WeaponCalibrationAdjustActive () ||
		hand < 0 || hand > 1 || !VR_InputHandAccepted (frame, hand) ||
		!frame->devices[0].tracked || frame->devices[0].kind != VRXR_DEVICE_HEAD ||
		frame->devices[0].hand != -1 ||
		!frame->devices[hand + 1].valid || !frame->devices[hand + 1].tracked ||
		frame->devices[hand + 1].kind != VRXR_DEVICE_HAND ||
		frame->devices[hand + 1].hand != hand || cl.stats[STAT_HEALTH] <= 0 ||
		!cl.worldmodel || cl.worldmodel->needload || !cl.entities ||
		cl.viewentity <= 0 || cl.viewentity >= cl.num_entities ||
		modelindex < 1 || modelindex >= MAX_MODELS || cl.viewent.skinnum < 0)
		return false;
	identity->model = cl.model_precache[modelindex];
	if (!identity->model || identity->model->needload ||
		identity->model->type != mod_alias || identity->model != cl.viewent.model ||
		!VR_InputGestureMeleeProfile (&identity->profile) ||
		(!VR_InputGestureMeleeKnownPairSelection () &&
		 hand != VR_InputDominantPhysicalHand ()))
		return false;
	identity->geometry = (aliashdr_t *)Mod_Extradata_CheckSkin (identity->model, cl.viewent.skinnum);
	if (!identity->geometry ||
		!VR_WeaponCalibrationLookupHeld (identity->model->name,
			identity->geometry->poseverttype == PV_MD5 ||
			identity->geometry->poseverttype == PV_MD5_8,
			identity->held, &identity->held_scale))
		return false;
	identity->gun_scale = vr_gunmodelscale.value;
	identity->gun_pitch = vr_gunmodelpitch.value;
	identity->gun_height = vr_gunmodely.value;
	identity->gun_angle = Cvar_VariableValue ("vr_gunangle");
	if (!isfinite (identity->gun_angle))
		identity->gun_angle = 32.0f; // match the view owner's effective fallback
	identity->entity_scale = ENTSCALE_DECODE (cl.viewent.netstate.scale);
	identity->units = V_VRUnitsPerMetre ();
	if (!isfinite (identity->units) || identity->units <= 0 ||
		!isfinite (identity->gun_scale) || identity->gun_scale <= 0 ||
		!isfinite (identity->gun_pitch) || !isfinite (identity->gun_height) ||
		!isfinite (identity->entity_scale) || identity->entity_scale == 0)
		return false;
	identity->modelindex = modelindex;
	identity->weapon = cl.stats[STAT_ACTIVEWEAPON];
	identity->skin = cl.viewent.skinnum;
	identity->hand = hand;
	identity->controller_profile = frame->hands[hand].profile;
	identity->generation = vr_input_reset_generation;
	if (!VR_InputGenericMeleeEndpoints (identity, render ? render : unused_render))
		return false;
	identity->valid = true;
	return true;
}

static qboolean VR_InputGenericMeleeSameIdentity (const vr_input_generic_melee_t *a,
	const vr_input_generic_melee_t *b)
{
	return a->valid && b->valid && a->model == b->model && a->geometry == b->geometry &&
		a->geometry_format == b->geometry_format && a->edge_source == b->edge_source &&
		a->edge_model == b->edge_model && a->edge_geometry == b->edge_geometry &&
		a->edge_pose == b->edge_pose && a->edge_format == b->edge_format &&
		a->modelindex == b->modelindex && a->weapon == b->weapon &&
		a->skin == b->skin && a->hand == b->hand &&
		a->controller_profile == b->controller_profile && a->generation == b->generation &&
		!memcmp (&a->profile, &b->profile, sizeof (a->profile)) &&
		!memcmp (a->held, b->held, sizeof (a->held)) &&
		!memcmp (a->muzzle, b->muzzle, sizeof (a->muzzle)) &&
		a->held_scale == b->held_scale && a->gun_scale == b->gun_scale &&
		a->gun_pitch == b->gun_pitch && a->gun_height == b->gun_height &&
		a->gun_angle == b->gun_angle && a->entity_scale == b->entity_scale && a->units == b->units;
}

/* Reuse the existing stroke state: unfinished direction is coherent displacement
 * in metres; consumed direction is normalized for the same-endpoint rearm test. */
static void VR_InputAdvanceMeleeStroke (vr_input_generic_melee_t *state,
	const vec3_t motion[2], const float speed[2], float units, double time)
{
	const float start_speed = fminf (0.4f, state->profile.speed);
	const float rearm_speed = fminf (0.25f, state->profile.speed);
	const float strike_distance = state->profile.has_speed ? 0.06f : 0.10f;
	const float lengths[2] = {VectorLength (motion[0]), VectorLength (motion[1])};
	int endpoint = state->endpoint;
	float length, direction_length;
	qboolean reversal;

	if (!state->consumed && state->arc == 0.0f)
	{
		endpoint = lengths[1] > lengths[0] ? 1 : 0;
		if (speed[endpoint] < start_speed)
			endpoint = 1 - endpoint;
		if (speed[endpoint] < start_speed || lengths[endpoint] <= 0.0001f)
			return;
		state->endpoint = endpoint;
	}
	length = lengths[endpoint];
	direction_length = VectorLength (state->direction);
	reversal = direction_length > 0.0f && length > 0.0001f &&
		length >= 0.5f * fmaxf (lengths[0], lengths[1]) &&
		DotProduct (motion[endpoint], state->direction) < -0.5f * length * direction_length;
	if (speed[endpoint] < 0.05f ||
		(state->consumed && (speed[endpoint] < rearm_speed || reversal)) ||
		(!state->consumed && reversal))
	{
		state->arc = 0.0f;
		state->base_arc = 0.0f;
		state->consumed = false;
		VectorClear (state->direction);
		/* Rest/reversal begins a new stroke, not effort towards its strike.
		 * Preserve already pending input until final merge or normal expiry. */
		return;
	}
	if (!state->consumed && length > 0.0001f)
	{
		const float swing_distance = isfinite (vr_melee_swing_distance.value) ?
			CLAMP (0.0f, vr_melee_swing_distance.value, 1.0f) : 0.2f;
		for (int axis = 0; axis < 3; ++axis)
			state->direction[axis] += motion[endpoint][axis] / units;
		state->arc = VectorLength (state->direction);
		state->base_arc += lengths[0] / units;
		if (state->arc >= strike_distance && state->base_arc >= swing_distance &&
			speed[endpoint] >= state->profile.speed)
		{
			state->pending = true;
			state->intent_time = time;
			state->consumed = true;
			VectorNormalize (state->direction);
		}
	}
}

static void VR_InputPrepareGenericMelee (const vrxr_frame_t *frame, int hand)
{
	vr_input_generic_melee_t identity;
	vr_input_generic_melee_t *state;
	vec3_t render[2], offsets[2], points[2], motion[2];
	vec3_t grip, tracking_grip;
	float yaw, speed[2];
	vrxr_device_t controller;
	double seconds;

	if (hand < 0 || hand > 1)
		return;
	state = &vr_input_generic_melee[hand];
	if (!VR_InputGenericMeleeIdentity (frame, hand, &identity, render) ||
		!V_TrackedPresentationYaw (&yaw) ||
		!VR_LocomotionControllerDevice (frame, identity.hand, &controller))
		goto reset;
	/* Absolute physical endpoints and velocities share the fixed XR reference.
	 * Head motion and virtual locomotion cannot create or erase swing travel. */
	for (int axis = 0; axis < 3; ++axis)
		tracking_grip[axis] = controller.matrix[axis][3];
	if (!VR_InputFBTMapTrackingVector (tracking_grip, 0.0f, 0.0f, grip))
		goto reset;
	VectorScale (grip, identity.units, grip);
	for (int point = 0; point < 2; ++point)
	{
		if (!VR_InputRenderOffsetToBody (render[point], yaw, 0.0f, offsets[point]) ||
			VectorLength (offsets[point]) > 96.0f ||
			!VR_InputContactPointSpeed (&controller,
				offsets[point], 0.0f, identity.units, &speed[point]))
			goto reset;
		VectorAdd (grip, offsets[point], points[point]);
		if (!VR_InputWireVec (points[point]))
			goto reset;
	}
	if (!VR_InputGenericMeleeSameIdentity (&identity, state))
		*state = identity;
	else if (state->sample_id == frame->sample_id)
		return;
	seconds = frame->sample_time_seconds - state->sample_time;
	if (!state->sample_id || seconds <= 0 || seconds > 0.1)
	{
		state->arc = 0;
		state->base_arc = 0;
		VectorClear (state->direction);
		state->consumed = false;
		state->pending = false;
		goto baseline;
	}
	for (int point = 0; point < 2; ++point)
	{
		float metres;
		VectorSubtract (points[point], state->previous[point], motion[point]);
		metres = VectorLength (motion[point]) / identity.units;
		if (!isfinite (metres) || metres > 2.0f * speed[point] * seconds + 0.01f)
			goto reset;
	}
	VR_InputAdvanceMeleeStroke (state, motion, speed, identity.units,
		frame->sample_time_seconds);
baseline:
	memcpy (state->previous, points, sizeof (points));
	state->sample_id = frame->sample_id;
	state->sample_time = frame->sample_time_seconds;
	return;
reset:
	memset (state, 0, sizeof (*state));
}

/* World-space blade trail of the held gesture-melee weapon: grip and tip of
 * the visible model for the last fraction of a second. */
#define VR_MELEE_TRAIL_SAMPLES 24
#define VR_MELEE_TRAIL_SECONDS 0.4
typedef struct
{
	vec3_t base, tip;
	double time;
} vr_melee_trail_sample_t;
static vr_melee_trail_sample_t vr_melee_trail[VR_MELEE_TRAIL_SAMPLES];
static int vr_melee_trail_count, vr_melee_trail_next;

static void VR_InputRecordMeleeTrail (void)
{
	vec3_t angles, muzzle, offset;
	vr_melee_trail_sample_t *sample;
	const int dominant = VR_InputDominantPhysicalHand ();
	if (!VR_InputGestureMeleeActive () || dominant < 0 ||
		!V_TrackedPresentationHandAngles (dominant, angles) ||
		!VR_WeaponCalibrationCurrentMuzzle (muzzle) ||
		!VR_LocomotionMuzzleOffsetToWorld (muzzle, angles, vr_gunmodelscale.value,
			vr_gunmodelpitch.value, dominant == 0, offset) ||
		!VR_InputWireVec (cl.viewent.origin))
	{
		vr_melee_trail_count = 0;
		return;
	}
	if (vr_melee_trail_count)
	{
		const int last = (vr_melee_trail_next + VR_MELEE_TRAIL_SAMPLES - 1) % VR_MELEE_TRAIL_SAMPLES;
		if (vr_melee_trail[last].time == cl.time)
			return;
	}
	sample = &vr_melee_trail[vr_melee_trail_next];
	VectorCopy (cl.viewent.origin, sample->base);
	VectorAdd (cl.viewent.origin, offset, sample->tip);
	sample->time = cl.time;
	vr_melee_trail_next = (vr_melee_trail_next + 1) % VR_MELEE_TRAIL_SAMPLES;
	if (vr_melee_trail_count < VR_MELEE_TRAIL_SAMPLES)
		++vr_melee_trail_count;
}

/* Fraction along p0->p1 where it enters [mins,maxs], or -1. */
static float VR_InputSegmentBoxFraction (const vec3_t p0, const vec3_t p1,
	const vec3_t mins, const vec3_t maxs)
{
	float enter = 0.0f, leave = 1.0f;
	for (int axis = 0; axis < 3; ++axis)
	{
		const float delta = p1[axis] - p0[axis];
		if (fabsf (delta) < 1e-6f)
		{
			if (p0[axis] < mins[axis] || p0[axis] > maxs[axis])
				return -1.0f;
			continue;
		}
		float t0 = (mins[axis] - p0[axis]) / delta;
		float t1 = (maxs[axis] - p0[axis]) / delta;
		if (t0 > t1)
		{
			const float swap = t0;
			t0 = t1;
			t1 = swap;
		}
		enter = q_max (enter, t0);
		leave = q_min (leave, t1);
		if (enter > leave)
			return -1.0f;
	}
	return enter;
}

/* A gesture strike lets the mod's own melee code run (damage, reach,
 * cooldown), but that code traces straight along the hand aim. Point the
 * strike command at the first monster the blade passed through during the
 * swing, if the mod's trace from the hand source can reach it. One target per
 * swing; native QuakeC still decides the hit. */
static float VR_InputNativeMeleeReach (void)
{
	const qmodel_t *model = VR_InputMeleeViewmodel ();
	if (model && cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_DWELL &&
		!strcmp (model->name, "progs/v_axeb.mdl"))
		return 96.0f;
	return VR_InputUsesNativeSwordCharge () ? 80.0f : 64.0f;
}

void VR_InputSteerMeleeStrike (usercmd_t *cmd)
{
	const entity_t *self;
	vec3_t source, best_mins, best_maxs;
	float native_reach;
	double newest;
	float best_order = -1.0f;
	int best_entity = 0;

	if (!cmd || !(cmd->buttons & BUTTON_ATTACK) || !cmd->vr_active ||
		(cmd->vr_contact.flags & VR_WEAPON_CONTACT_IMMERSIVE_MELEE) ||
		!cmd->vr_handpos_relative || vr_melee_trail_count < 2 ||
		!VR_InputGestureMeleeActive () || cl.viewentity < 1 ||
		cl.viewentity >= cl.num_entities)
		return;
	self = &cl.entities[cl.viewentity];
	native_reach = VR_InputNativeMeleeReach ();
	VectorAdd (self->origin, cmd->vr_handpos, source);
	newest = vr_melee_trail[(vr_melee_trail_next + VR_MELEE_TRAIL_SAMPLES - 1) % VR_MELEE_TRAIL_SAMPLES].time;

	for (int e = cl.maxclients + 1; e < cl.num_entities; ++e)
	{
		const entity_t *ent = &cl.entities[e];
		vec3_t mins, maxs, closest;
		float reach = 0.0f;
		if (!ent->model || ent->model->type != mod_alias || ent->model->flags ||
			ent->msgtime != cl.mtime[0] || e == cl.viewentity)
			continue; /* rotating items, gibs and projectiles carry model flags */
		for (int axis = 0; axis < 3; ++axis)
		{
			mins[axis] = ent->origin[axis] + ent->model->mins[axis] - 2.0f;
			maxs[axis] = ent->origin[axis] + ent->model->maxs[axis] + 2.0f;
			closest[axis] = CLAMP (mins[axis], source[axis], maxs[axis]);
			reach += (closest[axis] - source[axis]) * (closest[axis] - source[axis]);
		}
		if (reach > native_reach * native_reach)
			continue;
		/* Oldest pair first: the earliest crossing is the first thing hit. */
		for (int k = vr_melee_trail_count - 1, order = 0; k >= 1; --k, ++order)
		{
			const vr_melee_trail_sample_t *a = &vr_melee_trail[(vr_melee_trail_next + VR_MELEE_TRAIL_SAMPLES - 1 - k) % VR_MELEE_TRAIL_SAMPLES];
			const vr_melee_trail_sample_t *b = &vr_melee_trail[(vr_melee_trail_next + VR_MELEE_TRAIL_SAMPLES - k) % VR_MELEE_TRAIL_SAMPLES];
			float hit = -1.0f;
			if (newest - a->time > VR_MELEE_TRAIL_SECONDS)
				continue;
			for (int step = 0; step <= 4 && hit < 0.0f; ++step)
			{
				vec3_t p0, p1;
				const float along = step / 4.0f;
				for (int axis = 0; axis < 3; ++axis)
				{
					p0[axis] = a->base[axis] + along * (a->tip[axis] - a->base[axis]);
					p1[axis] = b->base[axis] + along * (b->tip[axis] - b->base[axis]);
				}
				hit = VR_InputSegmentBoxFraction (p0, p1, mins, maxs);
			}
			if (hit < 0.0f)
				hit = VR_InputSegmentBoxFraction (b->base, b->tip, mins, maxs);
			if (hit >= 0.0f)
			{
				const float key = order + hit;
				if (best_order < 0.0f || key < best_order)
				{
					best_order = key;
					best_entity = e;
					VectorCopy (mins, best_mins);
					VectorCopy (maxs, best_maxs);
				}
				break;
			}
		}
	}
	if (best_entity)
	{
		vec3_t center, dir, angles;
		for (int axis = 0; axis < 3; ++axis)
			center[axis] = 0.5f * (best_mins[axis] + best_maxs[axis]);
		VectorSubtract (center, source, dir);
		if (VectorNormalize (dir) > 0.0f)
		{
			VectorAngles (dir, NULL, angles);
			angles[ROLL] = cmd->vr_handrot[ROLL];
			if (isfinite (angles[0]) && isfinite (angles[1]) && isfinite (angles[2]))
				VectorCopy (angles, cmd->vr_handrot);
		}
	}
}

unsigned int VR_InputMergeMeleeAttack (unsigned int buttons, qboolean isfinal)
{
	vr_melee_gesture_profile_t profile;
	const vrxr_frame_t *frame = GL_OpenXRFrame ();
	const qmodel_t *native = VR_InputUsesNativeMeleeTrigger () ?
		VR_InputMeleeViewmodel () : NULL;
	const qboolean native_edge = native && ((buttons & BUTTON_ATTACK) ||
		vr_input_native_melee_held == native);
	qboolean pulse = false;
	if (isfinal)
		vr_input_native_melee_held = (buttons & BUTTON_ATTACK) ? native : NULL;
	if (VR_InputBonkOffered ())
		return VR_InputBonkPhysicalAllowed () ? buttons & ~BUTTON_ATTACK : buttons;

	/* The Altar of Storms uses a held attack to wind up its longsword.
	 * It still accepts a short gesture attack when the trigger is unused. */
	if (VR_InputGestureMeleeProfile (&profile) && !native)
	{
		buttons &= ~BUTTON_ATTACK;
		if (VR_InputGestureMeleeKnownPairSelection ())
			buttons &= ~(1u << 4);
	}
	for (int hand = 0; hand < 2; ++hand)
	{
		vr_input_generic_melee_t identity;
		vr_input_generic_melee_t *state = &vr_input_generic_melee[hand];
		double age;
		if (!state->pending)
			continue;
		if (native_edge)
		{
			if (isfinal)
				state->pending = false;
			continue;
		}
		if (!VR_InputGenericMeleeIdentity (frame, hand, &identity, NULL) ||
			!VR_InputGenericMeleeSameIdentity (&identity, state))
		{
			memset (state, 0, sizeof (*state));
			continue;
		}
		age = frame->sample_time_seconds - state->intent_time;
		if (!isfinite (age) || age < 0 || age > 0.1)
		{
			state->pending = false;
			continue;
		}
		pulse = true;
		if (isfinal)
			state->pending = false;
	}
	return pulse ? buttons | BUTTON_ATTACK : buttons;
}

static qboolean VR_InputPrepareCollisionContact (usercmd_t *pending,
	const vrxr_frame_t *frame, int hand, const vec3_t grip,
	const vec3_t world_muzzle, int modelindex, qmodel_t *model)
{
	vr_weapon_contact_t contact;
	vrxr_device_t controller;
	const vrxr_device_t *device;
	const vr_input_hand_state_t *hand_state;
	float units_per_metre, contact_speed;
	int weapon;
	int flag;

	if (!pending || !frame || hand < 0 || hand > 1 || !model ||
		!frame->sample_id || cl.protocol_qsvr != QSVR_PROTOCOL_PINNED ||
		VR_WeaponCalibrationAdjustActive () ||
		!VR_WeaponCollisionAuthorized () || !VR_InputControllerAim () ||
		!V_TrackedSessionActive () ||
		!VR_InputMotionContextAccepted (frame) || CL_AngleLocked () ||
		!pending->vr_active || !pending->vr_handpos_relative ||
		!VR_InputWireVec (pending->vr_handpos) ||
		!VR_InputWireVec (grip) || !VR_InputWireVec (world_muzzle) ||
		cls.state != ca_connected || cls.signon != SIGNONS ||
		cls.demoplayback || cl.intermission || cl.paused ||
		key_dest != key_game || cl.stats[STAT_HEALTH] <= 0 ||
		!cl.worldmodel || cl.worldmodel->needload || !cl.entities ||
		cl.viewentity <= 0 || cl.viewentity >= cl.num_entities ||
		modelindex != cl.stats[STAT_WEAPON] || modelindex < 1 ||
		modelindex >= MAX_MODELS || cl.model_precache[modelindex] != model ||
		!VR_WeaponCalibrationStockRangedViewmodel (model->name) ||
		!VR_InputHandAccepted (frame, hand) ||
		!frame->focused || !frame->should_render ||
		!frame->devices[0].valid || !frame->devices[0].tracked ||
		!frame->devices[hand + 1].valid ||
		!frame->devices[hand + 1].tracked ||
		frame->devices[hand + 1].hand != hand)
		return false;

	weapon = cl.stats[STAT_ACTIVEWEAPON];
	if (weapon < 0 || weapon > (int)VR_INPUT_WIRE_MAX)
		return false;
	if (!VR_LocomotionControllerDevice (frame, hand, &controller))
		return false;
	device = &controller;
	hand_state = &vr_input_hands[hand];
	units_per_metre = V_VRUnitsPerMetre ();
	if (!isfinite (units_per_metre) || units_per_metre <= 0.0f)
		return false;

	memset (&contact, 0, sizeof (contact));
	flag = hand == 0 ? VR_WEAPON_CONTACT_LEFT_VALID :
		VR_WEAPON_CONTACT_RIGHT_VALID;
	contact.flags = (unsigned int)flag;
	contact.modelindex = modelindex;
	contact.weapon = (float)weapon;
	VectorCopy (grip, contact.grip[hand]);
	VectorCopy (grip, contact.base[hand]);
	VectorAdd (grip, world_muzzle, contact.tip[hand]);
	if (!VR_InputContactSpeedBound (device, world_muzzle, units_per_metre,
		&contact_speed))
		return false;
	contact.speed[hand] = contact_speed;
	if (!VR_InputContactIsValid (&contact))
		return false;

	pending->vr_contact = contact;
	vr_input_pending_contact_identity.sample_id = frame->sample_id;
	vr_input_pending_contact_identity.model = model;
	vr_input_pending_contact_identity.modelindex = modelindex;
	vr_input_pending_contact_identity.weapon = weapon;
	vr_input_pending_contact_identity.hand = hand;
	vr_input_pending_contact_identity.role = hand_state->role;
	vr_input_pending_contact_identity.profile = hand_state->profile;
	vr_input_pending_contact_identity.device_hand = device->hand;
	vr_input_pending_contact_identity.reset_generation =
		vr_input_reset_generation;
	strncpy (vr_input_pending_contact_identity.model_name, model->name,
		sizeof (vr_input_pending_contact_identity.model_name) - 1);
	vr_input_pending_contact_identity.model_name[
		sizeof (vr_input_pending_contact_identity.model_name) - 1] = '\0';
	memcpy (vr_input_pending_contact_identity.serial, device->serial,
		sizeof (vr_input_pending_contact_identity.serial));
	return true;
}

static qboolean VR_InputPhysicalEdgeWithinBounds (const vec3_t grip,
	const vec3_t base, const vec3_t tip)
{
	vec3_t blade;
	VectorSubtract (tip, base, blade);
	if (VectorLength (blade) > 32.0f || VectorLength (grip) > 96.0f ||
		VectorLength (base) > 96.0f || VectorLength (tip) > 96.0f)
		return false;
	for (int axis = 0; axis < 3; ++axis)
		if (fabsf (grip[axis] + base[axis]) > 96.0f ||
			fabsf (grip[axis] + tip[axis]) > 96.0f)
			return false;
	return true;
}

static qboolean VR_InputPrepareMeleeContact (usercmd_t *pending,
	const vrxr_frame_t *frame, int hand, const vec3_t grip, int modelindex,
	qmodel_t *model, int skin, aliashdr_t *geometry,
	const stockaxe_edge_t *edge, qboolean held_mesh,
	const vec3_t body_base, const vec3_t body_tip, float mapping_yaw)
{
	const qboolean hrot = !held_mesh && VR_InputHrotOffered ();
	vr_weapon_contact_t contact;
	vrxr_device_t controller;
	const vrxr_device_t *device;
	const vr_input_hand_state_t *hand_state;
	float units_per_metre, point_speed;
	int weapon;

	if ((!hrot && (!held_mesh ||
		(!VR_InputPhysicalMeleeAllowed () && !VR_InputBonkPhysicalAllowed ()))) ||
		!pending || !frame || hand < 0 || hand > 1 || !model || !geometry ||
		(!held_mesh && (!edge || !edge->valid)) || !body_base || !body_tip ||
		!VR_InputWireVec (body_base) || !VR_InputWireVec (body_tip) ||
		!frame->sample_id || frame->reference_changed ||
		VR_WeaponMenu_IsOpenVR () || VR_WeaponCalibrationAdjustActive () ||
		!(held_mesh ? VR_InputHeldMeleeAuthorized () :
			VR_InputMeleeAuthorized ()) ||
		!VR_InputMotionContextAccepted (frame) || CL_AngleLocked () ||
		!V_TrackedSessionActive () || !VR_InputControllerAim () ||
		!pending->vr_active || !pending->vr_handpos_relative ||
		!VR_InputWireVec (pending->vr_handpos) || !VR_InputWireVec (grip) ||
		!VR_InputHandAccepted (frame, hand) || !frame->focused ||
		!frame->should_render || !frame->devices[0].valid ||
		!frame->devices[0].tracked || frame->devices[0].kind != VRXR_DEVICE_HEAD ||
		frame->devices[0].hand != -1 || !frame->devices[hand + 1].valid ||
		!frame->devices[hand + 1].tracked ||
		frame->devices[hand + 1].kind != VRXR_DEVICE_HAND ||
		frame->devices[hand + 1].hand != hand ||
		modelindex != cl.stats[STAT_WEAPON] || modelindex < 1 ||
		modelindex >= MAX_MODELS || cl.model_precache[modelindex] != model ||
		cl.viewent.model != model || cl.viewent.skinnum != skin ||
		cl.stats[STAT_HEALTH] <= 0 || !cl.worldmodel ||
		cl.worldmodel->needload || !cl.entities || cl.viewentity <= 0 ||
		cl.viewentity >= cl.num_entities || !isfinite (mapping_yaw))
		return false;

	weapon = cl.stats[STAT_ACTIVEWEAPON];
	if (weapon < 0 || weapon > (int)VR_INPUT_WIRE_MAX)
		return false;
	if (!VR_LocomotionControllerDevice (frame, hand, &controller))
		return false;
	device = &controller;
	hand_state = &vr_input_hands[hand];
	units_per_metre = V_VRUnitsPerMetre ();
	if (!isfinite (units_per_metre) || units_per_metre <= 0.0f)
		return false;

	if (!VR_InputContactPointSpeed (device, body_tip, mapping_yaw,
			units_per_metre, &point_speed))
		return false;
	if (held_mesh)
	{
		float base_speed;
		/* Both contact endpoints and effort use the raw tracked edge. */
		if (!VR_InputContactPointSpeed (device, body_base, mapping_yaw,
			units_per_metre, &base_speed))
			return false;
		point_speed = fmaxf (point_speed, base_speed);
	}

	memset (&contact, 0, sizeof (contact));
	contact.flags = (hand == 0 ? VR_WEAPON_CONTACT_LEFT_VALID :
		VR_WEAPON_CONTACT_RIGHT_VALID) | VR_WEAPON_CONTACT_IMMERSIVE_MELEE;
	contact.modelindex = modelindex;
	contact.weapon = (float)weapon;
	VectorCopy (grip, contact.grip[hand]);
	VectorAdd (grip, body_base, contact.base[hand]);
	VectorAdd (grip, body_tip, contact.tip[hand]);
	contact.speed[hand] = point_speed;
	if (!VR_InputBonkOffered () && !VR_InputPhysicalEdgeWithinBounds (grip, body_base, body_tip))
		return false;
	if (VR_InputBonkOffered ())
	{
		if (!V_TrackedMovementAngles (VR_MOVEMENT_MODE_FOLLOW_HEAD, hand,
			contact.head_angles))
			return false;
		for (int axis = 0; axis < 3; ++axis)
		{
			if (!isfinite (contact.head_angles[axis]))
				return false;
			float angle = fmodf (contact.head_angles[axis], 360.0f);
			if (angle >= 180.0f) angle -= 360.0f;
			if (angle < -180.0f) angle += 360.0f;
			contact.head_angles[axis] = angle;
		}
		contact.flags |= VR_WEAPON_CONTACT_HEAD_PRESENT;
	}
	if (!VR_InputContactIsValid (&contact))
		return false;

	pending->vr_contact = contact;
	vr_input_pending_contact_identity.sample_id = frame->sample_id;
	vr_input_pending_contact_identity.model = model;
	vr_input_pending_contact_identity.modelindex = modelindex;
	vr_input_pending_contact_identity.weapon = weapon;
	vr_input_pending_contact_identity.hand = hand;
	vr_input_pending_contact_identity.role = hand_state->role;
	vr_input_pending_contact_identity.profile = hand_state->profile;
	vr_input_pending_contact_identity.device_hand = device->hand;
	vr_input_pending_contact_identity.skin = skin;
	vr_input_pending_contact_identity.geometry = geometry;
	vr_input_pending_contact_identity.reset_generation =
		vr_input_reset_generation;
	strncpy (vr_input_pending_contact_identity.model_name, model->name,
		sizeof (vr_input_pending_contact_identity.model_name) - 1);
	vr_input_pending_contact_identity.model_name[
		sizeof (vr_input_pending_contact_identity.model_name) - 1] = '\0';
	memcpy (vr_input_pending_contact_identity.serial, device->serial,
		sizeof (vr_input_pending_contact_identity.serial));
	return true;
}

static qboolean VR_InputPendingContactAccepted (const usercmd_t *pending,
	const vrxr_frame_t *frame, qboolean akimbo_accepted)
{
	const int hand = vr_input_pending_contact_identity.hand;
	const int modelindex = cl.stats[STAT_WEAPON];
	const unsigned int hand_flag = hand == 0 ?
		VR_WEAPON_CONTACT_LEFT_VALID : VR_WEAPON_CONTACT_RIGHT_VALID;
	const unsigned int contact_flags = pending ? pending->vr_contact.flags &
		~VR_WEAPON_CONTACT_HEAD_PRESENT : 0;
	const qboolean bilateral_immersive = contact_flags ==
		(VR_WEAPON_CONTACT_LEFT_VALID | VR_WEAPON_CONTACT_RIGHT_VALID |
		 VR_WEAPON_CONTACT_IMMERSIVE_MELEE);
	const qboolean immersive =
		(contact_flags & VR_WEAPON_CONTACT_IMMERSIVE_MELEE) != 0;
	const qboolean hrot = immersive && !bilateral_immersive && VR_InputHrotOffered ();
	vrxr_device_t controller;
	const vrxr_device_t *device;
	qmodel_t *model;
	qmodel_t *selected_axe;
	aliashdr_t *selected_geometry;
	stockaxe_edge_t selected_edge;
	int selected_axe_index, selected_skin;

	if ((immersive && !hrot && !VR_InputPhysicalMeleeAllowed () &&
		!VR_InputBonkPhysicalAllowed ()) ||
		!pending || !frame || !frame->sample_id ||
		(immersive && frame->reference_changed) ||
		VR_WeaponMenu_IsOpenVR () || VR_WeaponCalibrationAdjustActive () ||
		vr_input_pending_contact_identity.sample_id != frame->sample_id ||
		vr_input_pending_contact_identity.reset_generation !=
			vr_input_reset_generation ||
		vr_input_pending_contact_identity.modelindex != modelindex ||
		modelindex < 1 || modelindex >= MAX_MODELS ||
		!VR_InputMotionContextAccepted (frame) || CL_AngleLocked () ||
		!V_TrackedSessionActive () || !pending->vr_active ||
		!pending->vr_handpos_relative || hand < 0 || hand > 1 ||
		!VR_InputContactIsValid (&pending->vr_contact) ||
		pending->vr_contact.modelindex != modelindex ||
		pending->vr_contact.weapon !=
			(float)cl.stats[STAT_ACTIVEWEAPON] ||
		vr_input_pending_contact_identity.weapon !=
			cl.stats[STAT_ACTIVEWEAPON] ||
		vr_input_pending_contact_identity.role !=
			vr_input_hands[hand].role ||
		vr_input_pending_contact_identity.profile !=
			vr_input_hands[hand].profile ||
		!VR_InputHandAccepted (frame, hand) ||
		!frame->focused || !frame->should_render ||
		!frame->devices[0].valid || !frame->devices[0].tracked ||
		!frame->devices[hand + 1].valid ||
		!frame->devices[hand + 1].tracked ||
		frame->devices[hand + 1].kind != VRXR_DEVICE_HAND ||
		frame->devices[hand + 1].hand != hand ||
		(contact_flags != hand_flag && contact_flags !=
		(hand_flag | VR_WEAPON_CONTACT_IMMERSIVE_MELEE) &&
		!bilateral_immersive))
		return false;

	model = cl.model_precache[modelindex];
	if (!VR_LocomotionControllerDevice (frame, hand, &controller))
		return false;
	device = &controller;
	if (!model || model != vr_input_pending_contact_identity.model ||
		strcmp (model->name, vr_input_pending_contact_identity.model_name) ||
		device->hand != vr_input_pending_contact_identity.device_hand ||
		device->hand != hand ||
		memcmp (device->serial, vr_input_pending_contact_identity.serial,
			sizeof (device->serial)) != 0)
		return false;

	if (bilateral_immersive)
	{
		const mod_akimbo_pair_recipe_t *recipe =
			Mod_GetAkimboPairRecipe (model->name);
		return akimbo_accepted && pending->vr_akimbo_active &&
			pending->vr_akimbo_berserk &&
			VR_InputAkimboMeleeAuthorized (recipe, model) &&
			VR_InputControllerAim () && cl.stats[STAT_HEALTH] > 0 &&
			vr_input_pending_akimbo_identity.valid &&
			vr_input_pending_akimbo_identity.sample_id == frame->sample_id &&
			vr_input_pending_akimbo_identity.reset_generation ==
				vr_input_reset_generation &&
			vr_input_pending_akimbo_identity.model == model &&
			vr_input_pending_akimbo_identity.recipe == recipe &&
			vr_input_pending_akimbo_identity.modelindex == modelindex &&
			vr_input_pending_akimbo_identity.weapon ==
				cl.stats[STAT_ACTIVEWEAPON] &&
			V_AkimboPairReady () && VR_InputAkimboHandDevicesAccepted (frame) &&
			frame->devices[0].kind == VRXR_DEVICE_HEAD &&
			frame->devices[0].hand == -1 &&
			model->extradata[PV_QUAKE1] ==
				(byte *)vr_input_pending_contact_identity.geometry &&
			vr_input_pending_contact_identity.skin == cl.viewent.skinnum;
	}

	if (immersive)
	{
		if (cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_QBJ3 ||
			cl.vr_weapon_contact_profile == VR_WEAPON_CONTACT_PROFILE_ENYO ||
			VR_InputBonkOffered ())
		{
			vec3_t base, tip, delta;
			return (!VR_InputBonkOffered () ||
				(pending->vr_contact.flags & VR_WEAPON_CONTACT_HEAD_PRESENT)) &&
				VR_InputHeldMeleeAuthorized () &&
				VR_InputControllerAim () && cl.stats[STAT_HEALTH] > 0 &&
				hand == VR_InputDominantPhysicalHand () &&
				frame->devices[0].kind == VRXR_DEVICE_HEAD &&
				frame->devices[0].hand == -1 &&
				VR_InputSelectedHeldMelee (&selected_axe_index,
					&selected_axe, &selected_skin, &selected_geometry) &&
				selected_axe_index == modelindex && selected_axe == model &&
				selected_skin == vr_input_pending_contact_identity.skin &&
				selected_geometry ==
					vr_input_pending_contact_identity.geometry &&
				V_HeldMeleeEdgeOffsets (base, tip, delta);
		}
		return VR_InputMeleeAuthorized () && VR_InputControllerAim () &&
			cl.stats[STAT_HEALTH] > 0 &&
			hand == VR_InputDominantPhysicalHand () &&
			frame->devices[0].kind == VRXR_DEVICE_HEAD &&
			frame->devices[0].hand == -1 &&
			VR_InputSelectedStockAxe (&selected_axe_index, &selected_axe,
				&selected_skin, &selected_geometry, &selected_edge) &&
			selected_axe_index == modelindex && selected_axe == model &&
			selected_skin == vr_input_pending_contact_identity.skin &&
			selected_geometry == vr_input_pending_contact_identity.geometry;
	}

	return VR_WeaponCollisionAuthorized () &&
		VR_WeaponCalibrationStockRangedViewmodel (model->name);
}

static qboolean VR_InputVRIKMatrixFinite (const float matrix[3][4])
{
	for (int row = 0; row < 3; ++row)
		for (int column = 0; column < 4; ++column)
			if (!isfinite (matrix[row][column]))
				return false;
	return true;
}

static void VR_InputVRIKRotMatFromAngles (const vec3_t angles, float matrix[3][3])
{
	vec3_t mutable_angles;

	VectorCopy (angles, mutable_angles);
	AngleVectors (mutable_angles, matrix[0], matrix[1], matrix[2]);
	/* Match the donor matrix convention: zero angles produce identity. */
	for (int axis = 0; axis < 3; ++axis)
		matrix[1][axis] = -matrix[1][axis];
}

static qboolean VR_InputVRIKAnglesFromRotMat (float matrix[3][3], vec3_t angles)
{
	vec3_t unrolled_angles;
	float unrolled_matrix[3][3];

	for (int row = 0; row < 3; ++row)
		for (int column = 0; column < 3; ++column)
			if (!isfinite (matrix[row][column]))
				return false;
	angles[YAW] = (float)(-atan2 (matrix[0][0], matrix[0][1]) / M_PI_DIV_180 + 90.0);
	angles[PITCH] = (float)(atan2 (sqrt (matrix[0][0] * matrix[0][0] +
		matrix[0][1] * matrix[0][1]), matrix[0][2]) / M_PI_DIV_180 - 90.0);
	angles[ROLL] = 0.0f;
	VectorCopy (angles, unrolled_angles);
	VR_InputVRIKRotMatFromAngles (unrolled_angles, unrolled_matrix);
	angles[ROLL] = (float)(-atan2 (DotProduct (unrolled_matrix[1], matrix[1]),
		DotProduct (unrolled_matrix[2], matrix[1])) / M_PI_DIV_180 + 90.0);
	return isfinite (angles[PITCH]) && isfinite (angles[YAW]) && isfinite (angles[ROLL]);
}

static qboolean VR_InputVRIKRootLocalAngles (const vec3_t world_angles,
	float body_yaw, vec3_t out)
{
	float world_matrix[3][3], inverse_body_yaw[3][3], local_matrix[3][3];
	vec3_t inverse_angles = {0.0f, -body_yaw, 0.0f}, angles;

	VR_InputVRIKRotMatFromAngles (world_angles, world_matrix);
	VR_InputVRIKRotMatFromAngles (inverse_angles, inverse_body_yaw);
	R_ConcatRotations (world_matrix, inverse_body_yaw, local_matrix);
	if (!VR_InputVRIKAnglesFromRotMat (local_matrix, angles))
		return false;
	for (int axis = 0; axis < 3; ++axis)
	{
		while (angles[axis] > 180.0f)
			angles[axis] -= 360.0f;
		while (angles[axis] < -180.0f)
			angles[axis] += 360.0f;
	}
	VectorCopy (angles, out);
	return true;
}

static qboolean VR_InputFBTMatrixQuaternion (const float matrix[3][4],
	double quaternion[4])
{
	double trace, scale;

	if (!matrix || !quaternion || !VR_InputFBTMatrixFinite (matrix))
		return false;
	trace = (double)matrix[0][0] + matrix[1][1] + matrix[2][2];
	if (trace > 0.0)
	{
		scale = sqrt (trace + 1.0) * 2.0;
		if (!isfinite (scale) || scale <= 0.0001) return false;
		quaternion[0] = 0.25 * scale;
		quaternion[1] = (matrix[2][1] - matrix[1][2]) / scale;
		quaternion[2] = (matrix[0][2] - matrix[2][0]) / scale;
		quaternion[3] = (matrix[1][0] - matrix[0][1]) / scale;
	}
	else if (matrix[0][0] > matrix[1][1] && matrix[0][0] > matrix[2][2])
	{
		scale = sqrt (1.0 + matrix[0][0] - matrix[1][1] - matrix[2][2]) * 2.0;
		if (!isfinite (scale) || scale <= 0.0001) return false;
		quaternion[0] = (matrix[2][1] - matrix[1][2]) / scale;
		quaternion[1] = 0.25 * scale;
		quaternion[2] = (matrix[0][1] + matrix[1][0]) / scale;
		quaternion[3] = (matrix[0][2] + matrix[2][0]) / scale;
	}
	else if (matrix[1][1] > matrix[2][2])
	{
		scale = sqrt (1.0 + matrix[1][1] - matrix[0][0] - matrix[2][2]) * 2.0;
		if (!isfinite (scale) || scale <= 0.0001) return false;
		quaternion[0] = (matrix[0][2] - matrix[2][0]) / scale;
		quaternion[1] = (matrix[0][1] + matrix[1][0]) / scale;
		quaternion[2] = 0.25 * scale;
		quaternion[3] = (matrix[1][2] + matrix[2][1]) / scale;
	}
	else
	{
		scale = sqrt (1.0 + matrix[2][2] - matrix[0][0] - matrix[1][1]) * 2.0;
		if (!isfinite (scale) || scale <= 0.0001) return false;
		quaternion[0] = (matrix[1][0] - matrix[0][1]) / scale;
		quaternion[1] = (matrix[0][2] + matrix[2][0]) / scale;
		quaternion[2] = (matrix[1][2] + matrix[2][1]) / scale;
		quaternion[3] = 0.25 * scale;
	}
	scale = sqrt (quaternion[0] * quaternion[0] + quaternion[1] * quaternion[1] +
		quaternion[2] * quaternion[2] + quaternion[3] * quaternion[3]);
	if (!isfinite (scale) || scale <= 0.0001)
		return false;
	for (int component = 0; component < 4; ++component)
	{
		quaternion[component] /= scale;
		if (!isfinite (quaternion[component]))
			return false;
	}
	return true;
}

static void VR_InputFBTQuaternionMatrix (const double quaternion[4],
	float matrix[3][4])
{
	const double w = quaternion[0], x = quaternion[1];
	const double y = quaternion[2], z = quaternion[3];
	matrix[0][0] = (float)(1.0 - 2.0 * (y * y + z * z));
	matrix[0][1] = (float)(2.0 * (x * y - w * z));
	matrix[0][2] = (float)(2.0 * (x * z + w * y));
	matrix[1][0] = (float)(2.0 * (x * y + w * z));
	matrix[1][1] = (float)(1.0 - 2.0 * (x * x + z * z));
	matrix[1][2] = (float)(2.0 * (y * z - w * x));
	matrix[2][0] = (float)(2.0 * (x * z - w * y));
	matrix[2][1] = (float)(2.0 * (y * z + w * x));
	matrix[2][2] = (float)(1.0 - 2.0 * (x * x + y * y));
	for (int row = 0; row < 3; ++row)
		matrix[row][3] = 0.0f;
}

/* Reuse the inherited visual's local-axis endpoints and physical lengths.
 * These are the normalized transforms already used by calibration, not a
 * second orientation estimate from the tracker index or role. */
static qboolean VR_InputFBTVisualAxisEndpoints (
	const vr_fbt_profile_transform_t *transform, float length,
	vec3_t endpoints[3])
{
	float matrix[3][4];
	for (int component = 0; component < 4; ++component)
		if (!isfinite (transform->orientation[component]))
			return false;
	VR_InputFBTQuaternionMatrix (transform->orientation, matrix);
	for (int axis = 0; axis < 3; ++axis)
		for (int component = 0; component < 3; ++component)
		{
			endpoints[axis][component] = (float)(transform->position[component] +
				length * matrix[component][axis]);
			if (!isfinite (endpoints[axis][component]))
				return false;
		}
	return true;
}

static uint64_t VR_InputFBTSerialIdentity (const char *serial)
{
	uint64_t hash = UINT64_C (1469598103934665603);
	const unsigned char *cursor = (const unsigned char *)serial;
	if (!VR_FBT_SerialIsSafe (serial))
		return 0;
	while (*cursor)
	{
		hash ^= *cursor++;
		hash *= UINT64_C (1099511628211);
	}
	return hash ? hash : 1;
}

static qboolean VR_InputFBTRawTransform (const vr_fbt_role_status_t *status,
	vr_fbt_profile_transform_t *transform)
{
	double quaternion[4];
	if (!status || !transform || !status->connected || !status->pose_valid ||
		status->state != VR_FBT_STATE_TRACKING ||
		status->tracking_result != VR_FBT_TRACKING_RESULT_RUNNING_OK ||
		status->identity_kind != VR_FBT_IDENTITY_SERIAL ||
		!VR_FBT_SerialIsSafe (status->serial) ||
		!VR_InputFBTMatrixQuaternion (status->device_to_absolute_tracking,
			quaternion))
		return false;
	transform->position[0] = status->device_to_absolute_tracking[0][3];
	transform->position[1] = status->device_to_absolute_tracking[1][3];
	transform->position[2] = status->device_to_absolute_tracking[2][3];
	for (int component = 0; component < 4; ++component)
		transform->orientation[component] = quaternion[component];
	return isfinite (transform->position[0]) && isfinite (transform->position[1]) &&
		isfinite (transform->position[2]);
}

static qboolean VR_InputFBTProjectionInput (const vrxr_frame_t *frame,
	entity_t **player_out, r_vrik_calibration_projection_input_t *input)
{
	const vrxr_device_t *head;
	entity_t *player;
	vec3_t cross;
	float forward_length;
	if (!frame || !player_out || !input || !frame->should_render ||
		!frame->focused || !frame->floor_referenced || !cl.entities ||
		cl.viewentity <= 0 || cl.viewentity >= cl.num_entities ||
	cls.state != ca_connected || cls.signon != SIGNONS)
		return false;
	head = &frame->devices[0];
	player = &cl.entities[cl.viewentity];
	if (!head->valid || !head->tracked || head->kind != VRXR_DEVICE_HEAD ||
		head->hand != -1 || !VR_InputFBTMatrixFinite (head->matrix) ||
		!player->model)
		return false;
	memset (input, 0, sizeof (*input));
	for (int axis = 0; axis < 3; ++axis)
		input->hmd_position[axis] = head->matrix[axis][3];
	input->forward[0] = -head->matrix[0][2];
	input->forward[1] = 0.0f;
	input->forward[2] = -head->matrix[2][2];
	forward_length = VectorNormalize (input->forward);
	if (!isfinite (forward_length) || forward_length < 0.01f)
		return false;
	input->up[0] = 0.0f; input->up[1] = 1.0f; input->up[2] = 0.0f;
	CrossProduct (input->forward, input->up, cross);
	if (!VectorNormalize (cross))
		return false;
	VectorCopy (cross, input->right);
	input->floor_height = 0.0f;
	*player_out = player;
	return true;
}

static qboolean VR_InputFBTProjectReference (const vrxr_frame_t *frame,
	entity_t **player, r_vrik_calibration_projection_input_t *input,
	r_vrik_calibration_projection_t *projection)
{
	return projection && VR_InputFBTProjectionInput (frame, player, input) &&
		R_VRIKProjectCalibrationReference ((*player)->model, input, projection);
}

static qboolean VR_InputFBTCalibrationBindingsReady (
	char serials[VR_FBT_ROLE_COUNT][VR_FBT_SERIAL_MAX], unsigned int *role_mask)
{
	unsigned int mask = 0;
	if (!serials || !role_mask)
		return false;
	memset (serials, 0, sizeof (char) * VR_FBT_ROLE_COUNT * VR_FBT_SERIAL_MAX);
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
	{
		vr_fbt_role_status_t status;
		if (!VR_FBT_GetRoleStatus (&vr_input_fbt_manager,
			(vr_fbt_role_t)role, &status))
			return false;
		if (status.identity_kind != VR_FBT_IDENTITY_SERIAL ||
			status.state != VR_FBT_STATE_TRACKING || !status.connected ||
			!status.pose_valid ||
			status.tracking_result != VR_FBT_TRACKING_RESULT_RUNNING_OK)
			continue;
		if (!VR_FBT_SerialIsSafe (status.serial))
			return false;
		memcpy (serials[role], status.serial, sizeof (serials[role]));
		mask |= VR_FBT_PROFILE_ROLE_BIT (role);
	}
	*role_mask = mask;
	return mask != 0;
}

static qboolean VR_InputFBTCalibrateBegin (const char *name,
	qboolean menu_generated_name)
{
	char serials[VR_FBT_ROLE_COUNT][VR_FBT_SERIAL_MAX];
	const char *expected[VR_FBT_ROLE_COUNT];
	unsigned int role_mask;
	vr_fbt_profile_capture_t capture;
	r_vrik_calibration_projection_input_t projection_input;
	r_vrik_calibration_projection_t projection;
	entity_t *player;
	const vrxr_frame_t *frame = GL_OpenXRFrame ();

	if (!VR_FBT_StorageNameIsSafe (name))
	{
		Con_Printf ("FBT: calibration profile name is invalid\n");
		return false;
	}
	if (!vr_fbt_enabled.value)
	{
		Con_Printf ("FBT: enable full body tracking before calibration\n");
		return false;
	}
	if (!VR_InputFBTCalibrationBindingsReady (serials, &role_mask))
	{
		Con_Printf ("FBT: assign at least one tracking safe-serial role before calibration\n");
		return false;
	}
	if (!VR_InputFBTProjectReference (frame, &player, &projection_input,
		&projection))
	{
		Con_Printf ("FBT: verified Ranger floor-reference projection is unavailable; capture not started\n");
		return false;
	}
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
		expected[role] = serials[role];
	if (!VR_FBT_ProfileCaptureBegin (&capture, role_mask, expected))
	{
		Con_Printf ("FBT: calibration setup failed; current profile kept\n");
		return false;
	}
	vr_input_fbt_capture = capture;
	memset (&vr_input_fbt_visual_raw_snapshot, 0,
		sizeof (vr_input_fbt_visual_raw_snapshot));
	q_strlcpy (vr_input_fbt_calibration_name, name,
		sizeof (vr_input_fbt_calibration_name));
	vr_input_fbt_menu_calibration_name = menu_generated_name;
	vr_input_fbt_preview_valid = false;
	vr_input_fbt_calibration_state = VR_INPUT_FBT_CALIBRATION_READY;
	vr_input_fbt_capture_last_sample_id = frame->sample_id;
	Con_Printf ("FBT: calibration ready for %s; stand neutral, then use vr_fbt_calibrate_capture\n",
		vr_input_fbt_calibration_name);
	return true;
}

static void VR_InputFBTCalibrateBegin_f (void)
{
	if (Cmd_Argc () != 2 || !VR_FBT_StorageNameIsSafe (Cmd_Argv (1)))
	{
		Con_Printf ("usage: vr_fbt_calibrate_begin <[A-Za-z0-9_-]{1,32}>\n");
		return;
	}
	VR_InputFBTCalibrateBegin (Cmd_Argv (1), false);
}

qboolean VR_InputFBTBeginMenuCalibration (void)
{
	char name[VR_FBT_PROFILE_NAME_MAX];
	vr_fbt_profile_t existing;
	vr_fbt_profile_error_t profile_error;
	vr_fbt_storage_error_t storage_error;
	if (!vr_input_fbt_initialized)
		return false;
	if (vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_IDLE)
	{
		Con_Printf ("FBT: accept or cancel the current calibration first\n");
		return false;
	}
	for (unsigned int suffix = 1; suffix <= 999; ++suffix)
	{
		q_snprintf (name, sizeof (name), "menu_fbt_%u", suffix);
		if (VR_FBT_StorageLoadProfile (name, &existing, &profile_error,
			&storage_error))
			continue;
		if (storage_error == VR_FBT_STORAGE_ERR_NOT_FOUND)
			return VR_InputFBTCalibrateBegin (name, true);
		/* A malformed file still occupies its name; skip it instead of
		 * allowing accept to replace user data. Other storage failures are
		 * ambiguous, so stop without beginning a calibration. */
		if (storage_error != VR_FBT_STORAGE_ERR_FORMAT)
		{
			Con_Printf ("FBT: could not choose a new calibration profile name (%d)\n",
				(int)storage_error);
			return false;
		}
	}
	Con_Printf ("FBT: no unused menu calibration profile name is available\n");
	return false;
}

static void VR_InputFBTCalibrateCapture_f (void)
{
	if (Cmd_Argc () != 1)
	{
		Con_Printf ("usage: vr_fbt_calibrate_capture\n");
		return;
	}
	if (vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_READY)
	{
		Con_Printf ("FBT: begin calibration first\n");
		return;
	}
	vr_input_fbt_calibration_state = VR_INPUT_FBT_CALIBRATION_CAPTURING;
	if (GL_OpenXRFrame ())
		vr_input_fbt_capture_last_sample_id = GL_OpenXRFrame ()->sample_id;
	Con_Printf ("FBT: capturing one second of neutral tracker poses\n");
}

static void VR_InputFBTCaptureSnapshot (const vrxr_frame_t *frame)
{
	vr_fbt_profile_capture_sample_t samples[VR_FBT_ROLE_COUNT];
	r_vrik_calibration_projection_input_t projection_input;
	r_vrik_calibration_projection_t projection;
	entity_t *player;
	vr_fbt_profile_capture_metadata_t metadata;
	vr_fbt_profile_error_t profile_error;
	if (vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_CAPTURING ||
		!frame || !frame->sample_id || frame->sample_id == vr_input_fbt_capture_last_sample_id ||
		frame->sample_id != vr_input_fbt_last_seen_sample_id)
		return;
	if (!VR_InputFBTProjectReference (frame, &player, &projection_input,
		&projection))
	{
		VR_InputFBTCancelCalibration ();
		Con_Printf ("FBT: verified Ranger floor-reference was lost; calibration cancelled\n");
		return;
	}
	vr_input_fbt_capture_last_sample_id = frame->sample_id;
	memset (samples, 0, sizeof (samples));
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
	{
		vr_fbt_role_status_t status;
		vr_fbt_profile_capture_sample_t *sample = &samples[role];
		if (!(vr_input_fbt_capture.required_role_mask & VR_FBT_PROFILE_ROLE_BIT (role)))
			continue;
		sample->present = 1;
		if (!VR_FBT_GetRoleStatus (&vr_input_fbt_manager,
			(vr_fbt_role_t)role, &status))
			continue;
		sample->connected = status.connected;
		sample->pose_valid = VR_InputFBTRawTransform (&status,
			&sample->raw_tracker_transform);
		if (status.identity_kind == VR_FBT_IDENTITY_SERIAL &&
			VR_FBT_SerialIsSafe (status.serial))
			memcpy (sample->serial, status.serial, sizeof (sample->serial));
		for (int axis = 0; axis < 3; ++axis)
		{
			sample->reference_target_transform.position[axis] =
				projection.position[role][axis];
			sample->linear_velocity_metres_per_second[axis] =
				isfinite (status.velocity[axis]) ? status.velocity[axis] : 0.0;
			sample->angular_velocity_radians_per_second[axis] =
				isfinite (status.angular_velocity[axis]) ? status.angular_velocity[axis] : 0.0;
		}
		for (int component = 0; component < 4; ++component)
			sample->reference_target_transform.orientation[component] =
				projection.orientation_wxyz[role][component];
	}
	if (!VR_FBT_ProfileCaptureAddSnapshot (&vr_input_fbt_capture,
		vr_input_fbt_snapshot_id, vr_input_fbt_snapshot_time, samples))
		return;
	if (!vr_input_fbt_capture.started ||
		vr_input_fbt_snapshot_time - vr_input_fbt_capture.first_snapshot_time < 1.0)
		return;
	memset (&metadata, 0, sizeof (metadata));
	q_strlcpy (metadata.name, vr_input_fbt_calibration_name, sizeof (metadata.name));
	VR_InputFBTCopySafeSerial (metadata.hmd_serial, frame->devices[0].serial);
	metadata.hmd_height_metres = projection_input.hmd_position[1] -
		projection_input.floor_height;
	metadata.floor_height_metres = projection_input.floor_height;
	for (int axis = 0; axis < 3; ++axis)
		metadata.body_forward[axis] = projection_input.forward[axis];
	if (!VR_FBT_ProfileCaptureFinalize (&vr_input_fbt_capture, &metadata,
		&vr_input_fbt_preview_profile, &profile_error))
	{
		VR_InputFBTCancelCalibration ();
		Con_Printf ("FBT: neutral capture was unstable or incomplete; current profile kept (%d)\n",
			(int)profile_error);
		return;
	}
	vr_input_fbt_preview_valid = true;
	vr_input_fbt_calibration_state = VR_INPUT_FBT_CALIBRATION_PREVIEW;
	Con_Printf ("FBT: calibration preview ready; use vr_fbt_calibrate_accept to save\n");
}

static void VR_InputFBTCalibrateAccept_f (void)
{
	vr_fbt_profile_t preview;
	vr_fbt_profile_t existing;
	vr_fbt_storage_error_t storage_error = VR_FBT_STORAGE_OK;
	vr_fbt_profile_error_t profile_error = VR_FBT_PROFILE_OK;
	qboolean not_durable, profile_visible;
	if (Cmd_Argc () != 1)
	{
		Con_Printf ("usage: vr_fbt_calibrate_accept\n");
		return;
	}
	if (vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_PREVIEW ||
		!vr_input_fbt_preview_valid)
	{
		Con_Printf ("FBT: no completed calibration preview to accept\n");
		return;
	}
	if (vr_input_fbt_menu_calibration_name)
	{
		if (VR_FBT_StorageLoadProfile (vr_input_fbt_calibration_name, &existing,
			&profile_error, &storage_error) ||
			storage_error != VR_FBT_STORAGE_ERR_NOT_FOUND)
		{
			Con_Printf ("FBT: generated calibration name is no longer unused; current profile kept\n");
			return;
		}
	}
	preview = vr_input_fbt_preview_profile;
	if (!VR_InputFBTSaveAndSelectProfile (&preview, &profile_error,
		&storage_error, &not_durable, &profile_visible))
	{
		Con_Printf ("FBT: accepted calibration was not selected (%d); current profile kept%s\n",
			(int)storage_error, profile_visible ? "; saved file remains visible" : "");
		return;
	}
	if (not_durable)
		Con_Warning ("FBT: accepted calibration is visible but not crash-durable\n");
	Con_Printf ("FBT: accepted and saved calibration %s\n",
		vr_input_fbt_profile.name);
}

static void VR_InputFBTCalibrateCancel_f (void)
{
	if (Cmd_Argc () != 1)
	{
		Con_Printf ("usage: vr_fbt_calibrate_cancel\n");
		return;
	}
	if (vr_input_fbt_calibration_state == VR_INPUT_FBT_CALIBRATION_IDLE)
	{
		Con_Printf ("FBT: no calibration is in progress\n");
		return;
	}
	VR_InputFBTCancelCalibration ();
	Con_Printf ("FBT: calibration cancelled; current profile kept\n");
}

static qboolean VR_InputFBTMapPointToRoot (const vrxr_frame_t *frame,
	const vec3_t point, float presentation_yaw, float body_yaw,
	float units_per_metre, float head_eye_height, vec3_t root_position)
{
	const vrxr_device_t *head;
	vec3_t head_position, head_body_offset, mapped;
	float radians, cosine, sine;
	if (!frame || !point || !root_position || !isfinite (presentation_yaw) ||
		!isfinite (body_yaw) || !isfinite (units_per_metre) ||
		units_per_metre <= 0.0f || !isfinite (head_eye_height))
		return false;
	head = &frame->devices[0];
	if (!head->valid || !head->tracked || !VR_InputFBTMatrixFinite (head->matrix))
		return false;
	for (int axis = 0; axis < 3; ++axis)
	{
		head_position[axis] = head->matrix[axis][3];
		if (!isfinite (point[axis]))
			return false;
	}
	if (!VR_LocomotionHandBodyOffset (head_position, point, presentation_yaw,
		units_per_metre, head_eye_height, mapped) ||
		!R_TrackedHeadBodyOffset (head_body_offset))
		return false;
	mapped[0] += head_body_offset[0];
	mapped[1] += head_body_offset[1];
	radians = body_yaw * M_PI_DIV_180;
	cosine = cosf (radians);
	sine = sinf (radians);
	root_position[0] = mapped[0] * cosine + mapped[1] * sine;
	root_position[1] = -mapped[0] * sine + mapped[1] * cosine;
	root_position[2] = mapped[2];
	return VR_InputWireVec (root_position);
}

/* Map a direction or velocity through the same OpenXR-to-Quake basis used by
 * VR_LocomotionHandBodyOffset, then from world yaw into the sender root. */
static qboolean VR_InputFBTMapTrackingVector (const vec3_t tracking,
	float presentation_yaw, float body_yaw, vec3_t root)
{
	vec3_t angles = {0.0f, presentation_yaw, 0.0f};
	vec3_t forward, right, up, world;
	float radians, cosine, sine;
	if (!tracking || !root || !VR_InputFBTVectorFinite (tracking) ||
		!isfinite (presentation_yaw) || !isfinite (body_yaw))
		return false;
	AngleVectors (angles, forward, right, up);
	world[0] = right[0] * tracking[0] + up[0] * tracking[1] - forward[0] * tracking[2];
	world[1] = right[1] * tracking[0] + up[1] * tracking[1] - forward[1] * tracking[2];
	world[2] = right[2] * tracking[0] + up[2] * tracking[1] - forward[2] * tracking[2];
	radians = body_yaw * M_PI_DIV_180;
	cosine = cosf (radians);
	sine = sinf (radians);
	root[0] = world[0] * cosine + world[1] * sine;
	root[1] = -world[0] * sine + world[1] * cosine;
	root[2] = world[2];
	return VR_InputFBTVectorFinite (root);
}

/* Called only by VR_InputCommands on the input/main owner, after reconciling
 * this completed XR sample. The render setup task consumes these detached raw
 * positions and axis endpoints; it never reads the mutable tracker manager. */
static void VR_InputFBTPrepareCalibrationVisualSnapshot (const vrxr_frame_t *frame)
{
	const unsigned int valid_role_mask = (1u << VR_FBT_ROLE_COUNT) - 1u;
	const char (*expected_serials)[VR_FBT_SERIAL_MAX] = NULL;
	unsigned int role_mask = 0;
	memset (&vr_input_fbt_visual_raw_snapshot, 0,
		sizeof (vr_input_fbt_visual_raw_snapshot));
	if (!vr_fbt_enabled.value || !frame || !frame->sample_id ||
		!frame->should_render || !frame->focused || !frame->floor_referenced ||
		frame->reference_changed ||
		(vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_READY &&
		 vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_CAPTURING &&
		 vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_PREVIEW))
		return;
	if (vr_input_fbt_calibration_state == VR_INPUT_FBT_CALIBRATION_PREVIEW)
	{
		if (!vr_input_fbt_preview_valid)
			return;
		for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
			if (vr_input_fbt_preview_profile.roles[role].present)
				role_mask |= VR_FBT_PROFILE_ROLE_BIT (role);
	}
	else
	{
		role_mask = vr_input_fbt_capture.required_role_mask;
		expected_serials = vr_input_fbt_capture.expected_serials;
	}
	if (!role_mask || (role_mask & ~valid_role_mask))
		return;
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
	{
		vr_fbt_role_status_t status;
		vr_fbt_profile_transform_t raw;
		const char *expected;
		if (!(role_mask & VR_FBT_PROFILE_ROLE_BIT (role)))
			continue;
		expected = vr_input_fbt_calibration_state == VR_INPUT_FBT_CALIBRATION_PREVIEW ?
			vr_input_fbt_preview_profile.roles[role].serial : expected_serials[role];
		if (!VR_FBT_SerialIsSafe (expected) ||
			!VR_FBT_GetRoleStatus (&vr_input_fbt_manager,
				(vr_fbt_role_t)role, &status) ||
			status.identity_kind != VR_FBT_IDENTITY_SERIAL ||
			strcmp (status.serial, expected) ||
			!VR_InputFBTRawTransform (&status, &raw) ||
			!VR_InputFBTVisualAxisEndpoints (&raw, 0.10f,
				vr_input_fbt_visual_raw_snapshot.tracker_axis_tracking[role]))
		{
			memset (&vr_input_fbt_visual_raw_snapshot, 0,
				sizeof (vr_input_fbt_visual_raw_snapshot));
			return;
		}
		for (int axis = 0; axis < 3; ++axis)
		{
			vr_input_fbt_visual_raw_snapshot.tracker_tracking[role][axis] =
				(float)raw.position[axis];
			if (!isfinite (vr_input_fbt_visual_raw_snapshot.tracker_tracking[role][axis]))
			{
				memset (&vr_input_fbt_visual_raw_snapshot, 0,
					sizeof (vr_input_fbt_visual_raw_snapshot));
				return;
			}
		}
	}
	vr_input_fbt_visual_raw_snapshot.role_mask = role_mask;
	vr_input_fbt_visual_raw_snapshot.sample_id = frame->sample_id;
}

qboolean VR_InputFBTCalibrationVisualSnapshot (const vrxr_frame_t *frame,
	vr_input_fbt_visual_snapshot_t *snapshot)
{
	vr_input_fbt_visual_snapshot_t prepared;
	r_vrik_calibration_projection_input_t projection_input;
	r_vrik_calibration_projection_t projection;
	const unsigned int valid_role_mask = (1u << VR_FBT_ROLE_COUNT) - 1u;
	float body_yaw, presentation_yaw, base_viewheight, head_eye_height;
	float units_per_metre;
	uint64_t expected_sample_id;
	entity_t *player;
	vec3_t point, root;
	if (!snapshot)
		return false;
	memset (snapshot, 0, sizeof (*snapshot));
	if (!vr_fbt_enabled.value || !frame || !frame->should_render ||
		!frame->focused || !frame->floor_referenced || frame->reference_changed ||
		(vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_READY &&
		 vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_CAPTURING &&
		 vr_input_fbt_calibration_state != VR_INPUT_FBT_CALIBRATION_PREVIEW) ||
		!vr_input_fbt_visual_raw_snapshot.role_mask ||
		!vr_input_fbt_visual_raw_snapshot.sample_id ||
		(vr_input_fbt_visual_raw_snapshot.role_mask & ~valid_role_mask))
		return false;
	expected_sample_id = vr_input_fbt_visual_raw_snapshot.sample_id + 1;
	if (!expected_sample_id)
		++expected_sample_id;
	if (frame->sample_id != expected_sample_id)
		return false;
	memset (&prepared, 0, sizeof (prepared));
	if (!VR_InputFBTProjectReference (frame, &player, &projection_input,
		&projection) ||
		!V_TrackedPlayerBase (&base_viewheight) ||
		!V_TrackedPresentationYaw (&presentation_yaw) ||
		!R_TrackedHeadEyeHeight (base_viewheight, &head_eye_height))
		return false;
	body_yaw = player->angles[YAW];
	if (!isfinite (body_yaw))
		body_yaw = cl.viewangles[YAW];
	units_per_metre = V_VRUnitsPerMetre ();
	for (int axis = 0; axis < 3; ++axis)
		point[axis] = frame->devices[0].matrix[axis][3];
	if (!isfinite (body_yaw) || !isfinite (presentation_yaw) ||
		!isfinite (units_per_metre) || units_per_metre <= 0.0f ||
		!VR_InputFBTMapPointToRoot (frame, point, presentation_yaw, body_yaw,
			units_per_metre, head_eye_height, root))
		return false;
	for (int axis = 0; axis < 3; ++axis)
	{
		prepared.head_root_metres[axis] = root[axis] / units_per_metre;
		if (!isfinite (prepared.head_root_metres[axis]) ||
			fabsf (prepared.head_root_metres[axis]) > VR_INPUT_WIRE_MAX)
			return false;
	}
	prepared.body_yaw_degrees = body_yaw;
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
	{
		vr_fbt_profile_transform_t target;
		vec3_t target_axis_tracking[3];
		if (!(vr_input_fbt_visual_raw_snapshot.role_mask &
			VR_FBT_PROFILE_ROLE_BIT (role)))
			continue;
		VectorCopy (vr_input_fbt_visual_raw_snapshot.tracker_tracking[role], point);
		if (!VR_InputFBTMapPointToRoot (frame, point, presentation_yaw,
			body_yaw, units_per_metre, head_eye_height, root))
			return false;
		for (int axis = 0; axis < 3; ++axis)
		{
			prepared.tracker_root_metres[role][axis] = root[axis] / units_per_metre;
			point[axis] = projection.position[role][axis];
		}
		if (!VR_InputFBTMapPointToRoot (frame, point, presentation_yaw,
			body_yaw, units_per_metre, head_eye_height, root))
			return false;
		for (int axis = 0; axis < 3; ++axis)
		{
			prepared.target_root_metres[role][axis] = root[axis] / units_per_metre;
			if (!isfinite (prepared.tracker_root_metres[role][axis]) ||
				!isfinite (prepared.target_root_metres[role][axis]) ||
				fabsf (prepared.tracker_root_metres[role][axis]) > VR_INPUT_WIRE_MAX ||
				fabsf (prepared.target_root_metres[role][axis]) > VR_INPUT_WIRE_MAX)
				return false;
		}
		for (int axis = 0; axis < 3; ++axis)
			target.position[axis] = projection.position[role][axis];
		for (int component = 0; component < 4; ++component)
			target.orientation[component] = projection.orientation_wxyz[role][component];
		if (!VR_InputFBTVisualAxisEndpoints (&target, 0.14f, target_axis_tracking))
			return false;
		for (int axis = 0; axis < 3; ++axis)
		{
			if (!VR_InputFBTMapPointToRoot (frame,
				vr_input_fbt_visual_raw_snapshot.tracker_axis_tracking[role][axis],
				presentation_yaw, body_yaw, units_per_metre, head_eye_height, root))
				return false;
			VectorScale (root, 1.0f / units_per_metre,
				prepared.tracker_axis_root_metres[role][axis]);
			if (!VR_InputFBTMapPointToRoot (frame, target_axis_tracking[axis],
				presentation_yaw, body_yaw, units_per_metre, head_eye_height, root))
				return false;
			VectorScale (root, 1.0f / units_per_metre,
				prepared.target_axis_root_metres[role][axis]);
			for (int component = 0; component < 3; ++component)
				if (!isfinite (prepared.tracker_axis_root_metres[role][axis][component]) ||
					!isfinite (prepared.target_axis_root_metres[role][axis][component]) ||
					fabsf (prepared.tracker_axis_root_metres[role][axis][component]) > VR_INPUT_WIRE_MAX ||
					fabsf (prepared.target_axis_root_metres[role][axis][component]) > VR_INPUT_WIRE_MAX)
					return false;
		}
	}
	prepared.role_mask = vr_input_fbt_visual_raw_snapshot.role_mask;
	*snapshot = prepared;
	return true;
}

static qboolean VR_InputFBTBuildFilterInput (const vrxr_frame_t *frame,
	int role, float body_yaw, float presentation_yaw, float units_per_metre,
	float head_eye_height, vr_fbt_filter_input_t *input)
{
	vr_fbt_role_status_t status;
	vr_fbt_profile_transform_t raw, corrected;
	const vr_fbt_profile_role_entry_t *binding;
	vec3_t world_angles, root_angles, mapped, point;
	float rotation[3][3];
	uint64_t identity;
	if (!input || role < 0 || role >= VR_FBT_ROLE_COUNT ||
		!VR_FBT_GetRoleStatus (&vr_input_fbt_manager, (vr_fbt_role_t)role, &status))
		return false;
	binding = &vr_input_fbt_profile.roles[role];
	if (!binding->present || status.identity_kind != VR_FBT_IDENTITY_SERIAL ||
		!VR_FBT_SerialIsSafe (status.serial) || strcmp (status.serial, binding->serial))
	{
		VR_FBT_FilterResetRole (&vr_input_fbt_filter,
			(vr_fbt_filter_role_t)role);
		memset (&vr_input_fbt_cached_targets[role], 0,
			sizeof (vr_input_fbt_cached_targets[role]));
		return false;
	}
	identity = VR_InputFBTSerialIdentity (status.serial);
	input->snapshot_id = vr_input_fbt_snapshot_id;
	input->snapshot_time = vr_input_fbt_snapshot_time;
	input->identity = identity;
	input->identity_valid = identity != 0;
	input->connected = status.connected;
	input->floor_valid = frame->floor_referenced;
	input->floor_height = V_VRFloorOffset () / units_per_metre;
	input->root_yaw_degrees = body_yaw;
	input->root_yaw_valid = isfinite (body_yaw);
	if (!VR_InputFBTRawTransform (&status, &raw) ||
		!VR_FBT_ProfileApplyCorrection (&raw, &binding->device_to_anatomical,
			&corrected))
		return true;
	for (int axis = 0; axis < 3; ++axis)
	{
		point[axis] = (float)corrected.position[axis];
		if (!isfinite (point[axis]))
			return true;
	}
	if (!VR_InputFBTMapPointToRoot (frame, point,
		presentation_yaw, body_yaw, units_per_metre, head_eye_height, mapped))
		return true;
	for (int axis = 0; axis < 3; ++axis)
		input->position[axis] = mapped[axis] / units_per_metre;
	{
		float orientation_matrix[3][4];
		VR_InputFBTQuaternionMatrix (corrected.orientation, orientation_matrix);
		if (!VR_AimPoseAngles (orientation_matrix, presentation_yaw, world_angles) ||
			!VR_InputVRIKRootLocalAngles (world_angles, body_yaw, root_angles))
			return true;
		VR_InputVRIKRotMatFromAngles (root_angles, rotation);
		{
			float root_matrix[3][4] = {
				{rotation[0][0], rotation[0][1], rotation[0][2], 0.0f},
				{rotation[1][0], rotation[1][1], rotation[1][2], 0.0f},
				{rotation[2][0], rotation[2][1], rotation[2][2], 0.0f}
			};
			double quaternion[4];
			if (!VR_InputFBTMatrixQuaternion (root_matrix, quaternion))
				return true;
			for (int component = 0; component < 4; ++component)
				input->orientation[component] = (float)quaternion[component];
		}
	}
	input->tracking_valid = 1;
	/* The profile correction is a rigid transform. Its translation offset is
	 * expressed in tracking metres, so include omega x offset before mapping. */
	{
		float corrected_linear[3], point_offset[3];
		vec3_t velocity_root;
		for (int axis = 0; axis < 3; ++axis)
			point_offset[axis] = (float)(corrected.position[axis] - raw.position[axis]);
		if (VR_FBT_FilterCorrectedPointVelocity (corrected_linear,
			status.velocity, status.angular_velocity, point_offset) &&
			VR_InputFBTMapTrackingVector (corrected_linear,
				presentation_yaw, body_yaw, velocity_root))
			VectorCopy (velocity_root, input->linear_velocity);
	}
	{
		vec3_t angular_root;
		if (VR_InputFBTMapTrackingVector (status.angular_velocity,
			presentation_yaw, body_yaw, angular_root))
			VectorCopy (angular_root, input->angular_velocity);
	}
	return true;
}

static void VR_InputFBTAppendTargets (const vrxr_frame_t *frame,
	entity_t *player, vrik_codec_pose_t *pose, float body_yaw,
	float presentation_yaw, float base_viewheight, float units_per_metre)
{
	float head_eye_height;
	double now;
	if (!frame || !player || !pose || !vr_fbt_enabled.value ||
		!vr_input_fbt_profile_valid || !frame->floor_referenced ||
		!player->model ||
		!R_VRIKCalibrationReferenceAvailable (player->model) ||
		!R_TrackedHeadEyeHeight (base_viewheight, &head_eye_height))
	{
		if (vr_input_fbt_sender_ready)
			VR_InputFBTResetFilterState ();
		if (vr_input_fbt_calibration_state == VR_INPUT_FBT_CALIBRATION_CAPTURING)
			VR_InputFBTCancelCalibration ();
		return;
	}
	if (!isfinite (units_per_metre) || units_per_metre <= 0.0f ||
		!isfinite (body_yaw) || !isfinite (presentation_yaw))
	{
		if (vr_input_fbt_sender_ready)
			VR_InputFBTResetFilterState ();
		return;
	}
	vr_input_fbt_sender_ready = true;
	if (frame->sample_id && frame->sample_id == vr_input_fbt_last_seen_sample_id &&
		frame->sample_id != vr_input_fbt_filter_last_sample_id)
	{
		/* Claim this completed OpenXR sample before visiting roles. Repeated
		 * pose builds reuse output without advancing any role filter. */
		vr_input_fbt_filter_last_sample_id = frame->sample_id;
		for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
		{
			vr_fbt_filter_input_t input;
			vr_fbt_filter_output_t output;
			memset (&input, 0, sizeof (input));
			if (!VR_InputFBTBuildFilterInput (frame, role, body_yaw,
				presentation_yaw, units_per_metre, head_eye_height, &input))
				continue;
			if (VR_FBT_FilterUpdate (&vr_input_fbt_filter,
				(vr_fbt_filter_role_t)role, &input, &output))
			{
				vr_input_fbt_cached_targets[role].output = output;
				vr_input_fbt_cached_targets[role].sample_id = frame->sample_id;
				vr_input_fbt_cached_targets[role].output_time = input.snapshot_time;
				vr_input_fbt_cached_targets[role].present =
					output.state != VR_FBT_FILTER_STATE_LOST;
			}
		}
	}
	now = Sys_DoubleTime ();
	if (!isfinite (now))
		now = vr_input_fbt_snapshot_time;
	for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
	{
		vr_input_fbt_cached_target_t *cached = &vr_input_fbt_cached_targets[role];
		const int target = VRIK_TARGET_HIP + role;
		vec3_t angles;
		double age;
		float length_squared;
		if (!cached->present || !isfinite (cached->output_time) ||
			now < cached->output_time)
			continue;
		age = now - cached->output_time;
		if (age > VR_FBT_FILTER_HOLD_SECONDS ||
			cached->output.state == VR_FBT_FILTER_STATE_LOST)
		{
			VR_FBT_FilterResetRole (&vr_input_fbt_filter,
				(vr_fbt_filter_role_t)role);
			memset (cached, 0, sizeof (*cached));
			continue;
		}
		for (int axis = 0; axis < 3; ++axis)
			pose->targets[target].position[axis] =
				cached->output.position[axis] * units_per_metre;
		length_squared = DotProduct (pose->targets[target].position,
			pose->targets[target].position);
		if (!VR_InputWireVec (pose->targets[target].position) ||
			!isfinite (length_squared) ||
			length_squared > VRIK_MAX_ROOT_LOCAL_OFFSET * VRIK_MAX_ROOT_LOCAL_OFFSET)
		{
			memset (&pose->targets[target], 0, sizeof (pose->targets[target]));
			VR_FBT_FilterResetRole (&vr_input_fbt_filter,
				(vr_fbt_filter_role_t)role);
			memset (cached, 0, sizeof (*cached));
			continue;
		}
		{
			float quaternion_matrix[3][4];
			float rotation_matrix[3][3];
			double norm = 0.0;
			qboolean quaternion_finite = true;
			for (int component = 0; component < 4; ++component)
			{
				if (!isfinite (cached->output.orientation[component]))
				{
					quaternion_finite = false;
					break;
				}
				norm += (double)cached->output.orientation[component] *
					cached->output.orientation[component];
			}
			if (!quaternion_finite || !isfinite (norm) || norm < 0.5 || norm > 1.5)
			{
				memset (&pose->targets[target], 0, sizeof (pose->targets[target]));
				VR_FBT_FilterResetRole (&vr_input_fbt_filter,
					(vr_fbt_filter_role_t)role);
				memset (cached, 0, sizeof (*cached));
				continue;
			}
			{
				double quaternion[4];
				for (int component = 0; component < 4; ++component)
					quaternion[component] = cached->output.orientation[component];
				VR_InputFBTQuaternionMatrix (quaternion, quaternion_matrix);
			}
			for (int row = 0; row < 3; ++row)
				for (int column = 0; column < 3; ++column)
					rotation_matrix[row][column] = quaternion_matrix[row][column];
			if (!VR_InputVRIKAnglesFromRotMat (rotation_matrix, angles))
			{
				memset (&pose->targets[target], 0, sizeof (pose->targets[target]));
				VR_FBT_FilterResetRole (&vr_input_fbt_filter,
					(vr_fbt_filter_role_t)role);
				memset (cached, 0, sizeof (*cached));
				continue;
			}
		}
		VectorCopy (angles, pose->targets[target].orientation);
		pose->present_mask |= VRIK_TARGET_BIT (target);
		if (cached->output.tracked && cached->sample_id == frame->sample_id &&
			age <= VR_FBT_FILTER_PREDICT_SECONDS)
			pose->tracked_mask |= VRIK_TARGET_BIT (target);
	}
}

/* Build from the retained completed OpenXR frame. The view owner supplies
 * presentation yaw and canonical head/hand body offsets; player yaw defines
 * the VRIK root-local frame. */
/* For vrik_status: the local VRIK sender's state, naming the first
 * precondition of VR_InputBuildVRIKPose that fails. */
const char *VR_InputVRIKSenderStatus (void)
{
	static char text[96];
	const vrxr_frame_t *frame = GL_OpenXRFrame ();
	vrik_codec_pose_t pose;
	float base_viewheight, presentation_yaw, head_eye_height;
	vec3_t head_world_offset;

	if (!frame) return "no VR frame";
	if (!frame->should_render) return "VR frame not rendering";
	if (!frame->focused) return "VR session not focused";
	if (cls.state != ca_connected || cls.signon != SIGNONS) return "not fully connected";
	if (cl.intermission) return "intermission";
	if (cl.stats[STAT_HEALTH] <= 0) return "dead";
	if (!V_TrackedPlayerBase (&base_viewheight)) return "no tracked player base";
	if (!V_TrackedPresentationYaw (&presentation_yaw)) return "no presentation yaw";
	if (!frame->devices[0].valid) return "head pose invalid";
	if (!frame->devices[0].tracked) return "head not tracked";
	if (!R_TrackedHeadBodyOffset (head_world_offset)) return "no head body offset";
	if (!R_TrackedHeadEyeHeight (base_viewheight, &head_eye_height)) return "no head eye height";
	if (!VR_InputVRIKAllowed ()) return "VRIK disabled for this game";
	if (!VR_InputBuildVRIKPose (&pose)) return "pose build failed after preconditions";
	q_snprintf (text, sizeof (text), "sending (targets 0x%x tracked 0x%x)",
		(unsigned)pose.present_mask, (unsigned)pose.tracked_mask);
	return text;
}

qboolean VR_InputBuildVRIKPose (vrik_codec_pose_t *pose)
{
	const vrxr_frame_t *frame = GL_OpenXRFrame ();
	const vrxr_device_t *head;
	entity_t *player;
	float body_yaw, presentation_yaw, base_viewheight, head_eye_height;
	float yaw_radians, cosine, sine;
	vec3_t head_world_angles, mapped_hand_angles, head_world_offset, local_position;
	int dominant;

	if (!pose)
		return false;
	memset (pose, 0, sizeof (*pose));
	if (!frame || !frame->should_render || !frame->focused ||
		cls.state != ca_connected || cls.signon != SIGNONS || cls.demoplayback ||
		cl.intermission || !cl.worldmodel || !cl.entities || cl.viewentity <= 0 ||
		cl.viewentity >= cl.num_entities || cl.stats[STAT_HEALTH] <= 0 ||
		!V_TrackedPlayerBase (&base_viewheight) ||
		!V_TrackedPresentationYaw (&presentation_yaw))
		return false;

	head = &frame->devices[0];
	player = &cl.entities[cl.viewentity];
	if (!player->model || !head->valid || !head->tracked ||
		head->kind != VRXR_DEVICE_HEAD || head->hand != -1 ||
		!VR_InputVRIKMatrixFinite (head->matrix))
		return false;

	if (!isfinite (base_viewheight) ||
		!R_TrackedHeadBodyOffset (head_world_offset) ||
		!R_TrackedHeadEyeHeight (base_viewheight, &head_eye_height))
		return false;

	/* A disabled sender emits one inactive sample after its last active pose. */
	if (!VR_InputVRIKAllowed ())
		return true;

	body_yaw = player->angles[YAW];
	if (!isfinite (body_yaw))
		body_yaw = cl.viewangles[YAW];
	if (!isfinite (body_yaw))
		return false;

	pose->sequence = cl.vrik_next_sequence;
	pose->flags = VRIK_V3_FLAG_ACTIVE;
	pose->present_mask = VRIK_TARGET_BIT (VRIK_TARGET_HEAD);
	pose->tracked_mask = VRIK_TARGET_BIT (VRIK_TARGET_HEAD);
	pose->body_yaw = body_yaw;
	if (!VR_AimPoseAngles (head->matrix, presentation_yaw, head_world_angles))
		return false;
	if (!VR_InputVRIKRootLocalAngles (head_world_angles, body_yaw,
		pose->targets[VRIK_TARGET_HEAD].orientation))
		return false;

	yaw_radians = body_yaw * M_PI_DIV_180;
	cosine = cosf (yaw_radians);
	sine = sinf (yaw_radians);
	local_position[0] = head_world_offset[0] * cosine + head_world_offset[1] * sine;
	local_position[1] = -head_world_offset[0] * sine + head_world_offset[1] * cosine;
	local_position[2] = head_eye_height;
	VectorCopy (local_position, pose->targets[VRIK_TARGET_HEAD].position);

	dominant = VR_InputDominantPhysicalHand ();
	if (dominant == VR_INPUT_ROLE_LEFT)
		pose->flags |= VRIK_V3_FLAG_DOMINANT_LEFT;
	for (int hand = 0; hand < 2; ++hand)
	{
		const vrxr_device_t *device = &frame->devices[hand + 1];
		const int target = hand == VR_INPUT_ROLE_LEFT ?
			VRIK_TARGET_LEFT_HAND : VRIK_TARGET_RIGHT_HAND;
		if (!device->valid || !device->tracked || device->kind != VRXR_DEVICE_HAND ||
			device->hand != hand || !VR_InputVRIKMatrixFinite (device->matrix))
			continue;
		if (!V_TrackedPresentationRawGripBodyOffset (hand, local_position))
			return false;
		{
			const float world_x = local_position[0];
			const float world_y = local_position[1];
			local_position[0] = world_x * cosine + world_y * sine;
			local_position[1] = -world_x * sine + world_y * cosine;
		}
		VectorCopy (local_position, pose->targets[target].position);
		if (!V_TrackedPresentationRawGripAngles (hand, mapped_hand_angles))
			return false;
		if (!VR_InputVRIKRootLocalAngles (mapped_hand_angles, body_yaw,
			pose->targets[target].orientation))
			return false;
		pose->present_mask |= VRIK_TARGET_BIT (target);
		pose->tracked_mask |= VRIK_TARGET_BIT (target);
	}

	if (frame->devices[dominant + 1].valid && frame->devices[dominant + 1].tracked &&
		V_TrackedPresentationHandAngles (dominant, mapped_hand_angles))
		if (!VR_InputVRIKRootLocalAngles (mapped_hand_angles, body_yaw,
			pose->aim_orientation))
			return false;

	if (!isfinite (head_eye_height))
		return false;
	VR_InputFBTAppendTargets (frame, player, pose, body_yaw, presentation_yaw,
		base_viewheight, V_VRUnitsPerMetre ());
	return true;
}

static void VR_InputAccumulateRoomscaleMove (const vrxr_frame_t *frame, usercmd_t *pending)
{
	const float *position;
	vec3_t delta, tracking_move, accumulated;
	float tracking_yaw, units_per_metre, yaw_radians, cosine, sine;
	float horizontal_length;

	if (!pending)
		return;

	if (!VR_InputMotionContextAccepted (frame) || CL_AngleLocked ())
	{
		vr_input_roomscale_position_valid = false;
		VectorCopy (vec3_origin, pending->vr_roomscalemove);
		return;
	}

	position = frame->devices[0].matrix[0] + 3;
	if (!isfinite (position[0]) || !isfinite (frame->devices[0].matrix[1][3]) ||
		!isfinite (frame->devices[0].matrix[2][3]))
	{
		vr_input_roomscale_position_valid = false;
		return;
	}

	if (frame->reference_changed || !vr_input_roomscale_position_valid)
	{
		vr_input_roomscale_last_position[0] = position[0];
		vr_input_roomscale_last_position[1] = frame->devices[0].matrix[1][3];
		vr_input_roomscale_last_position[2] = frame->devices[0].matrix[2][3];
		vr_input_roomscale_position_valid = true;
		return;
	}

	delta[0] = position[0] - vr_input_roomscale_last_position[0];
	delta[1] = frame->devices[0].matrix[1][3] - vr_input_roomscale_last_position[1];
	delta[2] = frame->devices[0].matrix[2][3] - vr_input_roomscale_last_position[2];
	vr_input_roomscale_last_position[0] = position[0];
	vr_input_roomscale_last_position[1] = frame->devices[0].matrix[1][3];
	vr_input_roomscale_last_position[2] = frame->devices[0].matrix[2][3];

	if (!VR_InputControllerAim ())
		return;

	units_per_metre = V_VRUnitsPerMetre ();
	if (!isfinite (units_per_metre) || units_per_metre <= 0.0f ||
		!V_TrackedMappingYaw (&tracking_yaw) || !isfinite (tracking_yaw))
		return;

	/* OpenXR position is right/up/backward; inherit the donor's horizontal
	 * mapping, then rotate it by the view owner's mapped tracking yaw. */
	tracking_move[0] = -delta[2] * units_per_metre;
	tracking_move[1] = -delta[0] * units_per_metre;
	tracking_move[2] = 0.0f;
	yaw_radians = tracking_yaw * 0.01745329251994329577f;
	cosine = cosf (yaw_radians);
	sine = sinf (yaw_radians);
	accumulated[0] = tracking_move[0] * cosine - tracking_move[1] * sine;
	accumulated[1] = tracking_move[0] * sine + tracking_move[1] * cosine;
	accumulated[2] = 0.0f;
	horizontal_length = sqrtf (accumulated[0] * accumulated[0] + accumulated[1] * accumulated[1]);
	if (!VR_InputWireVec (accumulated) || !isfinite (horizontal_length) ||
		horizontal_length > VR_INPUT_ROOM_SCALE_MAX_DELTA_UNITS)
	{
		Con_DPrintf ("VR input: ignored room-scale tracking sample outside PMove range\n");
		return;
	}

	accumulated[0] += pending->vr_roomscalemove[0];
	accumulated[1] += pending->vr_roomscalemove[1];
	accumulated[2] += pending->vr_roomscalemove[2];
	/* Preserve the signed sum across no-send frames. Rejecting just the step
	 * that crosses the PMove limit would invent motion if the player returns. */
	if (!VR_InputWireVec (accumulated))
	{
		Con_DPrintf ("VR input: ignored room-scale sample exceeding command encoding range\n");
		return;
	}
	VectorCopy (accumulated, pending->vr_roomscalemove);
}

static qboolean VR_InputRoomscaleCommandAccepted (const vec3_t move)
{
	float horizontal_length;
	if (!VR_InputWireVec (move))
		return false;
	horizontal_length = sqrtf (move[0] * move[0] + move[1] * move[1]);
	return isfinite (horizontal_length) && horizontal_length <= VR_INPUT_ROOM_SCALE_MAX_DELTA_UNITS &&
		fabsf (move[2]) <= VR_INPUT_ROOM_SCALE_MAX_DELTA_UNITS;
}

/* Mod-specific actions for controls a mod needs but the shared layout uses for
 * something else. A control bound to "+vr_mod <slot> <fallback...>" runs the
 * active game's action for that slot, or its ordinary fallback elsewhere, so
 * nothing game-specific is saved into the shared configuration.
 *
 * Slots: grip_l (left grip), altfire (Index right stick click, other
 * controllers' right grip), grip_r (Index right grip; always the same action
 * as altfire because other controllers never produce it), stick_l (left stick
 * click) and xbutton (VR_XBUTTON). Policy: altfire carries the mod's MOUSE2
 * action (hook, secondary fire) or its flashlight, grip_l the use/hold action,
 * xbutton a mode or inventory toggle. Mods of one family share the mapping;
 * docs/vr-mod-actions.md records the evidence for each row. */
typedef struct
{
	const char *game, *slot, *command;
} vr_mod_action_t;

#define VR_MOD_ALTFIRE(game, command) {game, "altfire", command}, {game, "grip_r", command}
/* Arcane Dimensions-based progs: impulse 175 shows the arcane key inventory
 * the maps tell players to check. The grapple replaces the axe and fires with
 * attack, and jump boots work through jump, so neither needs a control. */
#define VR_MOD_AD(game) {game, "left_x", "impulse 175"}
/* Drake: impulse 20 activates worn special armor (also double-press jump). */
#define VR_MOD_DRAKE(game) {game, "grip_l", "impulse 20"}

static const vr_mod_action_t vr_mod_actions[] = {
	/* Minecraft Texture Jam 2: build mode, place block, wind charge dash. */
	{"mcj2", "grip_l", "impulse 109"},
	VR_MOD_ALTFIRE ("mcj2", "impulse 130"),
	{"mcj2", "stick_l", "impulse 127"},

	VR_MOD_AD ("ad"),
	VR_MOD_AD ("gibtropolis"),
	VR_MOD_AD ("hwjam2"),
	VR_MOD_AD ("hwjam4"),
	VR_MOD_AD ("mc_hj26"),
	VR_MOD_AD ("peril3.0"),
	VR_MOD_AD ("q30a1024"),
	VR_MOD_AD ("quake_rooftop_jam_v2"),
	VR_MOD_AD ("ravenkeep"),
	VR_MOD_AD ("tcj"),

	VR_MOD_DRAKE ("nyarlathotep"),
	VR_MOD_DRAKE ("something_wicked"),
	VR_MOD_DRAKE ("tershibboleth"),

	/* Mjolnir (bindlist.lst): use/purchase, flashlight, power shield. */
	{"mjolnir", "grip_l", "impulse 159"},
	VR_MOD_ALTFIRE ("mjolnir", "impulse 146"),
	{"mjolnir", "left_x", "impulse 59"},
	{"mjolnir1.0", "grip_l", "impulse 159"},
	VR_MOD_ALTFIRE ("mjolnir1.0", "impulse 146"),
	{"mjolnir1.0", "left_x", "impulse 59"},

	/* These Quoth-family releases include the flashlight impulse. */
	VR_MOD_ALTFIRE ("immortal", "impulse 13"),
	VR_MOD_ALTFIRE ("meatjam", "impulse 13"),
	VR_MOD_ALTFIRE ("quoth", "impulse 13"),

	/* ReProject MOON: wear a nearby magic item (documented pm_use action). */
	{"moon", "grip_l", "impulse 192"},

	/* Operation: Urth Majik: selecting the held Anti-Shambler changes mode. */
	VR_MOD_ALTFIRE ("oum", "impulse 3"),

	/* Re:Mobilize and Sacrilege (progs_dump): offhand light hook, held (quake.rc). */
	VR_MOD_ALTFIRE ("rm1.2", "+hook"),
	VR_MOD_ALTFIRE ("sacrilege", "+hook"),

	/* Violent Rumble (readme, quake.rc): secondary fire, held quick grapple,
	 * firing mode / ammo type. */
	VR_MOD_ALTFIRE ("vr", "impulse 228"),
	{"vr", "grip_l", "+qgrap"},
	{"vr", "left_x", "impulse 227"},
};

#undef VR_MOD_ALTFIRE
#undef VR_MOD_AD
#undef VR_MOD_DRAKE

static const char *VR_InputModActionFor (const char *slot)
{
	const char *game = COM_SkipPath (com_gamedir);
	qboolean listed = false;
	for (size_t i = 0; game && i < countof (vr_mod_actions); ++i)
	{
		if (q_strcasecmp (game, vr_mod_actions[i].game))
			continue;
		listed = true;
		if (!strcmp (slot, vr_mod_actions[i].slot))
			return vr_mod_actions[i].command;
	}
	/* Unlisted Arcane Dimensions-based mods (jams ship AD's progs under their
	 * own folder names) get AD's mapping, recognized by progs content. */
	if (!listed && !strcmp (slot, "left_x") && VR_ProgsIdentityCurrent ()->family == VR_PROGS_FAMILY_AD)
		return "impulse 175";
	return NULL;
}

/* "+vr_mod <slot> <fallback...> <key>" from a button binding. A "+" command is
 * pressed and released with the control; any other command runs on press. */
static void VR_InputModAction (qboolean down)
{
	char fallback[256] = "", command[320];
	const char *action, *key;
	int argc = Cmd_Argc ();
	if (argc < 3)
	{
		Con_Printf ("+vr_mod <slot> <fallback command>: runs the game's action for a control\n");
		return;
	}
	key = Cmd_Argv (argc - 1);
	for (int i = 2; i < argc - 1; ++i)
	{
		if (i > 2)
			q_strlcat (fallback, " ", sizeof (fallback));
		q_strlcat (fallback, Cmd_Argv (i), sizeof (fallback));
	}
	action = VR_InputModActionFor (Cmd_Argv (1));
	if (!action)
		action = fallback;
	if (!action[0])
		return;
	if (action[0] == '+')
		q_snprintf (command, sizeof (command), "%c%s %s\n", down ? '+' : '-', action + 1, key);
	else if (down)
		q_snprintf (command, sizeof (command), "%s\n", action);
	else
		return;
	Cbuf_InsertText (command);
}

static void VR_InputModActionDown_f (void)
{
	VR_InputModAction (true);
}

static void VR_InputModActionUp_f (void)
{
	VR_InputModAction (false);
}

static void VR_InputTurn180_f (void)
{
	// Ignore commands issued while no gameplay accumulation will run; never
	// retain a console/menu request to execute after a later connection.
	vr_input_turn180_queued = VR_InputMotionContextAccepted (GL_OpenXRFrame ()) &&
		!CL_AngleLocked () && VR_InputFiniteCvar (&vr_180_snap_turn, 1.f) != 0.f;
}

static qboolean VR_InputKeyOwnedByOtherHand (int hand, int key)
{
	return vr_input_hands[1 - hand].owned[key];
}

static qboolean VR_InputMenuHapticKey (int key)
{
	/* The native menu accepts A/B as its select/back aliases for Enter/Escape. */
	return key == K_ENTER || key == K_MOUSE1 || key == K_ESCAPE || key == K_LEFTARROW ||
		key == K_RIGHTARROW || key == K_UPARROW || key == K_DOWNARROW ||
		key == K_ABUTTON || key == K_BBUTTON;
}

static qboolean VR_InputReleaseHand (int hand, unsigned int dispatch_epoch)
{
	vr_input_hand_state_t *state = &vr_input_hands[hand];

	for (int key = 0; key < MAX_KEYS; ++key)
	{
		unsigned int generation;

		if (!state->owned[key])
			continue;
		state->owned[key] = false;
		if (VR_InputKeyOwnedByOtherHand (hand, key) || !vr_input_emitted[key])
			continue;

		vr_input_emitted[key] = false;
		generation = vr_input_reset_generation;
		Key_Event (key, false);
		if (generation != vr_input_reset_generation ||
			dispatch_epoch != vr_input_dispatch_epoch)
			return false;
	}
	return true;
}

static qboolean VR_InputReleaseAll (unsigned int dispatch_epoch)
{
	return VR_InputReleaseHand (0, dispatch_epoch) &&
		VR_InputReleaseHand (1, dispatch_epoch);
}

static void VR_InputGateHand (int hand)
{
	vr_input_hands[hand].wait_neutral = true;
	vr_input_hands[hand].wheel_touch_wait_release = true;
	vr_input_hands[hand].trigger_down = false;
	vr_input_hands[hand].menu_trigger_key = 0;
	if (VR_InputRoleForPhysicalHand (hand) == VR_INPUT_ROLE_LEFT)
	{
		VR_InputGateMovement (&cl.pendingcmd);
		cl.pendingcmd.vr_pending_angles_valid = false;
	}
	else
	{
		VR_InputGateTurn ();
		if (VR_InputControllerAim () && VR_InputMovementMode () == VR_MOVEMENT_MODE_RAW_INPUT)
		{
			VR_InputGateMovement (&cl.pendingcmd);
			cl.pendingcmd.vr_pending_angles_valid = false;
		}
	}
}

static qboolean VR_InputGateAndReleaseHand (int hand, unsigned int dispatch_epoch)
{
	VR_InputGateHand (hand);
	return VR_InputReleaseHand (hand, dispatch_epoch);
}

static qboolean VR_InputGateAndReleaseAll (unsigned int dispatch_epoch)
{
	VR_InputGateHand (0);
	VR_InputGateHand (1);
	return VR_InputReleaseAll (dispatch_epoch);
}

/* A native callback can change the destination, binding-capture mode, or
 * modal grab while a batch is being dispatched. Release every key already
 * emitted in that batch and leave both hands neutral-gated. */
static qboolean VR_InputAbortForContextChange (unsigned int dispatch_epoch)
{
	vr_input_context = VR_InputCurrentContext ();
	vr_input_context_valid = true;
	if (!VR_InputGateAndReleaseAll (dispatch_epoch))
		return false;
	/* Key-up callbacks can also alter native input state. Record the final
	 * context; the neutral gate remains in force for the next sample. */
	vr_input_context = VR_InputCurrentContext ();
	return false;
}

static qboolean VR_InputStickNeutral (const vrxr_input_t *input)
{
	return input && input->active && VR_InputAxesFinite (input) &&
		VR_InputFilteredAxis (input, 0, 0.0f) == 0.0f &&
		VR_InputFilteredAxis (input, 1, 0.0f) == 0.0f;
}

/* Every button released and the trigger below its press threshold. The stick
 * is not considered: walking through a level change must not hold buttons. */
static qboolean VR_InputButtonsNeutral (const vrxr_input_t *input)
{
	const uint32_t buttons = VRXR_BUTTON_TRIGGER | VRXR_BUTTON_GRIP | VRXR_BUTTON_STICK |
		VRXR_BUTTON_PAD | VRXR_BUTTON_PRIMARY | VRXR_BUTTON_SECONDARY | VRXR_BUTTON_MENU |
		VRXR_BUTTON_EXTRA1 | VRXR_BUTTON_EXTRA2;

	if (!input->active || (input->pressed & buttons))
		return false;
	return isfinite (input->trigger) && VR_InputTriggerValue (input) < 0.45f;
}

static void VR_InputAddKey (qboolean desired[2][MAX_KEYS], int hand, int key)
{
	if (key >= 0 && key < MAX_KEYS)
		desired[hand][key] = true;
}

/* Gameplay and native binding capture need a source-specific key so a held
 * desktop controller control cannot own the XR controller's binding. Normal
 * menus and modal grabs keep their established physical controller aliases. */
static int VR_InputBindingKey (int key, const vr_input_context_t *context)
{
	if (context->input_grab ||
		(context->destination != key_game && !context->binding_capture))
		return key;

	switch (key)
	{
	case K_ABUTTON: return K_VR_ABUTTON;
	case K_BBUTTON: return K_VR_BBUTTON;
	case K_XBUTTON: return K_VR_XBUTTON;
	case K_YBUTTON: return K_VR_YBUTTON;
	case K_LTHUMB: return K_VR_LTHUMB;
	case K_RTHUMB: return K_VR_RTHUMB;
	case K_LSHOULDER: return K_VR_LSHOULDER;
	case K_RSHOULDER: return K_VR_RSHOULDER;
	case K_LTRIGGER: return K_VR_LTRIGGER;
	case K_RTRIGGER: return K_VR_RTRIGGER;
	default: return key;
	}
}

static void VR_InputAddAxis (qboolean desired[2][MAX_KEYS], int hand, const vrxr_input_t *input,
	int axis, int negative_key, int positive_key, float extra)
{
	const float value = VR_InputFilteredAxis (input, axis, extra);
	if (value < 0.0f)
		VR_InputAddKey (desired, hand, negative_key);
	else if (value > 0.0f)
		VR_InputAddKey (desired, hand, positive_key);
}

static void VR_InputUpdateTrigger (vr_input_hand_state_t *state, const vrxr_input_t *input)
{
	const float value = VR_InputTriggerValue (input);
	if (!state->trigger_down && value > 0.55f)
		state->trigger_down = true;
	else if (state->trigger_down && value < 0.45f)
	{
		state->trigger_down = false;
		state->menu_trigger_key = 0;
	}
}

static void VR_InputBuildHandDesired (qboolean desired[2][MAX_KEYS], int hand,
	const vrxr_input_t *input, const vr_input_context_t *context,
	qboolean suppress_trigger)
{
	vr_input_hand_state_t *state = &vr_input_hands[hand];
	const qboolean logical_left = state->role == VR_INPUT_ROLE_LEFT;
	const uint32_t pressed = input->pressed;
	const uint32_t selected_click = state->profile == VRXR_PROFILE_VIVE ? VRXR_BUTTON_PAD : VRXR_BUTTON_STICK;
	const float axis_extra = VR_InputFiniteCvar (&vr_joystick_axis_menu_deadzone_extra, 0.25f);

	if (context->input_grab)
	{
		if (pressed & (VRXR_BUTTON_SECONDARY | VRXR_BUTTON_MENU))
			VR_InputAddKey (desired, hand, logical_left ? K_ESCAPE : K_BBUTTON);
		if (logical_left && (pressed & VRXR_BUTTON_PRIMARY))
			VR_InputAddKey (desired, hand, K_ABUTTON);

		VR_InputUpdateTrigger (state, input);
		if (!logical_left && state->trigger_down && !suppress_trigger)
			VR_InputAddKey (desired, hand, K_ABUTTON);
		return;
	}

	if (pressed & (VRXR_BUTTON_SECONDARY | VRXR_BUTTON_MENU))
		VR_InputAddKey (desired, hand,
			VR_InputBindingKey (logical_left ? K_ESCAPE : K_BBUTTON, context));
	if (pressed & VRXR_BUTTON_PRIMARY)
		VR_InputAddKey (desired, hand,
			VR_InputBindingKey (logical_left ? K_ABUTTON : K_XBUTTON, context));
	/* XR controller profiles preserve the donor's legacy naming:
	 * Vive PAD and every other profile's STICK are SteamVR_Touchpad. VR_Move
	 * maps that composed click to LTHUMB on the logical left, and on the logical
	 * right to Index ALTFIRE or otherwise RTHUMB. Index PAD is legacy Axis2 and
	 * both logical hands map it to YBUTTON. */
	/* Stick clicks: left runs, right opens the weapon wheel on every controller. */
	if (pressed & selected_click)
		VR_InputAddKey (desired, hand,
			VR_InputBindingKey (logical_left ? K_LTHUMB : K_RTHUMB, context));
	/* Index only: pushing the right stick up also opens the wheel. */
	if (!logical_left && state->profile == VRXR_PROFILE_INDEX &&
		context->destination == key_game && !context->binding_capture &&
		VR_InputFilteredAxis (input, 1, 0.0f) > 0.6f)
		VR_InputAddKey (desired, hand, K_VR_RTHUMB);
	/* Alternate fire: the Index right trackpad press, the Frame right bumper,
	 * and the right grip on controllers that have neither. The Index left pad
	 * press keeps YBUTTON (scoreboard). */
	if (state->profile == VRXR_PROFILE_INDEX && (pressed & VRXR_BUTTON_PAD))
		VR_InputAddKey (desired, hand, logical_left ?
			VR_InputBindingKey (K_YBUTTON, context) : K_VR_ALTFIRE);
	if (!logical_left && state->profile == VRXR_PROFILE_FRAME && (pressed & VRXR_BUTTON_EXTRA1))
		VR_InputAddKey (desired, hand, K_VR_ALTFIRE);
	if (pressed & VRXR_BUTTON_GRIP)
	{
		if (logical_left)
			VR_InputAddKey (desired, hand, VR_InputBindingKey (K_LSHOULDER, context));
		else
			VR_InputAddKey (desired, hand, VR_InputBindingKey (
				state->profile == VRXR_PROFILE_INDEX || state->profile == VRXR_PROFILE_FRAME ?
					K_RSHOULDER : K_VR_ALTFIRE, context));
	}

	const qboolean was_trigger_down = state->trigger_down;
	VR_InputUpdateTrigger (state, input);
	if (!was_trigger_down && state->trigger_down)
	{
		const int key = VR_InputBindingKey (K_RTRIGGER, context);
		state->throw_trigger_captured = !suppress_trigger &&
			hand == VR_InputDominantPhysicalHand () &&
			context->destination == key_game && !context->binding_capture &&
			!VR_WeaponMenu_IsOpenVR () && !VR_WeaponCalibrationAdjustActive () &&
			(pressed & VRXR_BUTTON_GRIP) && key && keybindings[key] &&
			!strcmp (keybindings[key], "+attack") && VR_InputThrowWeapon ();
	}
	if (state->trigger_down && !suppress_trigger)
	{
		int trigger_key = VR_InputBindingKey (logical_left ? K_LTRIGGER : K_RTRIGGER, context);
		qboolean gesture_suppressed = false;
		if (!logical_left && context->destination == key_menu)
			trigger_key = context->binding_capture ? K_VR_RTRIGGER : state->menu_trigger_key;
		if (trigger_key && context->destination == key_game &&
			!context->binding_capture &&
			!VR_WeaponMenu_IsOpenVR () && !VR_WeaponCalibrationAdjustActive () &&
			VR_InputGestureMeleeActive () && !VR_InputUsesNativeMeleeTrigger () &&
			keybindings[trigger_key])
		{
			gesture_suppressed = !strcmp (keybindings[trigger_key], "+attack") ||
				(VR_InputGestureMeleeKnownPairSelection () &&
				 !strcmp (keybindings[trigger_key], "+button5"));
		}
		if (state->throw_trigger_captured && context->destination == key_game)
			gesture_suppressed = true;
		if (trigger_key && !gesture_suppressed)
			VR_InputAddKey (desired, hand, trigger_key);
	}

	if (context->destination == key_menu && logical_left)
	{
		VR_InputAddAxis (desired, hand, input, 0, K_LEFTARROW, K_RIGHTARROW, axis_extra);
		VR_InputAddAxis (desired, hand, input, 1, K_DOWNARROW, K_UPARROW, axis_extra);
	}
	if (context->destination == key_game && !logical_left)
		VR_InputAddAxis (desired, hand, input, 0, K_LEFTARROW, K_RIGHTARROW, axis_extra);
	if (!logical_left && (context->destination == key_game || context->destination == key_menu))
		VR_InputAddAxis (desired, hand, input, 1, K_VR_RIGHT_STICK_DOWN, K_VR_RIGHT_STICK_UP, axis_extra);

	/* EXTRA1 is the Frame bumper (alternate fire, above); EXTRA2 is unused. */
}

static qboolean VR_InputEmitDesired (qboolean desired[2][MAX_KEYS],
	const vr_input_context_t *expected_context, unsigned int dispatch_epoch)
{
	for (int phase = 0; phase < 2; ++phase)
	{
		for (int key = 0; key < MAX_KEYS; ++key)
		{
			const qboolean desired_aggregate = desired[0][key] || desired[1][key];
			const qboolean current_aggregate = vr_input_emitted[key];
			const unsigned int generation = vr_input_reset_generation;

			if ((phase == 0 && (desired_aggregate || !current_aggregate)) ||
				(phase == 1 && (!desired_aggregate || current_aggregate)))
				continue;

			vr_input_hands[0].owned[key] = desired[0][key];
			vr_input_hands[1].owned[key] = desired[1][key];
			vr_input_emitted[key] = desired_aggregate;
			if (desired_aggregate && !current_aggregate &&
				((expected_context->destination == key_menu &&
					VR_InputMenuHapticKey (key)) ||
				 (expected_context->destination == key_game && key == K_ESCAPE)) &&
				!expected_context->binding_capture && !expected_context->input_grab)
			{
				const int hand = desired[0][key] ? 0 : 1;
				VR_InputTriggerHaptic (vr_input_hands[hand].role, 0.1f, 0.5f);
				if (generation != vr_input_reset_generation ||
					dispatch_epoch != vr_input_dispatch_epoch)
					return false;
			}
			Key_Event (key, desired_aggregate);

			if (generation != vr_input_reset_generation ||
				dispatch_epoch != vr_input_dispatch_epoch)
				return false;
			if (!VR_InputContextMatchesCurrent (expected_context))
				return VR_InputAbortForContextChange (dispatch_epoch);
		}
	}

	/* Aggregate-equal contributions still need ownership updates so one hand
	 * releasing a duplicated logical key cannot release the other hand's hold. */
	for (int key = 0; key < MAX_KEYS; ++key)
	{
		vr_input_hands[0].owned[key] = desired[0][key];
		vr_input_hands[1].owned[key] = desired[1][key];
	}
	return true;
}

typedef struct
{
	int key;
	const char *binding;
} vr_default_binding_t;

/* The inherited VR defaults fill only dedicated XR controls. Existing user
 * and physical desktop-gamepad bindings remain authoritative. */
/* Key names follow the legacy layout, not the labels: the RIGHT hand's
 * primary (A) sends VR_XBUTTON and secondary (B) VR_BBUTTON; the LEFT hand's
 * primary (X) sends VR_ABUTTON and its secondary (Y) is the menu. VR_YBUTTON
 * is the Index trackpad press.
 * Right A/B cycle weapons (previous/next); left X, the grips and the Index pad
 * show the scoreboard. No control defaults to a 180-degree turn. Grips, left
 * stick click, alt-fire and left X go through +vr_mod so mods with extra
 * actions use them (docs/vr-mod-actions.md lists them per game). */
static const vr_default_binding_t vr_default_bindings[] = {
	{K_VR_LTRIGGER, "+jump"},
	{K_VR_RTRIGGER, "+attack"},
	{K_VR_XBUTTON, "impulse 12"},
	{K_VR_BBUTTON, "impulse 10"},
	{K_VR_LTHUMB, "+vr_mod stick_l +speed"},
	{K_VR_RTHUMB, "+vr_weaponmenu"},
	{K_VR_ALTFIRE, "+vr_mod altfire +button3"},
	{K_VR_LSHOULDER, "+vr_mod grip_l +showscores"},
	{K_VR_RSHOULDER, "+vr_mod grip_r +showscores"},
	{K_VR_ABUTTON, "+vr_mod left_x +showscores"},
	{K_VR_YBUTTON, "+showscores"},
};

typedef enum
{
	VR_DEFAULT_BINDINGS_STARTUP_PENDING,
	VR_DEFAULT_BINDINGS_APPLIED,
	VR_DEFAULT_BINDINGS_EXPLICIT_PENDING
} vr_default_bindings_phase_t;

static vr_default_bindings_phase_t vr_default_bindings_phase;
/* Startup and game changes execute default.cfg (unbindall) and config.cfg
 * from the command buffer. A runtime can deliver its first XR sample before
 * that buffer runs, so filling must also wait for the marker queued after
 * the configuration chain; otherwise unbindall erases the filled defaults. */
static qboolean vr_default_bindings_configs_ready;
/* Temporary exclusions over the existing defaults, only while explicit
 * restoration is pending. Startup filling retains its original policy. */
static unsigned int vr_default_bindings_excluded;

void VR_InputDefaultBindingChanged (int key)
{
	if (vr_default_bindings_phase != VR_DEFAULT_BINDINGS_EXPLICIT_PENDING)
		return;
	for (size_t i = 0; i < countof (vr_default_bindings); ++i)
		if (vr_default_bindings[i].key == key)
			vr_default_bindings_excluded |= 1u << i;
}

void VR_InputDefaultBindingsCleared (void)
{
	if (vr_default_bindings_phase == VR_DEFAULT_BINDINGS_EXPLICIT_PENDING)
		vr_default_bindings_excluded = (1u << countof (vr_default_bindings)) - 1u;
}

void VR_InputDefaultCommandCleared (const char *command)
{
	if (vr_default_bindings_phase != VR_DEFAULT_BINDINGS_EXPLICIT_PENDING)
		return;
	for (size_t i = 0; i < countof (vr_default_bindings); ++i)
		if (!strcmp (vr_default_bindings[i].binding, command))
			vr_default_bindings_excluded |= 1u << i;
}

static void VR_InputApplyDefaultBindings (unsigned int excluded)
{
	for (size_t i = 0; i < countof (vr_default_bindings); ++i)
	{
		const int key = vr_default_bindings[i].key;
		if (!(excluded & (1u << i)) && key >= 0 && key < MAX_KEYS &&
			(!keybindings[key] || !keybindings[key][0]))
			Key_SetBinding (key, vr_default_bindings[i].binding);
	}
}

static void VR_InputFinishDefaultBindings (void)
{
	const unsigned int excluded = vr_default_bindings_excluded;
	/* Retire even an entirely excluded restore before generated bindings notify. */
	vr_default_bindings_phase = VR_DEFAULT_BINDINGS_APPLIED;
	vr_default_bindings_excluded = 0;
	VR_InputApplyDefaultBindings (excluded);
}

void VR_InputConfigsPending (void)
{
	vr_default_bindings_configs_ready = false;
	/* Any earlier fill or detached request is armed again as the chain's own
	 * fill: the new chain may unbind dedicated XR controls (its unbindall must
	 * not count as excluding them), and filling still respects every binding
	 * the chain sets. */
	vr_default_bindings_phase = VR_DEFAULT_BINDINGS_STARTUP_PENDING;
	vr_default_bindings_excluded = 0;
}

/* The first completed XR frame after the configuration chain fills missing
 * startup bindings; a later detached defaults request fills once, respecting
 * intervening changes. */
static void VR_InputFillPendingDefaults (const vrxr_frame_t *frame)
{
	if (vr_default_bindings_phase != VR_DEFAULT_BINDINGS_APPLIED && vr_default_bindings_configs_ready &&
		frame && frame->sample_id)
		VR_InputFinishDefaultBindings ();
}

static void VR_InputConfigsExecuted_f (void)
{
	vr_default_bindings_configs_ready = true;
}

static void VR_InputDefaultBindings_f (void)
{
	/* default.cfg itself requests the defaults while startup or a game change
	 * is still executing its configuration chain. An in-process game change
	 * keeps the XR session attached, so filling here would be erased by the
	 * unbindall of the config.cfg or post-config that follows, and would also
	 * retire the fill armed for the end of the chain. Leave that fill in charge. */
	if (!vr_default_bindings_configs_ready &&
		vr_default_bindings_phase == VR_DEFAULT_BINDINGS_STARTUP_PENDING)
		return;
	vr_default_bindings_excluded = 0;
	if (!V_TrackedSessionActive ())
	{
		if (vr_default_bindings_phase != VR_DEFAULT_BINDINGS_STARTUP_PENDING)
			vr_default_bindings_phase = VR_DEFAULT_BINDINGS_EXPLICIT_PENDING;
		return;
	}
	VR_InputFinishDefaultBindings ();
}

void VR_InputInit (void)
{
	vr_default_bindings_phase = VR_DEFAULT_BINDINGS_STARTUP_PENDING;
	vr_default_bindings_excluded = 0;
	vr_default_bindings_configs_ready = false;
	VR_InputFBTReset ();
	Cvar_RegisterVariable (&vr_lefthanded);
	Cvar_RegisterVariable (&vr_haptic);
	Cvar_RegisterVariable (&vr_joystick_axis_deadzone);
	Cvar_RegisterVariable (&vr_joystick_axis_menu_deadzone_extra);
	Cvar_RegisterVariable (&vr_joystick_axis_exponent);
	Cvar_RegisterVariable (&vr_joystick_deadzone_trunc);
	Cvar_RegisterVariable (&vr_movement_mode);
	Cvar_RegisterVariable (&vr_gorilla);
	Cvar_RegisterVariable (&vr_gorilla_test_hands);
	Cvar_RegisterVariable (&vr_movement_speed);
	Cvar_RegisterVariable (&vr_snap_turn);
	Cvar_RegisterVariable (&vr_180_snap_turn);
	Cvar_RegisterVariable (&vr_turn_speed);
	Cvar_RegisterVariable (&vr_joystick_yaw_multi);
	Cvar_RegisterVariable (&vr_vrik);
	Cvar_RegisterVariable (&vr_immersive_melee);
	Cvar_RegisterVariable (&vr_melee_swing_distance);
	Cvar_RegisterVariable (&vr_fbt_enabled);
	Cvar_RegisterVariable (&vr_weapon_collision);
	Cvar_SetCallback (&vr_lefthanded, VR_InputMotionSettingsChanged);
	Cvar_SetCallback (&vr_movement_mode, VR_InputMotionSettingsChanged);
	Cvar_SetCallback (&vr_snap_turn, VR_InputMotionSettingsChanged);
	Cvar_SetCallback (&vr_fbt_enabled, VR_InputFBTEnabledChanged);
	Cmd_AddCommand ("vr_turn180", VR_InputTurn180_f);
	Cmd_AddCommand ("+vr_mod", VR_InputModActionDown_f);
	Cmd_AddCommand ("-vr_mod", VR_InputModActionUp_f);
	Cmd_AddCommand ("vr_defaultbindings", VR_InputDefaultBindings_f);
	Cmd_AddCommand ("vr_configs_executed", VR_InputConfigsExecuted_f);
	Cmd_AddCommand ("vr_fbt_list", VR_InputFBTList_f);
	Cmd_AddCommand ("vr_fbt_assign", VR_InputFBTAssign_f);
	Cmd_AddCommand ("vr_fbt_unassign", VR_InputFBTUnassign_f);
	Cmd_AddCommand ("vr_fbt_profile_select", VR_InputFBTProfileSelect_f);
	Cmd_AddCommand ("vr_fbt_profile_reset", VR_InputFBTProfileReset_f);
	Cmd_AddCommand ("vr_fbt_profile_list", VR_InputFBTProfileList_f);
	Cmd_AddCommand ("vr_fbt_profile_save", VR_InputFBTProfileSave_f);
	Cmd_AddCommand ("vr_fbt_calibrate_begin", VR_InputFBTCalibrateBegin_f);
	Cmd_AddCommand ("vr_fbt_calibrate_capture", VR_InputFBTCalibrateCapture_f);
	Cmd_AddCommand ("vr_fbt_calibrate_accept", VR_InputFBTCalibrateAccept_f);
	Cmd_AddCommand ("vr_fbt_calibrate_cancel", VR_InputFBTCalibrateCancel_f);
	VR_InputClear ();
	VR_InputFBTLoadSelectedProfile ();
}

void VR_InputCommands (const vrxr_frame_t *frame)
{
	const qboolean impulse_blocked_at_entry =
		VR_WeaponMenu_IsOpenVR () || VR_WeaponCalibrationAdjustActive ();
	const unsigned int dispatch_epoch = ++vr_input_dispatch_epoch;
	const int dominant = VR_InputDominantPhysicalHand ();
	qboolean desired[2][MAX_KEYS] = {{false}};
	vrxr_input_t input_hands[2];
	vr_input_context_t context;
	int weapon_cycle_impulse = 0;
	VR_InputFillPendingDefaults (frame);
	/* Reapply the archived preference each input pass: OpenXR teardown resets
	 * runtime state, while this also lets users enable tracking mid-session. */
	VRXR_SetTrackerEnabled (vr_fbt_enabled.value != 0.0f);
	if (vr_fbt_enabled.value && frame && frame->reference_changed && frame->sample_id &&
		frame->sample_id != vr_input_fbt_last_seen_sample_id)
		VR_InputFBTReset ();
	VR_InputFBTReconcile (frame);
	VR_InputFBTCaptureSnapshot (frame);
	VR_InputFBTPrepareCalibrationVisualSnapshot (frame);
	if (cls.state != ca_connected)
	{
		cl.vrik_next_sequence = 0;
		cl.vrik_next_send_time = 0.0;
		cl.vrik_last_sent_active = false;
	}
	++vr_input_commands_depth;
	(void)VR_InputCalibrationContactAdjustmentActive ();
	if (!VR_InputMotionContextAccepted (frame) || frame->reference_changed)
		vr_input_roomscale_position_valid = false;
	if (frame)
	{
		memcpy (input_hands, frame->hands, sizeof (input_hands));
		for (int hand = 0; hand < 2; ++hand)
			VR_InputFilterWheelPadAxes (&input_hands[hand], hand);
	}
	context = VR_InputCurrentContext ();
	if (VR_WeaponCalibrationAdjustActive ())
	{
		vr_input_adjust_trigger_suppressed = true;
		if (!frame || !frame->focused || frame->reference_changed ||
			context.destination != key_game || context.input_grab)
			VR_WeaponCalibrationAdjustCancel ();
	}

	if (!vr_input_context_valid)
	{
		vr_input_context = context;
		vr_input_context_valid = true;
		VR_InputGateHand (0);
		VR_InputGateHand (1);
	}
	else if (!VR_InputSameContext (&vr_input_context, &context))
	{
		VR_InputInvalidateMotion ();
		vr_input_context = context;
		if (!VR_InputGateAndReleaseAll (dispatch_epoch))
			goto done;
		context = VR_InputCurrentContext ();
		if (!VR_InputSameContext (&vr_input_context, &context))
		{
			VR_InputAbortForContextChange (dispatch_epoch);
			goto done;
		}
	}

	if (!frame || !frame->focused)
	{
		VR_InputInvalidateMotion ();
		VR_InputGateAndReleaseAll (dispatch_epoch);
		goto done;
	}

	for (int hand = 0; hand < 2; ++hand)
	{
		vr_input_hand_state_t *state = &vr_input_hands[hand];
		const vrxr_input_t *input = &input_hands[hand];
		const int role = VR_InputRoleForPhysicalHand (hand);

		if (!state->identity_valid)
		{
			state->identity_valid = true;
			state->role = role;
			state->profile = input->profile;
			VR_InputGateHand (hand);
		}
		else if (state->role != role || state->profile != input->profile)
		{
			/* A profile change also changes the held-controller pose convention.
			 * Cancel captured UI/calibration poses and rebase existing histories. */
			VR_InputInvalidateMotion ();
			VR_WeaponMenu_Cancel ();
			VR_WeaponCalibrationAdjustCancel ();
			state->role = role;
			state->profile = input->profile;
			if (!VR_InputGateAndReleaseHand (hand, dispatch_epoch))
				goto done;
			if (!VR_InputContextMatchesCurrent (&context))
			{
				VR_InputAbortForContextChange (dispatch_epoch);
				goto done;
			}
		}

		if (!input->active)
		{
			if (!VR_InputGateAndReleaseHand (hand, dispatch_epoch))
				goto done;
			if (!VR_InputContextMatchesCurrent (&context))
			{
				VR_InputAbortForContextChange (dispatch_epoch);
				goto done;
			}
			continue;
		}

		if (!(input->touched & VRXR_BUTTON_PAD))
			state->wheel_touch_wait_release = false;

		if (state->wait_neutral)
		{
			if (VR_InputButtonsNeutral (input))
				state->wait_neutral = false;
			continue;
		}

		if (context.input_grab || context.destination == key_game || context.destination == key_menu)
		{
			VR_InputBuildHandDesired (desired, hand, input, &context,
				hand == dominant && vr_input_adjust_trigger_suppressed);
			if (state->role == VR_INPUT_ROLE_RIGHT && state->profile == VRXR_PROFILE_VIVE &&
				context.destination == key_game && !context.binding_capture &&
				!context.input_grab && !impulse_blocked_at_entry &&
				desired[hand][K_VR_RTHUMB] && !state->owned[K_VR_RTHUMB] &&
				(!keybindings[K_VR_RTHUMB] || strcmp (keybindings[K_VR_RTHUMB], "+vr_weaponmenu")))
			{
				const float weapon_axis = VR_InputFilteredAxis (input, 0, 0.0f);
				if (weapon_axis > 0.3f)
					weapon_cycle_impulse = 10;
				else if (weapon_axis < -0.3f)
					weapon_cycle_impulse = 12;
			}
		}
		else if (role == VR_INPUT_ROLE_LEFT && (input->pressed & (VRXR_BUTTON_SECONDARY | VRXR_BUTTON_MENU)))
			// Preserve native Escape navigation from the startup console/chat
			// without dispatching gameplay bindings into those destinations.
			VR_InputAddKey (desired, hand, K_ESCAPE);
	}

	if (VR_WeaponCalibrationAdjustActive ())
	{
		vec3_t live_origin, live_angles;
		const qboolean pose_valid = dominant >= 0 && dominant < 2 &&
			input_hands[dominant].active &&
			!vr_input_hands[dominant].wait_neutral &&
			V_TrackedPresentationHandWorldPose (dominant, live_origin, live_angles);
		VR_WeaponCalibrationAdjustInput (dominant,
			vr_input_hands[dominant].trigger_down, pose_valid,
			pose_valid ? live_origin : NULL, pose_valid ? live_angles : NULL);
	}

	if (context.input_grab)
	{
		/* Modal cancellation wins when a cancel key and confirm are sampled
		 * together, so the grab sees one unambiguous decision. */
		if (desired[0][K_ESCAPE] || desired[0][K_BBUTTON] ||
			desired[1][K_ESCAPE] || desired[1][K_BBUTTON])
			desired[0][K_ABUTTON] = desired[1][K_ABUTTON] = false;
	}

	if (VR_InputEmitDesired (desired, &context, dispatch_epoch) && weapon_cycle_impulse &&
		dispatch_epoch == vr_input_dispatch_epoch &&
		VR_InputContextMatchesCurrent (&context) &&
		!VR_WeaponMenu_IsOpenVR () && !VR_WeaponCalibrationAdjustActive ())
		Cbuf_AddText (weapon_cycle_impulse == 10 ? "impulse 10\n" : "impulse 12\n");
	if (vr_input_adjust_trigger_suppressed && dominant >= 0 && dominant < 2 &&
		frame && frame->focused && input_hands[dominant].active &&
		VR_InputTriggerValue (&input_hands[dominant]) < 0.45f)
		vr_input_adjust_trigger_suppressed = false;

done:
	(void)VR_InputCalibrationContactAdjustmentActive ();
	--vr_input_commands_depth;
}

void VR_InputMenuPanelTrigger (const vrxr_frame_t *frame, qboolean panel_drawn)
{
	const unsigned int dispatch_epoch = vr_input_dispatch_epoch;
	qboolean desired[2][MAX_KEYS] = {{false}};
	vr_input_context_t context;
	vr_input_hand_state_t *state;
	const int dominant = VR_InputDominantPhysicalHand ();
	int hand;

	/* A menu action can enter SCR_ModalMessage, which redraws recursively from
	 * inside Key_Event. Only handle the post-draw phase after its command owner
	 * returns, and at most once for that input dispatch. */
	if (!dispatch_epoch || vr_input_commands_depth ||
		vr_input_menu_panel_dispatch_epoch == dispatch_epoch)
		return;
	vr_input_menu_panel_dispatch_epoch = dispatch_epoch;

	context = VR_InputCurrentContext ();
	if (!vr_input_context_valid)
	{
		VR_InputGateAndReleaseAll (dispatch_epoch);
		return;
	}
	if (!VR_InputSameContext (&vr_input_context, &context))
	{
		VR_InputAbortForContextChange (dispatch_epoch);
		return;
	}
	if (!frame || !frame->focused)
	{
		VR_InputInvalidateMotion ();
		VR_InputGateAndReleaseAll (dispatch_epoch);
		return;
	}
	if (context.destination != key_menu || context.binding_capture || context.input_grab)
		return;

	if (!VR_InputHandAccepted (frame, dominant))
	{
		VR_InputGateAndReleaseHand (dominant, dispatch_epoch);
		return;
	}

	state = &vr_input_hands[dominant];
	if (!state->trigger_down)
		return;
	if (!state->menu_trigger_key)
		/* A keyboard miss consumes this press until release. -1 is ignored by
		 * VR_InputAddKey; retain the native trigger owner instead of rearming
		 * when a held ray later crosses a key. Other menus keep Enter fallback. */
		state->menu_trigger_key = panel_drawn && M_VRPointerCanClick () ? K_MOUSE1 :
			M_VRPointerRequiresHit () ? -1 : K_ENTER;

	/* Carry the full pre-render ownership snapshot forward. The selected menu
	 * key remains held across frames and hover changes until trigger release. */
	for (hand = 0; hand < 2; ++hand)
		memcpy (desired[hand], vr_input_hands[hand].owned, sizeof (desired[hand]));
	VR_InputAddKey (desired, dominant, state->menu_trigger_key);
	VR_InputEmitDesired (desired, &context, dispatch_epoch);
}

static qboolean VR_InputSelectedAkimboModel (qmodel_t **model_out,
	int *modelindex_out, const mod_akimbo_pair_recipe_t **recipe_out)
{
	const int modelindex = cl.stats[STAT_WEAPON];
	qmodel_t *model;
	const mod_akimbo_pair_recipe_t *recipe;

	if (modelindex < 1 || modelindex >= MAX_MODELS)
		return false;
	model = cl.model_precache[modelindex];
	if (!model || model != cl.viewent.model ||
		!V_AkimboRecipeSupported (model->name))
		return false;
	recipe = Mod_GetAkimboPairRecipe (model->name);
	if (!recipe)
		return false;
	if (model_out)
		*model_out = model;
	if (modelindex_out)
		*modelindex_out = modelindex;
	if (recipe_out)
		*recipe_out = recipe;
	return true;
}

static qboolean VR_InputAkimboRecipeIsDwell (
	const mod_akimbo_pair_recipe_t *recipe, const qmodel_t *model)
{
	return recipe && model && !strcmp (recipe->game, "dwell") &&
		!strcmp (recipe->source, "progs/v_axeb.mdl") &&
		!strcmp (model->name, "progs/v_axeb.mdl");
}

static qboolean VR_InputAkimboRecipeIsQBJ3Fist (
	const mod_akimbo_pair_recipe_t *recipe, const qmodel_t *model)
{
	return recipe && model && !strcmp (recipe->game, "qbj3") &&
		!strcmp (recipe->source, "progs/v_berserk.mdl") &&
		!strcmp (model->name, "progs/v_berserk.mdl");
}

static qboolean VR_InputAkimboRecipeIsBerserk (
	const mod_akimbo_pair_recipe_t *recipe, const qmodel_t *model)
{
	return VR_InputAkimboRecipeIsDwell (recipe, model) ||
		VR_InputAkimboRecipeIsQBJ3Fist (recipe, model);
}

static qboolean VR_InputAkimboMeleeAuthorized (
	const mod_akimbo_pair_recipe_t *recipe, const qmodel_t *model)
{
	return (VR_InputAkimboRecipeIsDwell (recipe, model) &&
		VR_InputDwellMeleeAuthorized ()) ||
		(VR_InputAkimboRecipeIsQBJ3Fist (recipe, model) &&
		VR_InputQBJ3MeleeAuthorized ());
}

static qboolean VR_InputAkimboGameplayAccepted (const vrxr_frame_t *frame)
{
	return frame && frame->sample_id && frame->focused && frame->should_render &&
		cl.protocol_qsvr == QSVR_PROTOCOL_PINNED &&
		VR_InputSelectedAkimboModel (NULL, NULL, NULL) && V_AkimboPairReady () &&
		!VR_WeaponCalibrationAdjustActive () && VR_InputControllerAim () &&
		V_TrackedSessionActive () && !CL_AngleLocked () &&
		VR_InputMotionContextAccepted (frame) &&
		cls.state == ca_connected && cls.signon == SIGNONS &&
		!cls.demoplayback && !cl.intermission && !cl.paused &&
		key_dest == key_game && cl.stats[STAT_HEALTH] > 0 &&
		cl.worldmodel && !cl.worldmodel->needload && cl.entities &&
		cl.viewentity > 0 && cl.viewentity < cl.num_entities;
}

static qboolean VR_InputAkimboHandDevicesAccepted (
	const vrxr_frame_t *frame)
{
	int hand;

	for (hand = 0; hand < 2; ++hand)
	{
		const vrxr_device_t *device = &frame->devices[hand + 1];
		if (!VR_InputHandAccepted (frame, hand) || !device->valid ||
			!device->tracked || device->kind != VRXR_DEVICE_HAND ||
			device->hand != hand)
			return false;
	}
	return true;
}

static void VR_InputPrepareAkimboPair (usercmd_t *pending,
	const vrxr_frame_t *frame)
{
	qmodel_t *model;
	const mod_akimbo_pair_recipe_t *recipe;
	vec3_t muzzle[2], physical_angles[2];
	int modelindex, hand;
	vec3_t collision_torso;
	qboolean collision_context, collision_torso_valid = false;
	qboolean shared_pair_collision = false, collision_yaw_valid = false;
	float presentation_yaw = 0.0f, mapping_yaw = 0.0f;
	const qboolean roomscale_accepted = pending &&
		VR_InputRoomscaleCommandAccepted (pending->vr_roomscalemove);

	VR_InputClearPendingAkimboRecord (pending);
	if (!pending || !VR_InputAkimboGameplayAccepted (frame) ||
		!VR_InputSelectedAkimboModel (&model, &modelindex, &recipe) ||
		!VR_InputAkimboHandDevicesAccepted (frame))
		return;
	shared_pair_collision = VR_InputAkimboRecipeIsBerserk (recipe, model);
	collision_context = VR_WeaponCollisionAuthorized () &&
		V_AkimboRecipeUsesPairedCollision (recipe->source) &&
		cls.state == ca_connected && cls.signon == SIGNONS && !cls.demoplayback &&
		!cl.paused && key_dest == key_game && !cl.intermission &&
		cl.stats[STAT_HEALTH] > 0 && cl.worldmodel && !cl.worldmodel->needload &&
		cl.entities && cl.viewentity > 0 && cl.viewentity < cl.num_entities &&
		frame->focused && frame->should_render &&
		frame->devices[0].valid && frame->devices[0].tracked;
	if (collision_context)
	{
		vec3_t torso_offset;
		float head_height;
		if (R_TrackedHeadBodyOffset (torso_offset) &&
			R_TrackedHeadEyeHeight (cl.stats[STAT_VIEWHEIGHT], &head_height))
		{
			VectorAdd (cl.entities[cl.viewentity].origin, torso_offset,
				collision_torso);
			collision_torso[2] += head_height;
			collision_torso_valid = true;
		}
	}

	for (hand = 0; hand < 2; ++hand)
	{
		vec3_t grip, model_angles, local_anchor;
		if (!V_TrackedHandBodyOffset (hand, grip) ||
			!V_TrackedMovementAngles (VR_MOVEMENT_MODE_FOLLOW_HAND, hand,
				physical_angles[hand]) ||
			!V_AkimboModelAngles (model->name, hand,
				physical_angles[hand], model_angles) ||
			!V_AkimboTransformAnchor (hand, model_angles, local_anchor))
			return;

		for (int axis = 0; axis < 3; ++axis)
			muzzle[hand][axis] = grip[axis] + local_anchor[axis] -
				(roomscale_accepted ? pending->vr_roomscalemove[axis] : 0.0f);
		if (shared_pair_collision && collision_context)
		{
			vec3_t render_delta, body_delta;
			V_AkimboPairCollisionOffset (hand, render_delta);
			if (render_delta[0] != 0.0f || render_delta[1] != 0.0f ||
				render_delta[2] != 0.0f)
			{
				if (!collision_yaw_valid)
				{
					if (!V_TrackedPresentationYaw (&presentation_yaw) ||
						!V_TrackedMappingYaw (&mapping_yaw))
						return;
					collision_yaw_valid = true;
				}
				if (!VR_InputRenderOffsetToBody (render_delta, presentation_yaw,
					mapping_yaw, body_delta))
					return;
				VectorAdd (muzzle[hand], body_delta, muzzle[hand]);
			}
		}
		else if (collision_context && collision_torso_valid)
		{
			vec3_t world_grip, tip, delta;
			VectorAdd (cl.entities[cl.viewentity].origin, grip, world_grip);
			VectorAdd (world_grip, local_anchor, tip);
			if (!CL_ResolveWeaponCollision (collision_torso, world_grip,
					world_grip, tip, delta))
				return; /* Do not send an unresolved off-hand muzzle. */
			VectorAdd (muzzle[hand], delta, muzzle[hand]);
		}
		if (!VR_InputWireVec (muzzle[hand]) ||
			!VR_InputWireVec (physical_angles[hand]))
			return;
	}

	memset (&vr_input_pending_akimbo_identity, 0,
		sizeof (vr_input_pending_akimbo_identity));
	vr_input_pending_akimbo_identity.sample_id = frame->sample_id;
	vr_input_pending_akimbo_identity.model = model;
	vr_input_pending_akimbo_identity.recipe = recipe;
	vr_input_pending_akimbo_identity.modelindex = modelindex;
	vr_input_pending_akimbo_identity.weapon = cl.stats[STAT_ACTIVEWEAPON];
	vr_input_pending_akimbo_identity.reset_generation =
		vr_input_reset_generation;
	for (hand = 0; hand < 2; ++hand)
	{
		const vrxr_device_t *device = &frame->devices[hand + 1];
		vr_input_pending_akimbo_identity.hands[hand].role =
			vr_input_hands[hand].role;
		vr_input_pending_akimbo_identity.hands[hand].profile =
			vr_input_hands[hand].profile;
		vr_input_pending_akimbo_identity.hands[hand].device_hand =
			device->hand;
		memcpy (vr_input_pending_akimbo_identity.hands[hand].serial,
			device->serial, sizeof (device->serial));
		VectorCopy (muzzle[hand], pending->vr_akimbo_muzzle[hand]);
		VectorCopy (physical_angles[hand], pending->vr_akimbo_angles[hand]);
	}
	pending->vr_akimbo_berserk =
		VR_InputAkimboRecipeIsBerserk (recipe, model);
	vr_input_pending_akimbo_identity.valid = true;
	pending->vr_akimbo_active = true;
}

static qboolean VR_InputPendingAkimboAccepted (const usercmd_t *pending,
	const vrxr_frame_t *frame)
{
	qmodel_t *model;
	const mod_akimbo_pair_recipe_t *recipe;
	int modelindex, hand;

	if (!pending || !pending->vr_akimbo_active ||
		!vr_input_pending_akimbo_identity.valid ||
		!VR_InputAkimboGameplayAccepted (frame) ||
		!VR_InputSelectedAkimboModel (&model, &modelindex, &recipe) ||
		!pending->vr_active || !pending->vr_handpos_relative ||
		!VR_InputWireVec (pending->vr_handpos) ||
		vr_input_pending_akimbo_identity.sample_id != frame->sample_id ||
		vr_input_pending_akimbo_identity.reset_generation !=
			vr_input_reset_generation ||
		vr_input_pending_akimbo_identity.modelindex != modelindex ||
		vr_input_pending_akimbo_identity.model != model ||
		vr_input_pending_akimbo_identity.recipe != recipe ||
		vr_input_pending_akimbo_identity.weapon != cl.stats[STAT_ACTIVEWEAPON] ||
		!VR_InputWireVec (pending->vr_akimbo_muzzle[0]) ||
		!VR_InputWireVec (pending->vr_akimbo_muzzle[1]) ||
		!VR_InputWireVec (pending->vr_akimbo_angles[0]) ||
		!VR_InputWireVec (pending->vr_akimbo_angles[1]) ||
		!VR_InputAkimboHandDevicesAccepted (frame))
		return false;
	if (VR_InputAkimboRecipeIsBerserk (recipe, model) !=
		(pending->vr_akimbo_berserk != false))
		return false;

	for (hand = 0; hand < 2; ++hand)
	{
		const vrxr_device_t *device = &frame->devices[hand + 1];
		if (vr_input_pending_akimbo_identity.hands[hand].role !=
				vr_input_hands[hand].role ||
			vr_input_pending_akimbo_identity.hands[hand].profile !=
				vr_input_hands[hand].profile ||
			vr_input_pending_akimbo_identity.hands[hand].device_hand !=
				device->hand ||
			memcmp (vr_input_pending_akimbo_identity.hands[hand].serial,
				device->serial, sizeof (device->serial)) != 0)
			return false;
	}
	return true;
}

/* Final post-CSQC filter; independent of command angles/movement and of
 * CSQC's contact mutation. Current recipe/tracking and the pending owner must
 * still authorize the immersive gesture. */
qboolean VR_InputSuppressBonkAttack (const usercmd_t *cmd)
{
	return cmd && VR_InputBonkPhysicalAllowed () &&
		VR_InputPendingContactAccepted (&cl.pendingcmd, GL_OpenXRFrame (), false);
}

qboolean VR_InputSuppressHrotAttack (const usercmd_t *cmd)
{
	return cmd && !cmd->impulse && VR_InputHrotOffered () &&
		(cmd->vr_contact.flags & VR_WEAPON_CONTACT_IMMERSIVE_MELEE) &&
		VR_InputPendingContactAccepted (&cl.pendingcmd, GL_OpenXRFrame (), false);
}

qboolean VR_InputSuppressProfileMeleeAttack (usercmd_t *cmd)
{
	const vrxr_frame_t *frame = GL_OpenXRFrame ();
	const int profile = cl.vr_weapon_contact_profile;
	qboolean pair;
	if (!cmd || !(cmd->vr_contact.flags & VR_WEAPON_CONTACT_IMMERSIVE_MELEE) ||
		(profile != VR_WEAPON_CONTACT_PROFILE_QBJ3 &&
		 profile != VR_WEAPON_CONTACT_PROFILE_ENYO &&
		 profile != VR_WEAPON_CONTACT_PROFILE_DWELL))
		return false;
	pair = cmd->vr_akimbo_active && cmd->vr_akimbo_berserk &&
		VR_InputPendingAkimboAccepted (&cl.pendingcmd, frame);
	if (cmd->impulse || !VR_InputPhysicalMeleeAllowed () ||
		memcmp (&cmd->vr_contact, &cl.pendingcmd.vr_contact, sizeof (cmd->vr_contact)) ||
		!VR_InputPendingContactAccepted (&cl.pendingcmd, frame, pair))
	{
		memset (&cmd->vr_contact, 0, sizeof (cmd->vr_contact));
		return false;
	}
	if (pair)
		cmd->buttons &= ~(1u << 4);
	return true;
}

static qboolean VR_InputPrepareBerserkAkimboContact (usercmd_t *pending,
	const vrxr_frame_t *frame, int dominant)
{
	vr_weapon_contact_t contact;
	qmodel_t *model;
	const mod_akimbo_pair_recipe_t *recipe;
	const int modelindex = cl.stats[STAT_WEAPON];
	const int weapon = cl.stats[STAT_ACTIVEWEAPON];
	const aliashdr_t *geometry;
	qboolean dwell_pair;
	float presentation_yaw, mapping_yaw, units_per_metre;

	if (!VR_InputPhysicalMeleeAllowed () ||
		!pending || !frame || !frame->sample_id || frame->reference_changed ||
		dominant < 0 || dominant > 1 ||
		vr_input_contact_discontinuity ||
		VR_WeaponMenu_IsOpenVR () || VR_WeaponCalibrationAdjustActive () ||
		!VR_InputControllerAim () || cl.stats[STAT_HEALTH] <= 0 ||
		!VR_InputSelectedAkimboModel (&model, NULL, &recipe) ||
		!VR_InputAkimboMeleeAuthorized (recipe, model) ||
		!VR_InputPendingAkimboAccepted (pending, frame) ||
		!VR_InputAkimboHandDevicesAccepted (frame) ||
		!frame->devices[0].valid || !frame->devices[0].tracked ||
		frame->devices[0].kind != VRXR_DEVICE_HEAD ||
		frame->devices[0].hand != -1 || modelindex < 1 ||
		modelindex >= MAX_MODELS || weapon < 0 ||
		weapon > (int)VR_INPUT_WIRE_MAX ||
		!V_TrackedPresentationYaw (&presentation_yaw) ||
		!V_TrackedMappingYaw (&mapping_yaw))
		return false;
	dwell_pair = VR_InputAkimboRecipeIsDwell (recipe, model);

	geometry = (const aliashdr_t *)model->extradata[PV_QUAKE1];
	if (!geometry || model != cl.viewent.model ||
		modelindex != cl.stats[STAT_WEAPON] ||
		vr_input_pending_akimbo_identity.sample_id != frame->sample_id ||
		vr_input_pending_akimbo_identity.model != model ||
		vr_input_pending_akimbo_identity.recipe != recipe ||
		!V_AkimboPairReady ())
		return false;

	units_per_metre = V_VRUnitsPerMetre ();
	if (!isfinite (units_per_metre) || units_per_metre <= 0.0f)
		return false;

	memset (&contact, 0, sizeof (contact));
	contact.flags = VR_WEAPON_CONTACT_LEFT_VALID |
		VR_WEAPON_CONTACT_RIGHT_VALID | VR_WEAPON_CONTACT_IMMERSIVE_MELEE;
	contact.modelindex = modelindex;
	contact.weapon = (float)weapon;
	for (int hand = 0; hand < 2; ++hand)
	{
		vrxr_device_t controller;
		const vrxr_device_t *device = &controller;
		vec3_t grip, hand_angles, model_angles;
		vec3_t render_base = {0.0f, 0.0f, 0.0f}, render_tip;
		vec3_t body_base, body_tip;
		float base_speed, tip_speed;
		if (!VR_LocomotionControllerDevice (frame, hand, &controller) ||
			!VR_InputHandAccepted (frame, hand) || !device->valid ||
			!device->tracked || device->kind != VRXR_DEVICE_HAND ||
			device->hand != hand ||
			!V_TrackedHandBodyOffset (hand, grip) ||
			!V_TrackedPresentationHandAngles (hand, hand_angles) ||
			!V_AkimboModelAngles (model->name, hand, hand_angles, model_angles) ||
			!(dwell_pair ? V_AkimboDwellEdgeOffsets (hand, model_angles,
				render_base, render_tip) :
				V_AkimboTransformAnchor (hand, model_angles, render_tip)) ||
			!VR_InputRenderOffsetToBody (render_base, presentation_yaw,
				mapping_yaw, body_base) ||
			!VR_InputRenderOffsetToBody (render_tip, presentation_yaw,
				mapping_yaw, body_tip))
			return false;

		/* Physical sweep endpoints and effort both use the raw tracked edge;
		 * the paired presentation offset belongs only to the visible model. */
		if (!VR_InputContactPointSpeed (device, body_base, mapping_yaw,
			units_per_metre, &base_speed) ||
			!VR_InputContactPointSpeed (device, body_tip, mapping_yaw,
			units_per_metre, &tip_speed) ||
			!VR_InputPhysicalEdgeWithinBounds (grip, body_base, body_tip))
			return false;

		VectorCopy (grip, contact.grip[hand]);
		VectorAdd (grip, body_base, contact.base[hand]);
		VectorAdd (grip, body_tip, contact.tip[hand]);
		contact.speed[hand] = base_speed > tip_speed ? base_speed : tip_speed;
	}
	if (!VR_InputContactIsValid (&contact))
		return false;

	pending->vr_contact = contact;
	vr_input_pending_contact_identity.sample_id = frame->sample_id;
	vr_input_pending_contact_identity.model = model;
	vr_input_pending_contact_identity.modelindex = modelindex;
	vr_input_pending_contact_identity.weapon = weapon;
	vr_input_pending_contact_identity.hand = dominant;
	vr_input_pending_contact_identity.role = vr_input_hands[dominant].role;
	vr_input_pending_contact_identity.profile = vr_input_hands[dominant].profile;
	vr_input_pending_contact_identity.device_hand =
		frame->devices[dominant + 1].hand;
	vr_input_pending_contact_identity.skin = cl.viewent.skinnum;
	vr_input_pending_contact_identity.geometry = geometry;
	vr_input_pending_contact_identity.reset_generation =
		vr_input_reset_generation;
	strncpy (vr_input_pending_contact_identity.model_name, model->name,
		sizeof (vr_input_pending_contact_identity.model_name) - 1);
	vr_input_pending_contact_identity.model_name[
		sizeof (vr_input_pending_contact_identity.model_name) - 1] = '\0';
	memcpy (vr_input_pending_contact_identity.serial,
		frame->devices[dominant + 1].serial,
		sizeof (vr_input_pending_contact_identity.serial));
	return true;
}

static void VR_InputPreparePrivatePose (usercmd_t *pending, int dominant,
	qboolean dominant_accepted)
{
	const vrxr_frame_t *frame = GL_OpenXRFrame ();
	vec3_t grip, hand_angles, local_muzzle, world_muzzle, raw_world_muzzle, relative;
	vec3_t melee_body_base, melee_body_tip;
	qmodel_t *contact_model = NULL;
	qmodel_t *axe_model = NULL;
	aliashdr_t *axe_geometry = NULL;
	stockaxe_edge_t axe_edge;
	int contact_modelindex = 0;
	int axe_modelindex = 0, axe_skin = -1;
	qboolean axe_candidate, held_candidate, melee_edge_valid = false;
	float melee_mapping_yaw = 0.0f;
	const qboolean roomscale_accepted =
		VR_InputRoomscaleCommandAccepted (pending->vr_roomscalemove);

	if (cl.protocol_qsvr != QSVR_PROTOCOL_PINNED ||
		!VR_InputControllerAim () || !dominant_accepted ||
		dominant < 0 || dominant > 1)
		return;

	VR_InputPrepareAkimboPair (pending, frame);
	if (pending->vr_akimbo_active)
	{
		VectorCopy (pending->vr_akimbo_muzzle[dominant], pending->vr_handpos);
		VectorCopy (pending->vr_akimbo_angles[dominant], pending->vr_handrot);
		pending->vr_handpos_relative = true;
		pending->vr_active = true;
		if (frame && vr_input_pending_akimbo_identity.valid &&
			vr_input_pending_akimbo_identity.sample_id == frame->sample_id &&
			VR_InputAkimboRecipeIsBerserk (
				vr_input_pending_akimbo_identity.recipe,
				vr_input_pending_akimbo_identity.model) &&
			V_AkimboPairReady ())
		{
			if (vr_input_contact_discontinuity)
			{
				/* This inactive command resets contact history before the pair
				 * path returns, so the next sample cannot bridge a yaw rebase. */
				VR_InputClearPendingContactRecord (pending);
			}
			else
				(void)VR_InputPrepareBerserkAkimboContact (pending, frame,
					dominant);
		}
		return;
	}

	if (!V_TrackedHandBodyOffset (dominant, grip) ||
		!V_TrackedMovementAngles (VR_MOVEMENT_MODE_FOLLOW_HAND, dominant, hand_angles) ||
		!VR_WeaponCalibrationCurrentMuzzle (local_muzzle) ||
		!VR_LocomotionMuzzleOffsetToWorld (local_muzzle, hand_angles,
			vr_gunmodelscale.value, vr_gunmodelpitch.value,
			dominant == 0, world_muzzle))
		return;
	VectorCopy (world_muzzle, raw_world_muzzle);

	/* Exact blade admission is separate from the shared calibrated command pose. */
	axe_candidate = VR_InputMeleeAuthorized () &&
		VR_InputSelectedStockAxe (&axe_modelindex, &axe_model, &axe_skin,
			&axe_geometry, &axe_edge);
	held_candidate = !axe_candidate && VR_InputHeldMeleeAuthorized () &&
		VR_InputSelectedHeldMelee (&axe_modelindex, &axe_model,
			&axe_skin, &axe_geometry);
	if (axe_candidate || held_candidate)
	{
		float presentation_yaw;
		melee_edge_valid = V_TrackedPresentationYaw (&presentation_yaw) &&
			V_TrackedMappingYaw (&melee_mapping_yaw) &&
			VR_InputMeleeEdgeBodyOffsets (dominant, axe_geometry,
				held_candidate ? NULL : &axe_edge, held_candidate,
				presentation_yaw, melee_mapping_yaw,
				melee_body_base, melee_body_tip);
	}

	/* Correct the private command muzzle with either the raw calibrated shaft
	 * or an admitted melee edge. Calibration, rather than a stock filename,
	 * admits mod weapons here; ordinary contact remains stock-only. Never use
	 * a presentation collision offset for this solve. */
	{
		const int selected_modelindex = cl.stats[STAT_WEAPON];
		qmodel_t *selected_model = selected_modelindex > 0 &&
			selected_modelindex < MAX_MODELS ?
			cl.model_precache[selected_modelindex] : NULL;
		const qboolean stock_ranged =
			selected_model &&
			VR_WeaponCalibrationStockRangedViewmodel (selected_model->name);
		const qboolean calibrated_alias = selected_model &&
			!selected_model->needload && selected_model->type == mod_alias &&
			selected_model == cl.viewent.model;
		const qboolean collision_context = VR_WeaponCollisionAuthorized () &&
			cls.state == ca_connected && cls.signon == SIGNONS &&
			!cls.demoplayback && key_dest == key_game && !cl.intermission &&
			cl.stats[STAT_HEALTH] > 0 &&
			(stock_ranged || calibrated_alias || melee_edge_valid) &&
			cl.worldmodel && !cl.worldmodel->needload && cl.entities &&
			cl.viewentity > 0 && cl.viewentity < cl.num_entities && frame &&
			frame->focused && frame->should_render &&
			frame->devices[0].valid && frame->devices[0].tracked &&
			frame->devices[dominant + 1].valid &&
			frame->devices[dominant + 1].tracked &&
			VR_InputHandAccepted (frame, dominant);
		if (collision_context)
		{
			vec3_t torso_offset, torso, world_grip, base, tip, delta;
			vec3_t corrected_muzzle;
			float head_height;
			entity_t *player = &cl.entities[cl.viewentity];
			if (stock_ranged)
			{
				contact_modelindex = selected_modelindex;
				contact_model = selected_model;
			}
			if (R_TrackedHeadBodyOffset (torso_offset) &&
				R_TrackedHeadEyeHeight (cl.stats[STAT_VIEWHEIGHT], &head_height))
			{
				VectorAdd (player->origin, torso_offset, torso);
				torso[2] += head_height;
				VectorAdd (player->origin, grip, world_grip);
				if (melee_edge_valid)
				{
					VectorAdd (world_grip, melee_body_base, base);
					VectorAdd (world_grip, melee_body_tip, tip);
				}
				else
				{
					VectorCopy (world_grip, base);
					VectorAdd (world_grip, world_muzzle, tip);
				}
				if (CL_ResolveWeaponCollision (torso, world_grip, base, tip, delta))
				{
					/* Correct before applying the existing roomscale offset once. */
					VectorAdd (world_muzzle, delta, corrected_muzzle);
					VectorCopy (corrected_muzzle, world_muzzle);
				}
			}
		}
	}

	for (int i = 0; i < 3; ++i)
		relative[i] = grip[i] + world_muzzle[i] -
			(roomscale_accepted ? pending->vr_roomscalemove[i] : 0.0f);
	if (!VR_InputWireVec (relative) ||
		!isfinite (hand_angles[0]) || !isfinite (hand_angles[1]) ||
		!isfinite (hand_angles[2]))
		return;

	VectorCopy (relative, pending->vr_handpos);
	VectorCopy (hand_angles, pending->vr_handrot);
	pending->vr_handpos_relative = true;
	pending->vr_active = true;
	if (VR_WeaponCalibrationAdjustActive ())
	{
		VR_InputClearPendingContactRecord (pending);
		return;
	}
	if ((contact_model || axe_candidate || held_candidate) &&
		vr_input_contact_discontinuity)
	{
		/* An inactive contact in this accepted command resets the server's
		 * previous pose; the next physical sample starts a new sweep. */
		return;
	}
	if ((axe_candidate || held_candidate) && melee_edge_valid)
		VR_InputPrepareMeleeContact (pending, frame, dominant, grip,
			axe_modelindex, axe_model, axe_skin, axe_geometry,
			held_candidate ? NULL : &axe_edge, held_candidate,
			melee_body_base, melee_body_tip, melee_mapping_yaw);
	else if (contact_model)
		VR_InputPrepareCollisionContact (pending, GL_OpenXRFrame (), dominant,
			grip, raw_world_muzzle, contact_modelindex, contact_model);
}

static qboolean VR_InputCrosshairContextValid (void)
{
	const vrxr_frame_t *frame = GL_OpenXRFrame ();
	return frame && frame->should_render && VR_InputControllerAim () &&
		cls.state == ca_connected && cls.signon == SIGNONS &&
		!cls.demoplayback && !cl.intermission && cl.entities &&
		cl.viewentity > 0 && cl.viewentity < cl.num_entities;
}

static qboolean VR_InputCrosshairAimRayForHand (int physical_hand,
	qboolean paired, vec3_t start, vec3_t forward)
{
	vec3_t body_offset, hand_angles, local_muzzle, world_muzzle, right, up;
	vec3_t collision_origin, collision_offset;
	entity_t *view_player;

	if (physical_hand < 0 || physical_hand > 1 ||
		!V_TrackedPresentationHandBodyOffset (physical_hand, body_offset) ||
		!V_TrackedPresentationHandAngles (physical_hand, hand_angles))
		return false;

	view_player = &cl.entities[cl.viewentity];
	if (paired)
	{
		entity_t *pair = V_AkimboPairEntity (physical_hand);
		vec3_t anchor, raw_origin, raw_angles, render_delta;
		/* The rendered fist may have animation palm compensation. Aiming uses
		 * the tracked grip and the same fixed anchor as the pair command. */
		if (!pair || !V_TrackedPresentationHandWorldPose (physical_hand,
			raw_origin, raw_angles) ||
			!V_AkimboTransformAnchor (physical_hand, pair->angles, anchor))
			return false;
		V_AkimboPairCollisionOffset (physical_hand, render_delta);
		VectorAdd (raw_origin, render_delta, start);
		VectorAdd (start, anchor, start);
	}
	else if (V_HeldMeleeEntity ())
	{
		entity_t *held = V_HeldMeleeEntity ();
		const int modelindex = cl.stats[STAT_WEAPON];
		if (modelindex < 1 || modelindex >= MAX_MODELS ||
			cl.viewent.model != cl.model_precache[modelindex] ||
			!VR_WeaponCalibrationCurrentMuzzle (local_muzzle) ||
			!VR_LocomotionMuzzleOffsetToWorld (local_muzzle, hand_angles,
				vr_gunmodelscale.value, vr_gunmodelpitch.value, physical_hand == 0,
				world_muzzle))
			return false;
		/* Held origin already includes the render stair and collision delta. */
		VectorAdd (held->origin, world_muzzle, start);
	}
	else
	{
		if (!VR_WeaponCalibrationCurrentMuzzle (local_muzzle) ||
			!VR_LocomotionMuzzleOffsetToWorld (local_muzzle, hand_angles,
				vr_gunmodelscale.value, vr_gunmodelpitch.value, physical_hand == 0,
				world_muzzle))
			return false;
		if (V_TrackedWeaponCollisionPresentation (collision_origin,
			collision_offset))
			/* The ordinary viewmodel owns this corrected origin. */
			VectorCopy (collision_origin, start);
		else
			VectorAdd (view_player->origin, body_offset, start);
		VectorAdd (start, world_muzzle, start);
	}
	AngleVectors (hand_angles, forward, right, up);
	for (int i = 0; i < 3; ++i)
		if (!isfinite (start[i]) || !isfinite (forward[i]))
			return false;
	return true;
}

qboolean VR_InputCrosshairAimRay (vec3_t start, vec3_t forward)
{
	if (!start || !forward || !VR_InputCrosshairContextValid ())
		return false;
	return VR_InputCrosshairAimRayForHand (VR_InputDominantPhysicalHand (),
		V_AkimboPairReady (), start, forward);
}

int VR_InputCrosshairAimRays (vec3_t starts[2], vec3_t forwards[2])
{
	if (!starts || !forwards || !VR_InputCrosshairContextValid ())
		return 0;
	if (V_AkimboPairReady ())
	{
		/* Both pointers use the exact prepared pair anchors and tracked
		 * hands used for firing. Publish neither if one pose is invalid. */
		for (int hand = 0; hand < 2; ++hand)
			if (!VR_InputCrosshairAimRayForHand (hand, true,
				starts[hand], forwards[hand]))
				return 0;
		return 2;
	}
	return VR_InputCrosshairAimRayForHand (VR_InputDominantPhysicalHand (),
		false, starts[0], forwards[0]) ? 1 : 0;
}

static qboolean VR_InputThrowController (const vrxr_frame_t *frame, int hand,
	vrxr_device_t *controller)
{
	int trigger_key;
	if (hand < 0 || hand > 1 || !VR_InputMotionContextAccepted (frame) ||
		!frame->sample_id || !frame->should_render || frame->reference_changed ||
		!frame->devices[0].tracked || !VR_InputHandAccepted (frame, hand) ||
		VR_WeaponMenu_IsOpenVR () || VR_WeaponCalibrationAdjustActive () ||
		CL_AngleLocked () || !VR_LocomotionControllerDevice (frame, hand, controller))
		return false;
	trigger_key = VR_InputBindingKey (K_RTRIGGER, &vr_input_context);
	return trigger_key && keybindings[trigger_key] &&
		!strcmp (keybindings[trigger_key], "+attack");
}

static qboolean VR_InputThrowOwnerMatches (const qmodel_t *model, int hand,
	const vrxr_device_t *controller)
{
	return model && model == vr_input_throw.model && hand == vr_input_throw.hand &&
		vr_input_throw.weapon == cl.stats[STAT_ACTIVEWEAPON] &&
		vr_input_throw.modelindex == cl.stats[STAT_WEAPON] &&
		vr_input_throw.profile == (int)cl.vr_weapon_contact_profile &&
		!memcmp (vr_input_throw.serial, controller->serial, sizeof (controller->serial));
}

static qboolean VR_InputThrowIntentValid (const vrxr_frame_t *frame)
{
	const int hand = VR_InputDominantPhysicalHand ();
	vrxr_device_t controller;
	double age;
	if (vr_input_throw.intent == VR_THROW_IDLE ||
		!VR_InputThrowController (frame, hand, &controller) ||
		!VR_InputThrowOwnerMatches (VR_InputThrowWeapon (), hand, &controller))
		return false;
	age = frame->sample_time_seconds - vr_input_throw.intent_time;
	return isfinite (age) && age >= 0.0 && age <= 0.10;
}

static void VR_InputPrepareThrow (const vrxr_frame_t *frame, int hand)
{
	const qmodel_t *model = VR_InputThrowWeapon ();
	vrxr_device_t controller;
	vr_throw_result_t result;
	vec3_t position, direction, controller_position, controller_step;
	double sample_delta;
	float yaw;

	if (!model || !VR_InputThrowController (frame, hand, &controller))
	{
		VR_InputResetThrow ();
		return;
	}
	if (!VR_InputThrowOwnerMatches (model, hand, &controller))
	{
		VR_InputResetThrow ();
		vr_input_throw.model = model;
		vr_input_throw.weapon = cl.stats[STAT_ACTIVEWEAPON];
		vr_input_throw.modelindex = cl.stats[STAT_WEAPON];
		vr_input_throw.hand = hand;
		vr_input_throw.profile = cl.vr_weapon_contact_profile;
		memcpy (vr_input_throw.serial, controller.serial, sizeof (controller.serial));
	}
	if (vr_input_throw.intent != VR_THROW_IDLE && !VR_InputThrowIntentValid (frame))
		vr_input_throw.intent = VR_THROW_IDLE;
	/* Work in physical metres relative to the head so translating both the
	 * body and hand does not turn an ordinary trigger release into a throw. */
	for (int axis = 0; axis < 3; axis++)
	{
		controller_position[axis] = controller.matrix[axis][3];
		position[axis] = controller_position[axis] - frame->devices[0].matrix[axis][3];
	}
	sample_delta = frame->sample_time_seconds - vr_input_throw.motion.sample_time;
	VectorSubtract (controller_position, vr_input_throw.last_controller, controller_step);
	if (!vr_input_throw.motion.sampled || sample_delta > 0)
		VectorCopy (controller_position, vr_input_throw.last_controller);
	result = VR_ThrowGestureUpdate (&vr_input_throw.motion,
		vr_input_hands[hand].trigger_down && vr_input_hands[hand].throw_trigger_captured,
		frame->sample_time_seconds, position, direction);
	if (result == VR_THROW_IDLE)
		return;
	vr_input_hands[hand].throw_trigger_captured = false;
	vr_input_throw.intent = VR_THROW_IDLE;
	if (result != VR_THROW_RELEASED_WITH_THROW ||
		DotProduct (controller_step, direction) < sample_delta * VR_THROW_MIN_STROKE_MPS ||
		!V_TrackedMappingYaw (&yaw) ||
		!V_TrackedHandBodyOffset (hand, vr_input_throw.grip) ||
		!VR_InputWireVec (vr_input_throw.grip) ||
		!VR_InputFBTMapTrackingVector (direction, yaw, 0.0f, vr_input_throw.direction))
		return;
	vr_input_throw.intent = result;
	vr_input_throw.intent_time = frame->sample_time_seconds;
}

void VR_InputFinalizeThrow (usercmd_t *cmd)
{
	const int hand = vr_input_throw.hand;
	if (vr_input_throw.intent != VR_THROW_RELEASED_WITH_THROW ||
		vr_input_contact_discontinuity)
		return;
	if (VR_InputThrowIntentValid (GL_OpenXRFrame ()) && cmd->vr_active &&
		cmd->vr_handpos_relative && !cmd->vr_akimbo_active && !cmd->impulse &&
		!(cmd->buttons & BUTTON_ATTACK))
	{
		memset (&cmd->vr_contact, 0, sizeof (cmd->vr_contact));
		cmd->vr_contact.flags = (1u << hand) | VR_WEAPON_CONTACT_THROW;
		cmd->vr_contact.modelindex = vr_input_throw.modelindex;
		cmd->vr_contact.weapon = (float)vr_input_throw.weapon;
		VectorCopy (vr_input_throw.grip, cmd->vr_contact.grip[hand]);
		VectorCopy (vr_input_throw.grip, cmd->vr_contact.base[hand]);
		VectorAdd (vr_input_throw.grip, vr_input_throw.direction, cmd->vr_contact.tip[hand]);
	}
	vr_input_throw.intent = VR_THROW_IDLE;
}

void VR_InputCommitContactContinuity (const usercmd_t *cmd)
{
	if (!cmd->vr_contact.flags)
		vr_input_contact_discontinuity = false;
}

void VR_InputMove (usercmd_t *pending)
{
	const vrxr_frame_t *frame = GL_OpenXRFrame ();
	const qboolean turn180 = vr_input_turn180_queued;
	const int mode = VR_InputMovementMode ();
	const int offhand = VR_InputPhysicalHandForRole (VR_INPUT_ROLE_LEFT);
	const int dominant = 1 - offhand;
	vrxr_input_t offhand_input, dominant_input;
	vec3_t selected_angles, command_angles, contribution;
	qboolean offhand_accepted, dominant_accepted, selected_valid = false;
	qboolean move_armed, turn_armed, mapping_valid, command_valid;
	const qboolean controller_aim = VR_InputControllerAim ();
	vec3_t mapped_head;

	(void)VR_InputCalibrationContactAdjustmentActive ();
	vr_input_turn180_queued = false;
	VR_InputClearPendingRecord (pending);
	if (!pending)
		return;
	VR_InputAccumulateRoomscaleMove (frame, pending);

	if (!VR_InputMotionContextAccepted (frame) || CL_AngleLocked ())
	{
		VR_InputResetThrow ();
		memset (vr_input_generic_melee, 0, sizeof (vr_input_generic_melee));
		VR_InputGateMovement (pending);
		VR_InputGateTurn ();
		vr_input_gorilla_discontinuity = true;
		return;
	}
	/* Weapon calibration compares the hand against a frozen world-space pose.
	 * Hold stick locomotion and turning while it runs; they rearm at neutral. */
	if (VR_WeaponCalibrationAdjustActive ())
	{
		VR_InputGateMovement (pending);
		VR_InputGateTurn ();
	}

	memcpy (&offhand_input, &frame->hands[offhand], sizeof (offhand_input));
	memcpy (&dominant_input, &frame->hands[dominant], sizeof (dominant_input));
	VR_InputFilterWheelPadAxes (&offhand_input, offhand);
	VR_InputFilterWheelPadAxes (&dominant_input, dominant);
	/* Continuous locomotion has its own stick-neutral gate. Holding grip
	 * after an XR interruption must not trap a centered movement stick in
	 * the independent button/trigger rearm gate. */
	offhand_accepted = VR_InputHandIdentityAccepted (frame, offhand) && VR_InputAxesFinite (&offhand_input);
	dominant_accepted = VR_InputHandAccepted (frame, dominant) && VR_InputAxesFinite (&dominant_input);

	// Tracking must be usable before neutral can rearm a motion channel.
	// Button navigation remains independent of grip/head pose loss.
	mapping_valid = V_TrackedMovementAngles (VR_MOVEMENT_MODE_FOLLOW_HEAD, offhand, mapped_head);
	selected_valid = mapping_valid && V_TrackedMovementAngles (mode, offhand, selected_angles);
	command_valid = selected_valid;
	if (controller_aim && mode == VR_MOVEMENT_MODE_RAW_INPUT)
		command_valid = mapping_valid && V_TrackedMovementAngles (VR_MOVEMENT_MODE_FOLLOW_HAND, dominant, command_angles);
	if (!offhand_accepted || !selected_valid || (controller_aim && !command_valid))
		VR_InputGateMovement (pending);
	if (!dominant_accepted || !mapping_valid)
		VR_InputGateTurn ();

	move_armed = offhand_accepted && selected_valid && (!controller_aim || command_valid) && !vr_input_move_wait_neutral;
	if (offhand_accepted && selected_valid && (!controller_aim || command_valid) &&
		vr_input_move_wait_neutral && VR_InputStickNeutral (&offhand_input))
		vr_input_move_wait_neutral = false;

	turn_armed = dominant_accepted && mapping_valid && !vr_input_turn_wait_neutral;
	if (dominant_accepted && mapping_valid && vr_input_turn_wait_neutral && VR_InputStickNeutral (&dominant_input))
		vr_input_turn_wait_neutral = false;

	// A fresh native command may come from a keyboard binding; unlike stick
	// turning it does not require a controller axis to be available.
	if (turn180 && mapping_valid && !VR_WeaponCalibrationAdjustActive () &&
		VR_InputFiniteCvar (&vr_180_snap_turn, 1.0f) != 0.0f)
	{
		if (!V_TurnTrackedYaw (-180.0f))
		{
			VR_InputGateTurn ();
			turn_armed = false;
		}
		else
		{
			vr_input_contact_discontinuity = true;
			vr_input_gorilla_discontinuity = true;
			VR_InputResetThrow ();
			memset (vr_input_generic_melee, 0, sizeof (vr_input_generic_melee));
		}
	}

	if (turn_armed)
	{
		const float yaw_move = VR_InputFilteredAxis (&dominant_input, 0, 0.0f);
		const float snap_turn = VR_InputFiniteCvar (&vr_snap_turn, 0.0f);

		if (snap_turn != 0.0f)
		{
			const int snap = yaw_move > 0.0f ? 1 : yaw_move < 0.0f ? -1 : 0;
			if (snap != vr_input_last_snap)
			{
				if (snap && !V_TurnTrackedYaw (-snap * snap_turn))
				{
					VR_InputGateTurn ();
					turn_armed = false;
				}
				else
				{
					if (snap)
					{
						vr_input_contact_discontinuity = true;
						vr_input_gorilla_discontinuity = true;
						VR_InputResetThrow ();
						memset (vr_input_generic_melee, 0, sizeof (vr_input_generic_melee));
					}
					vr_input_last_snap = snap;
				}
			}
		}
		else if (yaw_move != 0.0f)
		{
			const double delta = -(double)yaw_move * host_frametime * 100.0 *
				(double)VR_InputFiniteCvar (&vr_joystick_yaw_multi, 1.0f) *
				(double)VR_InputFiniteCvar (&vr_turn_speed, 2.0f);
			if (!isfinite (delta) || !V_TurnTrackedYaw ((float)delta))
			{
				VR_InputGateTurn ();
				turn_armed = false;
			}
		}
	}

	/* Capture mapped movement/command orientation only after local turning so
	 * this prepared command has one consistent post-turn basis. */
	selected_valid = mapping_valid && V_TrackedMovementAngles (mode, offhand, selected_angles);
	if (!selected_valid)
	{
		VR_InputGateMovement (pending);
		move_armed = false;
	}

	if (move_armed && selected_valid)
	{
		const float forward_axis = VR_InputFilteredAxis (&offhand_input, 1, 0.0f);
		const float side_axis = VR_InputFilteredAxis (&offhand_input, 0, 0.0f);
		float forward_speed = VR_InputFiniteCvar (&cl_forwardspeed, 200.0f);
		const float up_speed = VR_InputFiniteCvar (&cl_upspeed, 200.0f);
		const float movement_speed = VR_InputFiniteCvar (&vr_movement_speed, 1.0f);

		if (VR_InputFiniteCvar (&cl_desktop_vanilla_run, 1.0f) != 0.0f &&
			VR_InputFiniteCvar (&cl_alwaysrun, 1.0f) == 0.0f && forward_speed == 200.0f)
			forward_speed *= VR_InputFiniteCvar (&cl_movespeedkey, 2.0f);

		if (VR_LocomotionMove (mode, selected_angles, selected_angles,
			forward_axis, side_axis, forward_speed, up_speed, contribution))
		{
			for (int component = 0; component < 3; ++component)
				contribution[component] *= movement_speed;
			if ((in_speed.state & 1) ^ (VR_InputFiniteCvar (&cl_alwaysrun, 1.0f) != 0.0f))
				for (int component = 0; component < 3; ++component)
					contribution[component] *= VR_InputFiniteCvar (&cl_movespeedkey, 2.0f);
			if (VR_InputWireVec (contribution))
			{
				VectorCopy (contribution, pending->vr_pending_move);
				pending->vr_pending_move_valid = true;
			}
		}
	}

	if (controller_aim)
	{
		command_valid = false;
		if (mode == VR_MOVEMENT_MODE_RAW_INPUT)
		{
			command_valid = mapping_valid && V_TrackedMovementAngles (VR_MOVEMENT_MODE_FOLLOW_HAND, dominant, command_angles);
		}
		else if (selected_valid)
		{
			VectorCopy (selected_angles, command_angles);
			command_valid = true;
		}

		if (command_valid && isfinite (command_angles[PITCH]) && isfinite (command_angles[YAW]))
		{
			command_angles[PITCH] = fmodf (command_angles[PITCH], 360.f);
			command_angles[YAW] = fmodf (command_angles[YAW], 360.f);
			command_angles[ROLL] = 0.0f;
			VectorCopy (command_angles, pending->vr_pending_angles);
			pending->vr_pending_angles_valid = true;
		}
	}
	VR_InputPrepareGorillaSample (pending, frame);
	VR_InputPreparePrivatePose (pending, dominant, dominant_accepted);
	VR_InputPrepareThrow (frame, dominant);
	for (int hand = 0; hand < 2; ++hand)
		VR_InputPrepareGenericMelee (frame, hand);
	VR_InputRecordMeleeTrail ();
}

void VR_InputApplyPending (usercmd_t *cmd)
{
	const vrxr_frame_t *frame = GL_OpenXRFrame ();
	qboolean private_pose_accepted = false;
	qboolean akimbo_pose_accepted = false;
	vec3_t merged;

	(void)VR_InputCalibrationContactAdjustmentActive ();
	if (!cmd)
	{
		VR_InputClearPendingContactRecord (&cl.pendingcmd);
		VR_InputClearPendingAkimboRecord (&cl.pendingcmd);
		return;
	}
	memset (&cmd->vr_contact, 0, sizeof (cmd->vr_contact));
	cmd->vr_akimbo_active = false;
	cmd->vr_akimbo_berserk = false;
	memset (cmd->vr_akimbo_muzzle, 0, sizeof (cmd->vr_akimbo_muzzle));
	memset (cmd->vr_akimbo_angles, 0, sizeof (cmd->vr_akimbo_angles));
	if (CL_AngleLocked () || !VR_InputMotionContextAccepted (frame))
	{
		VR_InputClearPendingContactRecord (&cl.pendingcmd);
		VR_InputClearPendingAkimboRecord (&cl.pendingcmd);
		return;
	}
	if (VR_InputControllerAim () && VR_InputRoomscaleCommandAccepted (cl.pendingcmd.vr_roomscalemove))
		VectorCopy (cl.pendingcmd.vr_roomscalemove, cmd->vr_roomscalemove);
	if (cl.pendingcmd.vr_akimbo_active)
	{
		akimbo_pose_accepted = VR_InputPendingAkimboAccepted (&cl.pendingcmd, frame);
		if (!akimbo_pose_accepted)
		{
			/* The base private pose came from the dominant split-weapon muzzle.
			 * If this pair went stale, it is not an ordinary weapon muzzle. Keep
			 * movement, but suppress firing until a fresh pose is prepared. */
			cl.pendingcmd.vr_active = false;
			cl.pendingcmd.vr_handpos_relative = false;
			VectorCopy (vec3_origin, cl.pendingcmd.vr_handpos);
			VectorCopy (vec3_origin, cl.pendingcmd.vr_handrot);
			VR_InputClearPendingAkimboRecord (&cl.pendingcmd);
		}
	}
	if (cl.protocol_qsvr == QSVR_PROTOCOL_PINNED && cl.pendingcmd.vr_active &&
		cl.pendingcmd.vr_handpos_relative &&
		VR_InputWireVec (cl.pendingcmd.vr_handpos) &&
		isfinite (cl.pendingcmd.vr_handrot[0]) &&
		isfinite (cl.pendingcmd.vr_handrot[1]) &&
		isfinite (cl.pendingcmd.vr_handrot[2]))
	{
		VectorCopy (cl.pendingcmd.vr_handpos, cmd->vr_handpos);
		VectorCopy (cl.pendingcmd.vr_handrot, cmd->vr_handrot);
		cmd->vr_handpos_relative = true;
		cmd->vr_active = true;
		private_pose_accepted = true;
	}
	if (private_pose_accepted && akimbo_pose_accepted)
	{
		cmd->vr_akimbo_active = true;
		cmd->vr_akimbo_berserk = cl.pendingcmd.vr_akimbo_berserk;
		memcpy (cmd->vr_akimbo_muzzle, cl.pendingcmd.vr_akimbo_muzzle,
			sizeof (cmd->vr_akimbo_muzzle));
		memcpy (cmd->vr_akimbo_angles, cl.pendingcmd.vr_akimbo_angles,
			sizeof (cmd->vr_akimbo_angles));
	}
	else
		VR_InputClearPendingAkimboRecord (&cl.pendingcmd);
	if (private_pose_accepted &&
		VR_InputPendingContactAccepted (&cl.pendingcmd, frame,
			akimbo_pose_accepted))
		cmd->vr_contact = cl.pendingcmd.vr_contact;
	else
		VR_InputClearPendingContactRecord (&cl.pendingcmd);
	if (cl.pendingcmd.vr_gorilla.flags == VR_GORILLA_HANDS &&
		vr_gorilla.value && cl.vr_gorilla_supported && cl.vr_gorilla_allowed)
	{
		cmd->vr_gorilla = cl.pendingcmd.vr_gorilla;
		if (vr_input_gorilla_discontinuity)
			cmd->vr_gorilla.flags |= VR_GORILLA_RESET;
	}
	if (cl.pendingcmd.vr_pending_angles_valid &&
		isfinite (cl.pendingcmd.vr_pending_angles[PITCH]) &&
		isfinite (cl.pendingcmd.vr_pending_angles[YAW]) &&
		isfinite (cl.pendingcmd.vr_pending_angles[ROLL]))
		VectorCopy (cl.pendingcmd.vr_pending_angles, cmd->viewangles);

	if (!cl.pendingcmd.vr_pending_move_valid || !VR_InputWireVec (cl.pendingcmd.vr_pending_move))
		return;
	merged[0] = cmd->forwardmove + cl.pendingcmd.vr_pending_move[0];
	merged[1] = cmd->sidemove + cl.pendingcmd.vr_pending_move[1];
	merged[2] = cmd->upmove + cl.pendingcmd.vr_pending_move[2];
	if (!VR_InputWireVec (merged))
		return;
	cmd->forwardmove = merged[0];
	cmd->sidemove = merged[1];
	cmd->upmove = merged[2];
}

qboolean VR_InputSuppressUncalibratedAttack (const usercmd_t *cmd)
{
	/* A missing valid tracked grip/model pose must not turn controller-aim
	 * firing into an ordinary body-origin shot. A valid alias without an
	 * authored muzzle uses the grip itself. Dead players still need attack
	 * to request respawn through the normal button path. */
	const int index = cl.stats[STAT_WEAPON];
	if (cl.stats[STAT_ACTIVEWEAPON] == IT_AXE && index > 0 &&
		index < MAX_MODELS && Mod_HrotSickleSourceCRC (cl.model_precache[index]))
		return false; // The sickle can fall back to its native view-origin attack.
	return cmd && cl.protocol_qsvr == QSVR_PROTOCOL_PINNED &&
		V_TrackedSessionActive () && VR_InputControllerAim () &&
		cl.stats[STAT_HEALTH] > 0 &&
		(!cmd->vr_active || !cmd->vr_handpos_relative);
}

void VR_InputTestGorillaHands (usercmd_t *cmd)
{
	if (!cmd || !vr_gorilla_test_hands.value || !developer.value ||
		cmd->vr_gorilla.flags || !VR_GorillaActive ())
		return;
	memset (&cmd->vr_gorilla, 0, sizeof (cmd->vr_gorilla));
	cmd->vr_gorilla.flags = VR_GORILLA_HANDS;
	cmd->vr_gorilla.hand[0][1] = 10.0f;
	cmd->vr_gorilla.hand[1][1] = -10.0f;
	if (vr_gorilla_test_hands.value >= 2)
	{
		/* Knuckle-walk along +x: palms planted on the floor sweep back for
		 * 0.6s, then lift and swing forward for 0.4s. */
		const float t = (float)fmod (realtime, 1.0);
		float x, z, vx;
		if (t < 0.6f)
		{
			x = 20.0f - 40.0f * (t / 0.6f);
			z = -22.5f;
			vx = -40.0f / 0.6f;
		}
		else
		{
			x = -20.0f + 40.0f * ((t - 0.6f) / 0.4f);
			z = -10.0f;
			vx = 40.0f / 0.4f;
		}
		cmd->vr_gorilla.hand[0][0] = cmd->vr_gorilla.hand[1][0] = x;
		cmd->vr_gorilla.hand[0][2] = cmd->vr_gorilla.hand[1][2] = z;
		cmd->vr_gorilla.velocity[0][0] = cmd->vr_gorilla.velocity[1][0] = vx;
		return;
	}
	cmd->vr_gorilla.head[2] = 20.0f;
	cmd->vr_gorilla.hand[0][2] = cmd->vr_gorilla.hand[1][2] = -4.0f;
}

void VR_InputCommitGorillaCommand (const usercmd_t *cmd)
{
	if (cmd && (cmd->vr_gorilla.flags & VR_GORILLA_RESET))
		vr_input_gorilla_discontinuity = false;
}

/* Network recovery needs a fresh tracking baseline, while held analog input
 * remains usable just like held keyboard levels. Full focus/tracking loss
 * adds the stronger neutral-stick gate below. */
void VR_InputResetMotionContinuity (void)
{
	VR_InputResetThrow ();
	vr_input_native_melee_held = NULL;
	memset (vr_input_generic_melee, 0, sizeof (vr_input_generic_melee));
	VR_InputClearPendingRecord (&cl.pendingcmd);
	vr_input_contact_discontinuity = true;
	vr_input_gorilla_discontinuity = true;
	VectorCopy (vec3_origin, cl.pendingcmd.vr_roomscalemove);
	vr_input_roomscale_position_valid = false;
	vr_input_turn180_queued = false;
}

void VR_InputInvalidateMotion (void)
{
	VR_InputResetMotionContinuity ();
	vr_input_move_wait_neutral = true;
	vr_input_turn_wait_neutral = true;
	vr_input_last_snap = 0;
}

void VR_InputClear (void)
{
	VR_WeaponCalibrationAdjustCancel ();
	vr_input_adjust_trigger_suppressed = false;
	VR_InputFBTReset ();
	++vr_input_reset_generation;
	vr_input_roomscale_position_valid = false;
	memset (vr_input_emitted, 0, sizeof (vr_input_emitted));
	for (int hand = 0; hand < 2; ++hand)
	{
		memset (vr_input_hands[hand].owned, 0, sizeof (vr_input_hands[hand].owned));
		vr_input_hands[hand].trigger_down = false;
		vr_input_hands[hand].throw_trigger_captured = false;
		vr_input_hands[hand].menu_trigger_key = 0;
		vr_input_hands[hand].wait_neutral = true;
		vr_input_hands[hand].wheel_touch_wait_release = true;
	}
	vr_input_menu_panel_dispatch_epoch = vr_input_dispatch_epoch;
	vr_input_context_valid = false;
	VR_InputInvalidateMotion ();
}
