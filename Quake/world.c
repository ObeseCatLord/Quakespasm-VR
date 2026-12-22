/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2007-2008 Kristian Duske
Copyright (C) 2010-2014 QuakeSpasm developers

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
// world.c -- world query functions

#include "quakedef.h"
#include "pmove.h"
#include "coop_inventory_policy.h"
/* world.c defines its own legacy VectorNegate macro below. */
#undef VectorNegate

// FTE-opimized world queries

// QSS has an optimzed path for SV_RecursiveHullCheck if FTE extensions are available
// but it differs from other engines and sometimes entities are falling through
// the world at level start because being misplaced.
// In such case, disable it (0) to get the same behaviour as QuakeSpasm.
cvar_t sv_fte_recursivehullckeck = {"sv_fte_recursivehullckeck", "1", CVAR_NONE};

cvar_t sv_fte_createareanode = {"sv_fte_createareanode", "0", CVAR_NONE};

/*

entities never clip against themselves, or their owner

line of sight checks trace->crosscontent, but bullets don't

*/

typedef struct
{
	vec3_t		 boxmins, boxmaxs; // enclose the test object along entire move
	float		*mins, *maxs;	   // size of the moving object
	vec3_t		 mins2, maxs2;	   // size when clipping against mosnters
	float		*start, *end;
	trace_t		 trace;
	int			 type;
	unsigned int hitcontents; // content types to impact upon... (1<<-CONTENTS_FOO) bitmask
	edict_t		*passedict;
} moveclip_t;

static qboolean SV_MoveIgnoresEdict (const sv_ignore_edicts_t *ignore_edicts, edict_t *ent)
{
	int lo, hi;

	if (!ignore_edicts)
		return false;

	if (ignore_edicts->pusher == ent)
		return true;

	lo = 0;
	hi = ignore_edicts->num_riders - 1;
	while (lo <= hi)
	{
		const int	   mid = lo + (hi - lo) / 2;
		edict_t *const at = ignore_edicts->riders[mid];

		if (at == ent)
			return true;
		if (at < ent)
			lo = mid + 1;
		else
			hi = mid - 1;
	}

	return false;
}

static qboolean SV_BoxNodeInPVS (vec3_t mins, vec3_t maxs, byte *pvs, qmodel_t *worldmodel, mnode_t *node)
{
	mplane_t *splitplane;
	mleaf_t	 *leaf;
	int		  leafnum, sides;

	if (node->contents == CONTENTS_SOLID)
		return false;

	if (node->contents < 0)
	{
		leaf = (mleaf_t *)node;
		leafnum = leaf - worldmodel->leafs - 1;
		return pvs[leafnum >> 3] & (1 << (leafnum & 7));
	}

	splitplane = node->plane;
	sides = BOX_ON_PLANE_SIDE (mins, maxs, splitplane);

	if (sides & 1 && SV_BoxNodeInPVS (mins, maxs, pvs, worldmodel, node->children[0]))
		return true;

	if (sides & 2 && SV_BoxNodeInPVS (mins, maxs, pvs, worldmodel, node->children[1]))
		return true;

	return false;
}

qboolean SV_BoxInPVS (vec3_t mins, vec3_t maxs, byte *pvs, qmodel_t *worldmodel)
{
	return SV_BoxNodeInPVS (mins, maxs, pvs, worldmodel, worldmodel->nodes);
}

/*
===============================================================================

HULL BOXES

===============================================================================
*/

static hull_t	   box_hull;
static mclipnode_t box_clipnodes[6]; // johnfitz -- was dclipnode_t
static mplane_t	   box_planes[6];

/*
===================
SV_InitBoxHull

Set up the planes and clipnodes so that the six floats of a bounding box
can just be stored out and get a proper hull_t structure.
===================
*/
void SV_InitBoxHull (void)
{
	int i;
	int side;

	box_hull.clipnodes = box_clipnodes;
	box_hull.planes = box_planes;
	box_hull.firstclipnode = 0;
	box_hull.lastclipnode = 5;

	for (i = 0; i < 6; i++)
	{
		box_clipnodes[i].planenum = i;

		side = i & 1;

		box_clipnodes[i].children[side] = CONTENTS_EMPTY;
		if (i != 5)
			box_clipnodes[i].children[side ^ 1] = i + 1;
		else
			box_clipnodes[i].children[side ^ 1] = CONTENTS_SOLID;

		box_planes[i].type = i >> 1;
		box_planes[i].normal[i >> 1] = 1;
	}
}

/*
===================
SV_HullForBox

To keep everything totally uniform, bounding boxes are turned into small
BSP trees instead of being compared directly.
===================
*/
hull_t *SV_HullForBox (vec3_t mins, vec3_t maxs)
{
	box_planes[0].dist = maxs[0];
	box_planes[1].dist = mins[0];
	box_planes[2].dist = maxs[1];
	box_planes[3].dist = mins[1];
	box_planes[4].dist = maxs[2];
	box_planes[5].dist = mins[2];

	return &box_hull;
}

/*
================
SV_HullForEntity

Returns a hull that can be used for testing or clipping an object of mins/maxs
size.
Offset is filled in to contain the adjustment that must be added to the
testing object's origin to get a point to use with the returned hull.
================
*/
hull_t *SV_HullForEntity (edict_t *ent, vec3_t mins, vec3_t maxs, vec3_t offset)
{
	qmodel_t *model;
	vec3_t	  size;
	vec3_t	  hullmins, hullmaxs;
	hull_t	 *hull;

	// decide which clipping hull to use, based on the size
	if (ent->v.solid == SOLID_BSP)
	{ // explicit hulls in the BSP model
		if (ent->v.movetype != MOVETYPE_PUSH && !pr_checkextension.value)
			Con_Warning (
				"SOLID_BSP without MOVETYPE_PUSH (%s at %f %f %f)\n", PR_GetString (ent->v.classname), ent->v.origin[0], ent->v.origin[1], ent->v.origin[2]);

		model = qcvm->GetModel (ent->v.modelindex);

		if (!model || model->type != mod_brush)
		{
			Con_Warning (
				"SOLID_BSP with a non bsp model (%s at %f %f %f)\n", PR_GetString (ent->v.classname), ent->v.origin[0], ent->v.origin[1], ent->v.origin[2]);
			goto nohitmeshsupport;
		}

		VectorSubtract (maxs, mins, size);
		if (size[0] < 3)
			hull = &model->hulls[0];
		else if (size[0] <= 32)
			hull = &model->hulls[1];
		else
			hull = &model->hulls[2];

		// calculate an offset value to center the origin
		VectorSubtract (hull->clip_mins, mins, offset);
		VectorAdd (offset, ent->v.origin, offset);
	}
	else
	{ // create a temp hull from bounding box sizes
	nohitmeshsupport:
		VectorSubtract (ent->v.mins, maxs, hullmins);
		VectorSubtract (ent->v.maxs, mins, hullmaxs);
		hull = SV_HullForBox (hullmins, hullmaxs);

		VectorCopy (ent->v.origin, offset);
	}

	return hull;
}

/*
===============================================================================

ENTITY AREA CHECKING

===============================================================================
*/

/*
===============
SV_CreateAreaNode

===============
*/
areanode_t *SV_CreateAreaNode (int depth, vec3_t mins, vec3_t maxs)
{
	areanode_t *anode;
	vec3_t		size;
	vec3_t		mins1, maxs1, mins2, maxs2;

	anode = &qcvm->areanodes[qcvm->numareanodes];
	qcvm->numareanodes++;

	ClearLink (&anode->trigger_edicts);
	ClearLink (&anode->solid_edicts);

	VectorSubtract (maxs, mins, size);
	if (size[0] > size[1])
		anode->axis = 0;
	else
		anode->axis = 1;

	bool max_depth_reached = false;

	if (pr_checkextension.value && sv_fte_createareanode.value > 0.0f)
	{
		// vso - vkQuake variant : hard to trigger some events, ex. opening Gold Door in https://www.quaddicted.com/filebase/hhouse.zip ?
		// But a perceptible performance gain in big maps, so keep it.
		// controlled by sv_fte_createareanode.
		max_depth_reached = (depth == MAX_AREA_DEPTH || size[anode->axis] < 500);
	}
	else
	{
		max_depth_reached = (depth == VANILLA_AREA_DEPTH);
	}

	if (max_depth_reached)
	{
		anode->axis = -1;
		anode->children[0] = anode->children[1] = NULL;
		return anode;
	}

	anode->dist = 0.5 * (maxs[anode->axis] + mins[anode->axis]);
	VectorCopy (mins, mins1);
	VectorCopy (mins, mins2);
	VectorCopy (maxs, maxs1);
	VectorCopy (maxs, maxs2);

	maxs1[anode->axis] = mins2[anode->axis] = anode->dist;

	anode->children[0] = SV_CreateAreaNode (depth + 1, mins2, maxs2);
	anode->children[1] = SV_CreateAreaNode (depth + 1, mins1, maxs1);

	return anode;
}

/*
===============
SV_ClearWorld

===============
*/
void SV_ClearWorld (void)
{
	SV_InitBoxHull ();

	memset (qcvm->areanodes, 0, sizeof (qcvm->areanodes));
	qcvm->numareanodes = 0;
	SV_CreateAreaNode (0, qcvm->worldmodel->mins, qcvm->worldmodel->maxs);
}

/*
===============
SV_UnlinkEdict

===============
*/
void SV_UnlinkEdict (edict_t *ent)
{
	if (!ent->area.prev)
		return; // not linked in anywhere
	RemoveLink (&ent->area);
	ent->area.prev = ent->area.next = NULL;
}

/*
====================
SV_AreaTriggerEdicts

Spike -- just builds a list of entities (as edict nums uint16_t) within the area, rather than walking
them and risking the list getting corrupt.
====================
*/
static qboolean SV_AreaTriggerEdicts (edict_t *ent, areanode_t *node,
	const vec3_t mins, const vec3_t maxs, uint16_t *list, int *listcount,
	const int listspace, sv_trigger_predicate_t predicate)
{
	link_t	*l, *next;
	edict_t *touch;

	// touch linked edicts
	for (l = node->trigger_edicts.next; l != &node->trigger_edicts; l = next)
	{
		next = l->next;
		touch = EDICT_FROM_AREA (l);
		if (touch == ent)
			continue;
		if (!touch->v.touch || touch->v.solid != SOLID_TRIGGER)
			continue;
		if (mins[0] > touch->v.absmax[0] || mins[1] > touch->v.absmax[1] || mins[2] > touch->v.absmax[2] ||
			maxs[0] < touch->v.absmin[0] || maxs[1] < touch->v.absmin[1] || maxs[2] < touch->v.absmin[2])
			continue;
		if (predicate)
		{
			if (predicate (touch))
				return true;
			continue;
		}

		if (*listcount == listspace)
			return false; // should never happen

		list[*listcount] = NUM_FOR_EDICT (touch);
		(*listcount)++;
	}

	// recurse down both sides
	if (node->axis == -1)
		return false;

	if (maxs[node->axis] > node->dist &&
		SV_AreaTriggerEdicts (ent, node->children[0], mins, maxs,
			list, listcount, listspace, predicate))
		return true;
	if (mins[node->axis] < node->dist &&
		SV_AreaTriggerEdicts (ent, node->children[1], mins, maxs,
			list, listcount, listspace, predicate))
		return true;

	return false;
}

qboolean SV_AnyMatchingTriggerOverlaps (const vec3_t mins, const vec3_t maxs,
	sv_trigger_predicate_t predicate)
{
	int i;

	if (!qcvm || qcvm != &sv.qcvm || !qcvm->edicts || qcvm->num_edicts <= 0 ||
		!qcvm->worldmodel || qcvm->worldmodel->needload ||
		qcvm->worldmodel->type != mod_brush || qcvm->numareanodes <= 0 ||
		qcvm->numareanodes > AREA_NODES || !mins || !maxs || !predicate)
		return true;

	for (i = 0; i < 3; i++)
		if (!isfinite (mins[i]) || !isfinite (maxs[i]) || mins[i] > maxs[i])
			return true;

	return SV_AreaTriggerEdicts (NULL, qcvm->areanodes, mins, maxs,
		NULL, NULL, 0, predicate);
}

static qboolean SV_IsActiveClientEdict (edict_t *ent)
{
	int entnum;

	/* This bookkeeping belongs to server players, never a similarly numbered
	 * CSQC edict passed through the shared world/trigger helpers. */
	if (qcvm != &sv.qcvm || !ent || ent->free)
		return false;

	entnum = NUM_FOR_EDICT (ent);
	if (entnum < 1 || entnum > svs.maxclients)
		return false;

	if (!svs.clients[entnum - 1].active || !svs.clients[entnum - 1].spawned ||
		svs.clients[entnum - 1].edict != ent)
		return false;

	return ((int)ent->v.flags & FL_CLIENT) != 0;
}

typedef struct
{
	edict_t		*trigger;
	float		until;
	qboolean	instant_occupancy;
} sv_recent_teleport_trigger_t;

/* Track one source per client: instant triggers may omit teleport_time, while
 * ordinary teleports keep the QC cooldown that their touch function set. */
static sv_recent_teleport_trigger_t sv_recent_teleport_triggers[MAX_SCOREBOARD];

static qboolean SV_IsTeleportTrigger (edict_t *touch)
{
	static dprograms_t *cached_progs;
	static unsigned short cached_crc;
	static func_t teleport_touch;
	dfunction_t *func;
	const char *classname;

	if (!touch || touch->free)
		return false;
	if (touch->v.classname)
	{
		classname = PR_GetString (touch->v.classname);
		if (classname &&
			(!q_strcasecmp (classname, "trigger_teleport") ||
			 !q_strcasecmp (classname, "trigger_instateleport")))
			return true;
	}

	if (cached_progs != qcvm->progs || cached_crc != qcvm->progscrc)
	{
		cached_progs = qcvm->progs;
		cached_crc = qcvm->progscrc;
		func = ED_FindFunction ("teleport_touch");
		teleport_touch = func ? (func_t)(func - qcvm->functions) : 0;
	}

	return teleport_touch && touch->v.touch == teleport_touch;
}

static qboolean SV_IsInstantTeleportTrigger (edict_t *touch)
{
	const char *classname;

	if (!touch || touch->free || !touch->v.classname)
		return false;
	classname = PR_GetString (touch->v.classname);
	return classname && !q_strcasecmp (classname, "trigger_instateleport");
}

static qboolean SV_ShouldSkipRecentTeleportTrigger (edict_t *touch, edict_t *ent)
{
	sv_recent_teleport_trigger_t *recent;
	int clientnum;

	if (!SV_IsActiveClientEdict (ent))
		return false;
	clientnum = NUM_FOR_EDICT (ent) - 1;
	if (clientnum < 0 || clientnum >= MAX_SCOREBOARD)
		return false;
	recent = &sv_recent_teleport_triggers[clientnum];
	if (!recent->trigger || recent->trigger->free)
	{
		memset (recent, 0, sizeof (*recent));
		return false;
	}
	if (recent->trigger != touch)
		return false;
	if (recent->instant_occupancy)
	{
		if (ent->v.health <= 0 || ent->v.deadflag != DEAD_NO)
		{
			memset (recent, 0, sizeof (*recent));
			return false;
		}
		return true;
	}
	if (recent->until <= qcvm->time || ent->v.teleport_time != recent->until)
	{
		memset (recent, 0, sizeof (*recent));
		return false;
	}
	return true;
}

static void SV_RecordRecentTeleportTrigger (edict_t *touch, edict_t *ent,
	const vec3_t origin_before, qboolean executed_teleport)
{
	sv_recent_teleport_trigger_t *recent;
	int clientnum;

	if (!executed_teleport || !SV_IsActiveClientEdict (ent) ||
		VectorCompare (ent->v.origin, origin_before))
		return;

	clientnum = NUM_FOR_EDICT (ent) - 1;
	if (clientnum < 0 || clientnum >= MAX_SCOREBOARD)
		return;
	/* This callback is an identified teleport and actually relocated the
	 * player. Tell private snapshot/replay ownership at this exact boundary;
	 * unrelated QuakeC setorigin adjustments must not become discontinuities. */
	SV_PrivatePlayerTeleported (ent, true);
	/* A one-shot trigger can remove itself in its callback. The relocation is
	 * still real, but there is no surviving source to suppress on re-entry. */
	if (touch->free)
		return;
	recent = &sv_recent_teleport_triggers[clientnum];
	recent->trigger = touch;
	if (SV_IsInstantTeleportTrigger (touch))
	{
		/* Some mods transport corpses; do not latch their source. */
		if (ent->v.health <= 0 || ent->v.deadflag != DEAD_NO)
		{
			memset (recent, 0, sizeof (*recent));
			return;
		}
		recent->until = 0;
		recent->instant_occupancy = true;
	}
	else if (ent->v.teleport_time > qcvm->time)
	{
		recent->until = ent->v.teleport_time;
		recent->instant_occupancy = false;
	}
	else
		memset (recent, 0, sizeof (*recent));
}

static void SV_ClearRecentTeleportTriggerIfExited (edict_t *ent,
	const uint16_t *list, int listcount)
{
	sv_recent_teleport_trigger_t *recent;
	int clientnum, i;

	if (!SV_IsActiveClientEdict (ent))
		return;
	clientnum = NUM_FOR_EDICT (ent) - 1;
	if (clientnum < 0 || clientnum >= MAX_SCOREBOARD)
		return;
	recent = &sv_recent_teleport_triggers[clientnum];
	if (!recent->instant_occupancy)
		return;
	if (!recent->trigger || recent->trigger->free || ent->v.health <= 0 ||
		ent->v.deadflag != DEAD_NO)
	{
		memset (recent, 0, sizeof (*recent));
		return;
	}
	for (i = 0; i < listcount; ++i)
		if (EDICT_NUM (list[i]) == recent->trigger)
			return;
	memset (recent, 0, sizeof (*recent));
}

static qboolean SV_IsTelefragClient (edict_t *ent)
{
	int num;

	if (!ent || ent->free || !((int)ent->v.flags & FL_CLIENT))
		return false;
	num = NUM_FOR_EDICT (ent);
	if (num < 1 || num > svs.maxclients)
		return false;
	/* PutClientInServer creates teledeath before signon reaches "begin". */
	return svs.clients[num - 1].active && svs.clients[num - 1].edict == ent;
}

qboolean SV_ShouldSuppressCoopTelefrag (edict_t *trigger, edict_t *other)
{
	const char *classname;
	edict_t *owner;

	if (!coop.value || !SV_CoopFeatureEnabled (&sv_coop_notelefrag, true))
		return false;
	if (!trigger || trigger->free || !SV_IsTelefragClient (other) ||
	    !trigger->v.classname)
		return false;

	classname = PR_GetString (trigger->v.classname);
	if (!classname || (q_strcasecmp (classname, "teledeath") &&
	                   q_strcasecmp (classname, "teledeath2")))
		return false;

	owner = PROG_TO_EDICT (trigger->v.owner);
	return owner != other && SV_IsTelefragClient (owner);
}

static qboolean SV_IsPointMove (moveclip_t *clip)
{
	return clip->mins[0] == clip->maxs[0] &&
		clip->mins[1] == clip->maxs[1] &&
		clip->mins[2] == clip->maxs[2];
}

static qboolean SV_ShouldSkipCoopPlayerPair (edict_t *first, edict_t *second)
{
	return coop.value && SV_CoopFeatureEnabled (&sv_coop_noplayerclip, true) &&
		SV_IsActiveClientEdict (first) && SV_IsActiveClientEdict (second);
}

static qboolean SV_ShouldSkipCoopPlayerClip (moveclip_t *clip, edict_t *touch)
{
	if (!clip->passedict || clip->type == MOVE_MISSILE || SV_IsPointMove (clip))
		return false;

	return SV_ShouldSkipCoopPlayerPair (clip->passedict, touch);
}


/* Co-op shared inventory and progression policy. */
static qboolean SV_IsCoopInventoryClient (edict_t *ent)
{
	int num;
	client_t *client;

	if (!ent || ent->free || !((int)ent->v.flags & FL_CLIENT))
		return false;
	num = NUM_FOR_EDICT(ent);
	if (num < 1 || num > svs.maxclients)
		return false;
	client = &svs.clients[num - 1];
	/* QC and trigger physics already run after spawn, before network begin.
	 * Track their accepted inventory transactions during that interval too;
	 * otherwise begin can overwrite a real pickup with an older team cache.
	 * Do not broaden the separate movement/teleport eligibility checks. */
	return client->active && client->edict == ent &&
		(client->spawned || client->knowntoqc);
}

static qboolean SV_IsDirectWeaponTouch (func_t touchfunc)
{
	static dprograms_t	*cached_progs;
	static unsigned short	cached_crc;
	static func_t		weapon_touch;
	dfunction_t			*func;

	if (cached_progs != qcvm->progs || cached_crc != qcvm->progscrc)
	{
		cached_progs = qcvm->progs;
		cached_crc = qcvm->progscrc;
		func = ED_FindFunction("weapon_touch");
		weapon_touch = func ? (func_t)(func - qcvm->functions) : 0;
	}

	return weapon_touch && touchfunc == weapon_touch;
}

#define SV_COOP_TARGET_FIELD_COUNT 5

static const char *sv_coop_target_fields[SV_COOP_TARGET_FIELD_COUNT] =
{
	"target", "killtarget", "target2", "target3", "target4"
};

typedef struct
{
	string_t values[SV_COOP_TARGET_FIELD_COUNT];
	qboolean has_any;
} sv_coop_target_state_t;

static string_t SV_CoopTargetStringField (edict_t *ent, const char *name,
	eval_t **field)
{
	ddef_t *def;
	eval_t *value = NULL;

	if (field)
		*field = NULL;
	if (ent && !ent->free && (def = ED_FindField (name)) &&
		(def->type & ~DEF_SAVEGLOBAL) == ev_string)
		value = GetEdictFieldValue (ent, def->ofs);
	if (field)
		*field = value;
	if (!value || !value->string || !PR_GetString (value->string)[0])
		return 0;
	return value->string;
}

static void SV_CaptureCoopTargetState (edict_t *ent,
	sv_coop_target_state_t *state)
{
	memset (state, 0, sizeof (*state));
	for (int i = 0; i < SV_COOP_TARGET_FIELD_COUNT; ++i)
	{
		state->values[i] = SV_CoopTargetStringField (ent,
			sv_coop_target_fields[i], NULL);
		if (state->values[i])
			state->has_any = true;
	}
}

static qboolean SV_CoopTargetStateUnchanged (edict_t *ent,
	const sv_coop_target_state_t *state)
{
	for (int i = 0; i < SV_COOP_TARGET_FIELD_COUNT; ++i)
		if (SV_CoopTargetStringField (ent, sv_coop_target_fields[i], NULL) !=
			state->values[i])
			return false;
	return true;
}

static void SV_ClearMatchingCoopTargets (edict_t *ent,
	const sv_coop_target_state_t *state)
{
	for (int i = 0; ent && !ent->free && i < SV_COOP_TARGET_FIELD_COUNT; ++i)
	{
		eval_t *field;
		if (state->values[i] &&
			SV_CoopTargetStringField (ent, sv_coop_target_fields[i], &field) ==
				state->values[i] && field)
			field->string = 0;
	}
}

static qboolean SV_ClassnameMatchesList (const char *classname, const char *list)
{
	const char *p;
	size_t len;

	if (!classname || !classname[0] || !list || !list[0])
		return false;
	for (p = list; *p; p += len)
	{
		while (*p && ((unsigned char)*p <= ' ' || *p == ',' || *p == ';'))
			++p;
		if (!*p)
			break;
		for (len = 0; p[len] && (unsigned char)p[len] > ' ' &&
			p[len] != ',' && p[len] != ';'; ++len)
			;
		if (strlen (classname) == len && !q_strncasecmp (classname, p, len))
			return true;
	}
	return false;
}

static qboolean SV_IsCoopWeaponTargetFixCandidate (edict_t *pickup,
	edict_t *player)
{
	const char *classname;
	qboolean custom_touch;

	if (!coop.value || !SV_CoopFeatureEnabled (&sv_coop_weapon_targetfix, true) ||
		!SV_IsCoopInventoryClient (player) || !pickup || pickup->free ||
		pickup->v.solid != SOLID_TRIGGER || !pickup->v.classname)
		return false;
	classname = PR_GetString (pickup->v.classname);
	if (!classname || q_strncasecmp (classname, "weapon_", 7))
		return false;
	custom_touch = isfinite (sv_coop_weapon_targetfix.value) &&
		sv_coop_weapon_targetfix.value >= 2.0f;
	return custom_touch || SV_IsDirectWeaponTouch (pickup->v.touch);
}

static qboolean SV_IsCoopPickupTargetFixCandidate (edict_t *pickup,
	edict_t *player)
{
	const char *classname;

	if (!coop.value || !sv_coop_pickup_targetfix.value ||
		!SV_IsCoopInventoryClient (player) || !pickup || pickup->free ||
		pickup->v.solid != SOLID_TRIGGER || !pickup->v.classname)
		return false;
	classname = PR_GetString (pickup->v.classname);
	if (!classname || !q_strncasecmp (classname, "weapon_", 7) ||
		(q_strncasecmp (classname, "item_", 5) &&
		 q_strncasecmp (classname, "ammo_", 5)))
		return false;
	return SV_ClassnameMatchesList (classname,
		sv_coop_pickup_targetfix_classes.string);
}

static void SV_LogCoopPickupTargets (edict_t *pickup, edict_t *player,
	const char *note)
{
	static double last_log_time;
	const char *classname, *target, *killtarget;

	if (!coop.value || !sv_coop_pickup_targetlog.value || !isfinite (qcvm->time) ||
		qcvm->time - last_log_time < 1.0 || !pickup || pickup->free ||
		!pickup->v.classname)
		return;
	classname = PR_GetString (pickup->v.classname);
	target = PR_GetString (SV_CoopTargetStringField (pickup, "target", NULL));
	killtarget = PR_GetString (SV_CoopTargetStringField (pickup, "killtarget", NULL));
	Con_Printf ("sv_coop_pickup_targetlog: %s %s after touch by %s target=\"%s\" killtarget=\"%s\"\n",
		classname ? classname : "pickup", note,
		player && player->v.netname ? PR_GetString (player->v.netname) : "client",
		target ? target : "", killtarget ? killtarget : "");
	last_log_time = qcvm->time;
}

static qboolean SV_IsAmmoClassname (const char *classname)
{
	return !q_strcasecmp (classname, "item_shells") ||
		!q_strcasecmp (classname, "item_spikes") ||
		!q_strcasecmp (classname, "item_rockets") ||
		!q_strcasecmp (classname, "item_cells") ||
		!q_strcasecmp (classname, "item_lava_spikes") ||
		!q_strcasecmp (classname, "item_multi_rockets") ||
		!q_strcasecmp (classname, "item_plasma");
}

typedef enum
{
	COOP_SUPPLY_UNKNOWN,
	COOP_SUPPLY_REGEN,
	COOP_SUPPLY_REMOVE,
	COOP_SUPPLY_ITEM_STATE
} sv_coop_supply_program_t;

typedef struct
{
	sv_coop_supply_program_t program;
	string_t classname, model;
	func_t touch, use, think;
	float nextthink;
	vec3_t origin;
} sv_coop_supply_touch_t;

static qboolean SV_IsArmorSupply (const char *classname)
{
	return !q_strcasecmp (classname, "item_armor1") ||
		!q_strcasecmp (classname, "item_armor2") ||
		!q_strcasecmp (classname, "item_armorInv") ||
		!q_strcasecmp (classname, "item_armor_shard") ||
		!q_strcasecmp (classname, "item_armor_light") ||
		!q_strcasecmp (classname, "item_armor_heavy");
}

static qboolean SV_IsSupplyClass (const char *classname)
{
	return SV_IsAmmoClassname (classname) || SV_IsArmorSupply (classname) ||
		!q_strcasecmp (classname, "item_health");
}

static const eval_t *SV_CoopSupplyField (edict_t *pickup, const char *name, int type)
{
	const ddef_t *def = ED_FindField (name);
	if (!def || (def->type & ~DEF_SAVEGLOBAL) != type)
		return NULL;
	return GetEdictFieldValue (pickup, def->ofs);
}

static qboolean SV_CoopSupplyHasProperties (edict_t *pickup, qboolean map_spawn)
{
	static const char *const links[] = {
		"targetname", "targetname2", "target", "target2", "target3", "target4",
		"killtarget", "movewith", "parent"
	};
	static const char *const policy[] = {
		"wait", "count", "ritem", "respawndelay", "respawncount",
		"respawn_count", "respawn_trig", "cost", "item_expired", "touchedvoid"
	};
	const eval_t *field;

	for (size_t i = 0; i < countof (links); ++i)
		if (SV_CoopTargetStringField (pickup, links[i], NULL))
			return true;
	for (size_t i = 0; i < countof (policy); ++i)
	{
		field = SV_CoopSupplyField (pickup, policy[i], ev_float);
		if (field && field->_float != 0)
			return true;
	}
	field = SV_CoopSupplyField (pickup, "progspawnlist", ev_string);
	if (field && *PR_GetString (field->string))
		return true;
	field = SV_CoopSupplyField (pickup, "progspawnlist", ev_entity);
	if (field && field->edict)
		return true;
	/* AD can fill in a default respawn_time when it initializes the pickup.
	 * Only its mapper-supplied value is evidence of a custom item policy. */
	field = SV_CoopSupplyField (pickup, "respawn_time", ev_float);
	return map_spawn && ((field && field->_float != 0) || *PR_GetString (pickup->v.message) ||
		*PR_GetString (pickup->v.model) || pickup->v.touch || pickup->v.use || pickup->v.think ||
		SV_CoopTargetStringField (pickup, "mdl", NULL));
}

static sv_coop_supply_program_t SV_CoopSupplyProgram (void);

static qboolean SV_CoopSupplyFlagsOrdinary (edict_t *pickup, const char *classname)
{
	int allowed = SPAWNFLAG_NOT_EASY | SPAWNFLAG_NOT_MEDIUM |
		SPAWNFLAG_NOT_HARD | SPAWNFLAG_NOT_DEATHMATCH;
	const float flags = pickup->v.spawnflags;

	/* Small health and large ammo boxes are standard. Megahealth uses its
	 * own native overheal/rotation rules. Other bits can control scripting. */
	if (!q_strcasecmp (classname, "item_health") || SV_IsAmmoClassname (classname))
		allowed |= 1;
	if (!isfinite (flags) || flags < 0 || flags > (allowed | 2) || flags != (int)flags)
		return false;
	/* A_LID is cosmetic on AD shell and nail boxes. item_respawn restores
	 * the attachment through the original native item state callback. */
	if (((int)flags & 2) && (!q_strcasecmp (classname, "item_shells") ||
		!q_strcasecmp (classname, "item_spikes")) &&
		SV_CoopSupplyProgram () == COOP_SUPPLY_ITEM_STATE)
		allowed |= 2;
	return !((int)flags & ~allowed);
}

qboolean SV_IsPlainCoopSupplyMapEntity (edict_t *pickup)
{
	const char *classname = PR_GetString (pickup->v.classname);
	return SV_IsSupplyClass (classname) &&
		SV_CoopSupplyFlagsOrdinary (pickup, classname) &&
		!SV_CoopSupplyHasProperties (pickup, true);
}

static sv_coop_supply_program_t SV_CoopSupplyProgram (void)
{
	static const struct
	{
		sv_coop_supply_program_t program;
		byte sha256[32];
	} programs[] = {
		/* Quake id1 1.06. */
		{COOP_SUPPLY_REGEN, {
			0xf9, 0xa2, 0xd6, 0x4e, 0x84, 0xa6, 0x53, 0x02,
			0x81, 0xc0, 0x16, 0xf1, 0xa5, 0x55, 0x79, 0x24,
			0x37, 0x0f, 0xdd, 0x9a, 0x1a, 0x10, 0xeb, 0x6e,
			0x78, 0x5d, 0x49, 0x13, 0x52, 0xff, 0xac, 0xf0}},
		/* Alkaline 1.2. */
		{COOP_SUPPLY_REGEN, {
			0x8c, 0x74, 0x25, 0xde, 0x5a, 0xc4, 0x4b, 0x26,
			0xf8, 0x3c, 0x3d, 0xbe, 0x30, 0x92, 0x9f, 0x08,
			0x47, 0xc0, 0x7d, 0x28, 0x4e, 0x92, 0xf7, 0xae,
			0x72, 0x65, 0x00, 0x90, 0x4c, 0xbd, 0x25, 0x37}},
		/* Quoth 2.x distributions. */
		{COOP_SUPPLY_REGEN, {
			0x02, 0x8e, 0xe9, 0x57, 0xdf, 0x11, 0xe1, 0x2c,
			0x26, 0xc6, 0xbb, 0x8b, 0xcf, 0x2f, 0x58, 0xe4,
			0xb0, 0x99, 0xa5, 0x97, 0x97, 0xb7, 0x8b, 0xee,
			0xbb, 0xce, 0x65, 0xa4, 0xf4, 0x1d, 0x4c, 0xc6}},
		{COOP_SUPPLY_REGEN, {
			0x98, 0x8a, 0xea, 0x92, 0x95, 0x97, 0x2e, 0x13,
			0xbc, 0x2b, 0x7c, 0xea, 0xbf, 0x2c, 0x72, 0xe4,
			0xed, 0xa5, 0xe3, 0xff, 0x09, 0x50, 0x90, 0x70,
			0x1b, 0xeb, 0x65, 0xf6, 0x97, 0x64, 0x7a, 0x96}},
		/* AD 1.80 and Peril 3.0. */
		{COOP_SUPPLY_ITEM_STATE, {
			0xf3, 0xc4, 0x21, 0x82, 0x16, 0xea, 0x0d, 0x3b,
			0x00, 0xdb, 0x35, 0xee, 0xf9, 0xe7, 0x29, 0x45,
			0xee, 0x66, 0x87, 0x00, 0x6b, 0x3e, 0x82, 0xc3,
			0x7e, 0xa2, 0xae, 0x33, 0xa0, 0xee, 0xa9, 0x22}},
		{COOP_SUPPLY_ITEM_STATE, {
			0x5e, 0x69, 0xfe, 0xce, 0x92, 0xfb, 0x43, 0x23,
			0x60, 0x9c, 0x8e, 0x12, 0x09, 0xa3, 0x9e, 0xec,
			0xf4, 0xf7, 0x0c, 0x31, 0x61, 0xae, 0x17, 0xbe,
			0xb5, 0x30, 0x63, 0xfe, 0x3e, 0x06, 0xc3, 0x40}},
		/* Mjolnir Keep program. */
		{COOP_SUPPLY_ITEM_STATE, {
			0x37, 0x78, 0x3b, 0x40, 0x19, 0x02, 0x7d, 0x2f,
			0xe2, 0x4f, 0x68, 0x69, 0x5a, 0x4a, 0x02, 0xeb,
			0xf0, 0xd7, 0xef, 0x24, 0x8a, 0x71, 0x82, 0xcc,
			0x0e, 0x9c, 0x31, 0x0a, 0xfc, 0x26, 0x11, 0x14}},
	};

	if (SV_QBJ3TwinNailgunProgramLoaded () || SV_HrotSickleProgramLoaded () ||
		SV_DwellBerserkAkimboProgramLoaded ())
		return COOP_SUPPLY_REMOVE;
	for (size_t i = 0; i < countof (programs); ++i)
		if (!memcmp (qcvm->progssha256, programs[i].sha256, sizeof (programs[i].sha256)))
			return programs[i].program;
	return COOP_SUPPLY_UNKNOWN;
}

static func_t SV_CoopSupplyFunction (const char *name)
{
	const dfunction_t *func = ED_FindFunction (name);
	if (!func || func->first_statement <= 0 ||
		func->first_statement >= qcvm->progs->numstatements || func->numparms)
		return 0;
	return (func_t)(func - qcvm->functions);
}

static qboolean SV_CoopSupplyEnabled (void)
{
	return coop.value && !deathmatch.value && !sv_coop_classic.value &&
		SV_CoopFeatureEnabled (&sv_coop_supply_respawn, true);
}

static qboolean SV_CoopSupplyModelMatches (edict_t *pickup,
	sv_coop_supply_program_t program, string_t model)
{
	const char *modelname = PR_GetString (model);
	const string_t stored = SV_CoopTargetStringField (pickup,
		program == COOP_SUPPLY_REMOVE ? "wad" : "mdl", NULL);
	return stored && *modelname && !strcmp (PR_GetString (stored), modelname);
}

static void SV_CaptureCoopSupply (edict_t *pickup, edict_t *player,
	sv_coop_supply_touch_t *before)
{
	const char *classname, *callback;
	sv_coop_supply_program_t program;
	func_t touch;
	int modelindex;

	memset (before, 0, sizeof (*before));
	if (!pickup->coop_plain_supply || !SV_CoopSupplyEnabled () ||
		!SV_IsCoopInventoryClient (player) || pickup->v.owner ||
		!pickup->v.model || !isfinite (pickup->v.modelindex) ||
		pickup->v.modelindex < 1 || pickup->v.modelindex >= MAX_MODELS)
		return;
	classname = PR_GetString (pickup->v.classname);
	if (!SV_IsSupplyClass (classname) || !SV_CoopSupplyFlagsOrdinary (pickup, classname) ||
		SV_CoopSupplyHasProperties (pickup, false))
		return;
	modelindex = (int)pickup->v.modelindex;
	if (modelindex != pickup->v.modelindex || !sv.model_precache[modelindex] ||
		strcmp (sv.model_precache[modelindex], PR_GetString (pickup->v.model)))
		return;
	program = SV_CoopSupplyProgram ();
	if (program == COOP_SUPPLY_UNKNOWN && !SV_IsAmmoClassname (classname))
		return;
	callback = SV_IsAmmoClassname (classname) ? "ammo_touch" :
		SV_IsArmorSupply (classname) ? "armor_touch" : "health_touch";
	if (program == COOP_SUPPLY_ITEM_STATE)
	{
		const eval_t *touch2 = SV_CoopSupplyField (pickup, "touch2", ev_function);
		const func_t expected_touch = SV_CoopSupplyFunction (callback);
		if (!expected_touch || !touch2 || touch2->function != expected_touch)
			return;
		callback = "item_touch";
	}
	touch = SV_CoopSupplyFunction (callback);
	if (!q_strcasecmp (classname, "item_armor_shard") &&
		program == COOP_SUPPLY_REGEN && pickup->v.touch == SV_CoopSupplyFunction ("shard_touch"))
		touch = (func_t)pickup->v.touch;
	if (!touch || pickup->v.touch != touch ||
		!SV_CoopSupplyModelMatches (pickup, program, pickup->v.model) ||
		(program == COOP_SUPPLY_REMOVE &&
		 pickup->v.use != SV_CoopSupplyFunction ("ItemUse")))
		return;
	before->program = program;
	before->classname = pickup->v.classname;
	before->model = pickup->v.model;
	before->touch = touch;
	before->use = pickup->v.use;
	before->think = pickup->v.think;
	before->nextthink = pickup->v.nextthink;
	VectorCopy (pickup->v.origin, before->origin);
}

static qboolean SV_IsCoopProgressionRespawnCandidate (edict_t *pickup,
	edict_t *player)
{
	const char *classname;

	if (!coop.value ||
		!SV_CoopFeatureEnabled (&sv_coop_progression_item_respawn, true) ||
		!SV_IsCoopInventoryClient (player) || !pickup || pickup->free ||
		pickup->v.solid != SOLID_TRIGGER || !pickup->v.classname)
		return false;
	classname = PR_GetString (pickup->v.classname);
	if (SV_IsSupplyClass (classname))
		return false;
	return SV_ClassnameMatchesList (classname,
		sv_coop_progression_item_respawn_classes.string) ||
		q_strcasestr (classname, "suit") || q_strcasestr (classname, "scuba") ||
		q_strcasestr (classname, "diving") || q_strcasestr (classname, "airtank") ||
		q_strcasestr (classname, "air_tank");
}

static qboolean SV_CoopPickupFuncIsNull (func_t func)
{
	dfunction_t *def;
	func_t null_func;

	if (!func)
		return true;
	def = ED_FindFunction ("SUB_Null");
	null_func = def ? (func_t)(def - qcvm->functions) : 0;
	return null_func && func == null_func;
}

static qboolean SV_CoopPickupHasPendingThink (edict_t *pickup)
{
	return pickup && pickup->v.nextthink > 0 &&
		!SV_CoopPickupFuncIsNull (pickup->v.think);
}

static qboolean SV_CoopPickupRespawnDeadline (float respawn_time, float *nextthink)
{
	double deadline;

	if (!isfinite (respawn_time) || !isfinite (qcvm->time))
		return false;
	deadline = qcvm->time + fmax (1.0, respawn_time);
	if (!isfinite (deadline) || deadline > FLT_MAX || deadline < -FLT_MAX)
		return false;
	*nextthink = (float)deadline;
	return isfinite (*nextthink) && *nextthink > qcvm->time;
}

static void SV_ApplyCoopPickupRespawn (edict_t *pickup, func_t regen,
	float deadline, func_t restore_touch, func_t restore_use)
{
	if (restore_touch && SV_CoopPickupFuncIsNull (pickup->v.touch))
		pickup->v.touch = restore_touch;
	if (restore_use && SV_CoopPickupFuncIsNull (pickup->v.use))
		pickup->v.use = restore_use;
	pickup->v.model = 0;
	pickup->v.think = regen;
	pickup->v.nextthink = deadline;
}

static void SV_ScheduleCoopPickupRespawn (edict_t *pickup, float respawn_time,
	const char *reason, func_t restore_touch, func_t restore_use)
{
	float deadline;
	func_t regen;

	if (!pickup || pickup->free || pickup->v.solid == SOLID_TRIGGER ||
		!qcvm->progs || !(regen = SV_CoopSupplyFunction ("SUB_regen")) ||
		!SV_CoopPickupRespawnDeadline (respawn_time, &deadline) ||
		SV_CoopPickupHasPendingThink (pickup))
		return;
	SV_ApplyCoopPickupRespawn (pickup, regen, deadline, restore_touch, restore_use);
	Con_DPrintf ("%s: scheduled %s in %.1f seconds\n", reason,
		pickup->v.classname ? PR_GetString (pickup->v.classname) : "pickup",
		deadline - qcvm->time);
}

static void SV_FinishCoopSupply (edict_t *pickup, const sv_coop_supply_touch_t *before)
{
	func_t regen;
	float deadline;
	const qboolean item_state = before->program == COOP_SUPPLY_ITEM_STATE;

	if (!before->touch || pickup->free || !pickup->coop_plain_supply ||
		!SV_CoopSupplyEnabled () || pickup->v.classname != before->classname ||
		pickup->v.solid != SOLID_NOT || *PR_GetString (pickup->v.model) || pickup->v.owner ||
		(!item_state && !VectorCompare (pickup->v.origin, before->origin)) ||
		SV_CoopSupplyHasProperties (pickup, false) ||
		!SV_CoopSupplyModelMatches (pickup, before->program, before->model) ||
		!SV_CoopPickupRespawnDeadline (sv_coop_supply_respawn_time.value, &deadline))
		return;

	if (before->program == COOP_SUPPLY_REMOVE)
	{
		const func_t remove = SV_CoopSupplyFunction ("SUB_Remove");
		/* These pinned programs retire both ordinary items and exhausted
		 * counted items this way. Capture excluded counts before the touch. */
		if (!remove || pickup->v.think != remove ||
			pickup->v.nextthink != (float)qcvm->time ||
			!SV_CoopPickupFuncIsNull (pickup->v.touch) ||
			!SV_CoopPickupFuncIsNull (pickup->v.use))
			return;
	}
	else if (item_state)
	{
		const eval_t *estate = SV_CoopSupplyField (pickup, "estate", ev_float);
		const eval_t *reset = SV_CoopSupplyField (pickup, "estate_reset", ev_function);
		const func_t expected_reset = SV_CoopSupplyFunction ("item_reset");
		/* item_off leaves the old periodic item-think parked. If QC started
		 * its own prespawn or changed the deadline, it still owns the item. */
		if (!estate || estate->_float != 2.0f || !expected_reset ||
			!reset || reset->function != expected_reset ||
			pickup->v.touch != before->touch || pickup->v.use != before->use ||
			(SV_CoopPickupHasPendingThink (pickup) &&
			 (pickup->v.think != SV_CoopSupplyFunction ("item_thinkloop") ||
			  pickup->v.think != before->think || pickup->v.nextthink != before->nextthink)))
			return;
	}
	else if (SV_CoopPickupHasPendingThink (pickup) ||
		pickup->v.touch != before->touch || pickup->v.use != before->use)
		return;

	regen = SV_CoopSupplyFunction (item_state ? "item_respawn" : "SUB_regen");
	if (!regen)
		return;
	SV_ApplyCoopPickupRespawn (pickup, regen, deadline, before->touch, before->use);
	Con_DPrintf ("sv_coop_supply_respawn: scheduled %s in %.1f seconds\n",
		PR_GetString (before->classname), deadline - qcvm->time);
}

#define SV_COOP_SHARED_ALL_BITS (-1)
#define SV_COOP_SHARED_DWELL_WEAPON_BITS (4 | 8 | 32)

typedef enum
{
	SV_COOP_SHARED_BITMASK,
	SV_COOP_SHARED_MAXFLOAT,
	SV_COOP_SHARED_PROGRESS_MAX
} sv_coop_shared_policy_t;

typedef struct
{
	const char	*name;
	sv_coop_shared_policy_t	policy;
	int		mask;
} sv_coop_shared_field_t;

typedef struct
{
	qboolean	valid;
	int		bits;
	float		value;
} sv_coop_shared_value_t;

#define SV_COOP_SHARED_FIELD_COUNT 21

static const sv_coop_shared_field_t sv_coop_shared_fields[SV_COOP_SHARED_FIELD_COUNT] =
{
	{"items2", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_ALL_BITS},
	{"items3", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_ALL_BITS},
	{"moditems", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_ALL_BITS},
	{"permitems", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_ALL_BITS},
	{"perms", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_ALL_BITS},
	{"customkeys", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_ALL_BITS},
	{"weapons", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_ALL_BITS},
	{"weapon2", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_ALL_BITS},
	{"weapons2", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_ALL_BITS},
	{"items_dwell", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_DWELL_WEAPON_BITS},
	{"items_movemod", SV_COOP_SHARED_BITMASK, SV_COOP_SHARED_ALL_BITS},
	{"runeshard_cou", SV_COOP_SHARED_PROGRESS_MAX, 0},
	{"key_count_silver", SV_COOP_SHARED_MAXFLOAT, 0},
	{"key_count_gold", SV_COOP_SHARED_MAXFLOAT, 0},
	{"ammo_shells1", SV_COOP_SHARED_MAXFLOAT, 0},
	{"ammo_nails1", SV_COOP_SHARED_MAXFLOAT, 0},
	{"ammo_lava_nails", SV_COOP_SHARED_MAXFLOAT, 0},
	{"ammo_rockets1", SV_COOP_SHARED_MAXFLOAT, 0},
	{"ammo_multi_rockets", SV_COOP_SHARED_MAXFLOAT, 0},
	{"ammo_cells1", SV_COOP_SHARED_MAXFLOAT, 0},
	{"ammo_plasma", SV_COOP_SHARED_MAXFLOAT, 0}
};

typedef struct
{
	qboolean valid; /* Ownership plus one complete, actually acquired config. */
	float config[5]; /* finished, time, airmax, height, forward */
} sv_coop_jumpboots_t;

typedef struct
{
	int		items;
	float		ammo_shells;
	float		ammo_nails;
	float		ammo_rockets;
	float		ammo_cells;
	qboolean	worldtype_valid;
	float		worldtype;
	sv_coop_shared_value_t	extra[SV_COOP_SHARED_FIELD_COUNT];
	sv_coop_jumpboots_t	jumpboots;
} sv_coop_shared_inventory_t;

#define SV_COOP_SHARED_STOCK_KEY_BITS (IT_KEY1 | IT_KEY2 | IT_SIGIL1 | IT_SIGIL2 | IT_SIGIL3 | IT_SIGIL4)
#define SV_COOP_SHARED_DRAKE_CUSTOM_KEYS (8192 | 16384 | 32768 | 65536)
#define SV_COOP_SHARED_ITEMS2_KEY_BITS 65536
#define SV_COOP_SHARED_WORLD_SILVER_MASK 15
#define SV_COOP_SHARED_WORLD_GOLD_MASK 240
#define SV_COOP_SHARED_WORLD_KEY_MASK (SV_COOP_SHARED_WORLD_SILVER_MASK | SV_COOP_SHARED_WORLD_GOLD_MASK)

static sv_coop_shared_inventory_t sv_coop_shared_touch_before[MAX_SCOREBOARD];
static qboolean sv_coop_shared_touch_valid[MAX_SCOREBOARD];
static int sv_coop_shared_touch_depth[MAX_SCOREBOARD];
static sv_coop_shared_inventory_t sv_coop_shared_level_progress;
static qboolean sv_coop_shared_level_progress_valid;
static string_t sv_coop_shared_ckey_names[4];
static float sv_coop_shared_ckey_skins[4];
/* Weapons the team accepted from pickups on this level.  The per-pickup share
 * only reaches clients present at that moment; this union is what spawns,
 * respawns and late joiners inherit.  It starts empty on every map, so the
 * mod's own level-start loadout rules (e.g. no_axestart/take_weapons) apply
 * unchanged before anything is picked up. */
static int sv_coop_shared_team_weapon_items;
static int sv_coop_shared_team_weapon_extra[SV_COOP_SHARED_FIELD_COUNT];

/* wwheel.txt is a declarative weapon-ownership list supplied by modern mods.
 * Keep one server-side interpretation beside the coop inventory bridge so
 * respawn preservation, shared pickups and admin give-all agree with the VR
 * wheel instead of each carrying an incomplete stock-only mask. */
int SV_DeclaredWeaponBits (void)
{
	static dprograms_t *cached_progs;
	static unsigned short cached_crc;
	static char cached_gamedir[MAX_OSPATH];
	static int cached_bits;
	char *data, *cursor;
	const char *gamedir = COM_SkipPath(com_gamedir);
	unsigned int path_id = 0;
	int weaponnum = 0;
	qboolean in_slot = false;
	qboolean have_weaponnum = false;
	qboolean have_impulse = false;

	if (cached_progs == qcvm->progs && cached_crc == qcvm->progscrc &&
		!q_strcasecmp(cached_gamedir, gamedir ? gamedir : ""))
		return cached_bits;

	cached_progs = qcvm->progs;
	cached_crc = qcvm->progscrc;
	q_strlcpy(cached_gamedir, gamedir ? gamedir : "", sizeof(cached_gamedir));
	cached_bits = 0;

	data = (char *)COM_LoadFile ("wwheel.txt", &path_id);
	/* Do not make an inherited id1 wheel authoritative for a mod which has no
	 * roster of its own.  Active-game directories and PAKs use the highest
	 * mounted path id. */
	if (data && (!com_searchpaths || path_id != com_searchpaths->path_id))
	{
		Mem_Free(data);
		data = NULL;
	}
	for (cursor = data; cursor; )
	{
		cursor = (char *)COM_Parse(cursor);
		if (!cursor || !com_token[0])
			break;
		if (!q_strcasecmp(com_token, "slot"))
		{
			if (in_slot && have_weaponnum && have_impulse)
				cached_bits |= weaponnum;
			in_slot = true;
			weaponnum = 0;
			have_weaponnum = false;
			have_impulse = false;
			continue;
		}
		if (!in_slot)
			continue;
		if (!q_strcasecmp(com_token, "}"))
		{
			if (have_weaponnum && have_impulse)
				cached_bits |= weaponnum;
			in_slot = false;
			continue;
		}
		if (!q_strcasecmp(com_token, "weaponnum") ||
			!q_strcasecmp(com_token, "weapon_num"))
		{
			cursor = (char *)COM_Parse(cursor);
			if (!cursor || !com_token[0])
				break;
			weaponnum = atoi(com_token);
			have_weaponnum = weaponnum > 0;
		}
		else if (!q_strcasecmp(com_token, "impulse"))
		{
			cursor = (char *)COM_Parse(cursor);
			if (!cursor || !com_token[0])
				break;
			have_impulse = atoi(com_token) > 0;
		}
	}
	if (in_slot && have_weaponnum && have_impulse)
		cached_bits |= weaponnum;
	if (data)
		Mem_Free(data);

	/* MG3 normally carries wwheel.txt in its PAK.  Retain its two distinctive
	 * bonus-hammer/axe/laser bits if a repack omits that optional text file, identified by
	 * the mod's upgrade and laser APIs rather than by a user-created config. */
	if (ED_FindFunction("UpgradeTouch") &&
		ED_FindFunction("weapon_laser_gun"))
		cached_bits |= 128 | 4096 | 8388608;

	return cached_bits;
}

void SV_ClearRecentInstantTeleportTriggerForClientSlot (int slot)
{
	if (slot < 0 || slot >= MAX_SCOREBOARD)
		return;
	if (sv_recent_teleport_triggers[slot].instant_occupancy)
		memset (&sv_recent_teleport_triggers[slot], 0,
			sizeof (sv_recent_teleport_triggers[slot]));
}

void SV_InvalidateRecentTeleportTrigger (edict_t *trigger)
{
	int i;

	if (qcvm != &sv.qcvm || !trigger)
		return;
	for (i = 0; i < MAX_SCOREBOARD; ++i)
		if (sv_recent_teleport_triggers[i].trigger == trigger)
			memset (&sv_recent_teleport_triggers[i], 0,
				sizeof (sv_recent_teleport_triggers[i]));
}

void SV_CoopSharedResetClientSlot (int slot)
{
	if (slot < 0 || slot >= MAX_SCOREBOARD)
		return;
	memset (&sv_recent_teleport_triggers[slot], 0,
		sizeof (sv_recent_teleport_triggers[slot]));
	memset(&sv_coop_shared_touch_before[slot], 0,
		sizeof(sv_coop_shared_touch_before[slot]));
	sv_coop_shared_touch_valid[slot] = false;
	sv_coop_shared_touch_depth[slot] = 0;
}

void SV_CoopSharedResetState (void)
{
	int i;
	for (i = 0; i < MAX_SCOREBOARD; ++i)
		SV_CoopSharedResetClientSlot(i);
	memset(&sv_coop_shared_level_progress, 0,
		sizeof(sv_coop_shared_level_progress));
	memset(sv_coop_shared_ckey_names, 0,
		sizeof(sv_coop_shared_ckey_names));
	memset(sv_coop_shared_ckey_skins, 0,
		sizeof(sv_coop_shared_ckey_skins));
	sv_coop_shared_level_progress_valid = false;
	sv_coop_shared_team_weapon_items = 0;
	memset(sv_coop_shared_team_weapon_extra, 0,
		sizeof(sv_coop_shared_team_weapon_extra));
}

/* Bits of a mod's extra inventory field that are timed powerups there: the
 * mod keeps a "<name>_finished" timer for each. Their effect tests the bit but
 * their expiry needs the timer, so handing out the bit alone would never end. */
int SV_CoopTimedPowerupBits (const char *field)
{
	static const struct
	{
		const char *field;
		int			bit;
		const char *timer;
	} powerups[] = {
		/* Arcane Dimensions */
		{"moditems", 131072, "lavashield_finished"},
		{"moditems", 262144, "airtank_finished"},
		{"moditems", 524288, "blastbelt_finished"},
		{"moditems", 2097152, "sharpshoot_finished"},
		{"moditems", 4194304, "nailpiercer_finished"},
		/* Scourge of Armagon */
		{"items2", 2, "wetsuit_finished"},
		{"items2", 4, "empathy_finished"},
	};
	int bits = 0;

	for (int i = 0; i < countof (powerups); ++i)
		if (!q_strcasecmp (field, powerups[i].field) && ED_FindField (powerups[i].timer))
			bits |= powerups[i].bit;
	return bits;
}

static int SV_CoopSharedItemMask (void)
{
	int	mask;

	/* Only persistent ownership lives in the generic items word.  Armor,
	 * ammo-presence flags and timed powerups are deliberately excluded: their
	 * numeric/timer state belongs to the individual player. */
	mask = IT_SHOTGUN | IT_SUPER_SHOTGUN | IT_NAILGUN | IT_SUPER_NAILGUN |
		IT_GRENADE_LAUNCHER | IT_ROCKET_LAUNCHER | IT_LIGHTNING |
		IT_SUPER_LIGHTNING | IT_AXE | IT_KEY1 | IT_KEY2 |
		IT_SIGIL1 | IT_SIGIL2 | IT_SIGIL3 | IT_SIGIL4;
	mask |= SV_DeclaredWeaponBits();

	if (rogue)
		mask |= RIT_AXE | RIT_LAVA_NAILGUN | RIT_LAVA_SUPER_NAILGUN |
			RIT_MULTI_GRENADE | RIT_MULTI_ROCKET | RIT_PLASMA_GUN;

	if (hipnotic)
		mask |= HIT_PROXIMITY_GUN | HIT_MJOLNIR | HIT_LASER_CANNON;

	return mask;
}

static int SV_CoopSharedStockKeyMask (void)
{
	return SV_COOP_SHARED_STOCK_KEY_BITS;
}

static int SV_CoopSharedExtraKeyMask (const char *name)
{
	if (!name)
		return 0;
	if (!q_strcasecmp(name, "customkeys"))
		return SV_COOP_SHARED_ALL_BITS;
	if (!q_strcasecmp(name, "moditems"))
		return SV_COOP_SHARED_DRAKE_CUSTOM_KEYS;
	if (!q_strcasecmp(name, "items2"))
		return SV_COOP_SHARED_ITEMS2_KEY_BITS;
	return 0;
}

static qboolean SV_CoopSharedIsKeyCountField (const char *name)
{
	return name && (!q_strcasecmp(name, "key_count_silver") ||
		!q_strcasecmp(name, "key_count_gold"));
}

static int SV_CoopSharedClampWorldKeyCount (int count)
{
	if (count < 0)
		return 0;
	if (count > 15)
		return 15;
	return count;
}

static int SV_CoopSharedWorldSilverCount (float worldtype)
{
	return ((int)worldtype) & SV_COOP_SHARED_WORLD_SILVER_MASK;
}

static int SV_CoopSharedWorldGoldCount (float worldtype)
{
	return (((int)worldtype) & SV_COOP_SHARED_WORLD_GOLD_MASK) >> 4;
}

static int SV_CoopSharedWorldWithSilverCount (float worldtype, int count)
{
	int	bits;

	bits = (int)worldtype;
	count = SV_CoopSharedClampWorldKeyCount(count);
	return (bits & ~SV_COOP_SHARED_WORLD_SILVER_MASK) | count;
}

static int SV_CoopSharedWorldWithGoldCount (float worldtype, int count)
{
	int	bits;

	bits = (int)worldtype;
	count = SV_CoopSharedClampWorldKeyCount(count);
	return (bits & ~SV_COOP_SHARED_WORLD_GOLD_MASK) | (count << 4);
}

static qboolean SV_CoopSharedGetWorldType (edict_t *ent, eval_t **val_out, int *type_out)
{
	static dprograms_t	*cached_progs;
	static unsigned short	cached_crc;
	static ddef_t		*cached_def;
	ddef_t	*def;
	int	type;
	eval_t	*val;

	if (!ent || ent->free)
		return false;

	if (cached_progs != qcvm->progs || cached_crc != qcvm->progscrc)
	{
		cached_progs = qcvm->progs;
		cached_crc = qcvm->progscrc;
		cached_def = ED_FindField("worldtype");
	}
	def = cached_def;
	if (!def)
		return false;

	type = def->type & ~DEF_SAVEGLOBAL;
	if (type != ev_float && type != ev_ext_integer)
		return false;

	val = GetEdictFieldValue(ent, def->ofs);
	if (!val)
		return false;

	if (val_out)
		*val_out = val;
	if (type_out)
		*type_out = type;
	return true;
}

static void SV_CoopSharedSetWorldTypeValue (eval_t *val, int type, int worldtype)
{
	if (!val)
		return;
	if (type == ev_ext_integer)
		val->_int = worldtype;
	else
		val->_float = (float)worldtype;
}

static void SV_CoopSharedSetWorldKeyCount (edict_t *player, qboolean gold, int count)
{
	eval_t	*val;
	int	type;
	int	worldtype;

	if (!SV_CoopSharedGetWorldType(player, &val, &type))
		return;

	worldtype = gold ? SV_CoopSharedWorldWithGoldCount(type == ev_ext_integer ? (float)val->_int : val->_float, count)
			 : SV_CoopSharedWorldWithSilverCount(type == ev_ext_integer ? (float)val->_int : val->_float, count);
	SV_CoopSharedSetWorldTypeValue(val, type, worldtype);
}

/*
 * QBJ3 stores only the keys *after* the first one in worldtype; the normal
 * IT_KEY bit owns the first key.  Treat worldtype as a counter only for mods
 * which advertise that convention, and never infer key ownership from the
 * extra-count nibble.
 */
qboolean SV_CoopUsesCountedKeys (void)
{
	static dprograms_t	*cached_progs;
	static unsigned short	cached_crc;
	static qboolean		cached_result;

	if (cached_progs != qcvm->progs || cached_crc != qcvm->progscrc)
	{
		cached_progs = qcvm->progs;
		cached_crc = qcvm->progscrc;
		cached_result = ED_FindFunction("key_count_silver") != NULL &&
			ED_FindFunction("key_count_gold") != NULL;
	}
	return cached_result;
}

static void SV_CoopSharedSetExtraBitMask (eval_t *val, int type, int bits);
static int SV_CoopSharedGetExtraBitMask (eval_t *val, int type);
static qboolean SV_CoopSharedGetField (edict_t *ent, int index,
	eval_t **val_out, int *type_out);
static void SV_CaptureCoopSharedInventory (edict_t *player,
	sv_coop_shared_inventory_t *inventory);

static qboolean SV_CoopCallKeyFunction (edict_t *player, const char *name,
	int numparms)
{
	dfunction_t *func = ED_FindFunction(name);
	int old_self, old_other, old_argc;
	int old_parm[3], old_return[3];
	float old_time;

	if (!func || func->numparms != numparms || func->first_statement <= 0 ||
	    func->first_statement >= qcvm->progs->numstatements)
		return false;

	old_self = pr_global_struct->self;
	old_other = pr_global_struct->other;
	old_time = pr_global_struct->time;
	old_argc = qcvm->argc;
	memcpy(old_parm, &qcvm->globals[OFS_PARM0], sizeof(old_parm));
	memcpy(old_return, &qcvm->globals[OFS_RETURN], sizeof(old_return));

	pr_global_struct->self = EDICT_TO_PROG(player);
	pr_global_struct->other = EDICT_TO_PROG(qcvm->edicts);
	pr_global_struct->time = qcvm->time;
	qcvm->argc = numparms;
	if (numparms == 1)
		G_INT(OFS_PARM0) = EDICT_TO_PROG(player);
	PR_ExecuteProgram(func - qcvm->functions);

	pr_global_struct->self = old_self;
	pr_global_struct->other = old_other;
	pr_global_struct->time = old_time;
	qcvm->argc = old_argc;
	memcpy(&qcvm->globals[OFS_PARM0], old_parm, sizeof(old_parm));
	memcpy(&qcvm->globals[OFS_RETURN], old_return, sizeof(old_return));
	return true;
}

static int SV_CoopDeclaredFieldBits (int field_index)
{
	int i, type, bits = 0;
	eval_t *val;

	for (i = 0; i < qcvm->num_edicts; ++i)
	{
		edict_t *ent = EDICT_NUM(i);
		if (ent->free || !SV_CoopSharedGetField(ent, field_index, &val, &type))
			continue;
		bits |= type == ev_ext_integer ? val->_int : (int)val->_float;
	}
	return bits;
}

static void SV_CoopGiveDeclaredCustomKeyMetadata (edict_t *player,
	int moditems_index, int key_mask)
{
	static const int key_bits[4] = {8192, 16384, 32768, 65536};
	static const char *name_fields[4] = {
		"ckeyname1", "ckeyname2", "ckeyname3", "ckeyname4"};
	static const char *skin_fields[4] = {
		"ckeyskin1", "ckeyskin2", "ckeyskin3", "ckeyskin4"};
	ddef_t *hudskin_def = ED_FindField("ckeyhudskin");
	int i, j, type;

	for (j = 0; j < 4; ++j)
	{
		ddef_t *name_def, *skin_def;
		eval_t *dst_name, *dst_skin;

		if (!(key_mask & key_bits[j]))
			continue;
		name_def = ED_FindField(name_fields[j]);
		skin_def = ED_FindField(skin_fields[j]);
		dst_name = name_def && ((name_def->type & ~DEF_SAVEGLOBAL) == ev_string)
			? GetEdictFieldValue(player, name_def->ofs) : NULL;
		dst_skin = skin_def && ((skin_def->type & ~DEF_SAVEGLOBAL) == ev_float)
			? GetEdictFieldValue(player, skin_def->ofs) : NULL;

		for (i = 0; i < qcvm->num_edicts; ++i)
		{
			edict_t *source = EDICT_NUM(i);
			eval_t *bits, *src_name, *src_skin;
			int source_bits;
			qboolean copied = false;

			if (source->free ||
			    !SV_CoopSharedGetField(source, moditems_index, &bits, &type))
				continue;
			source_bits = type == ev_ext_integer ? bits->_int : (int)bits->_float;
			if (!(source_bits & key_bits[j]))
				continue;

			/* A player already carrying the key has authoritative metadata.
			 * Otherwise derive it from the map key entity's netname/skin. */
			src_name = name_def ? GetEdictFieldValue(source, name_def->ofs) : NULL;
			if (dst_name && src_name && src_name->string)
			{
				dst_name->string = src_name->string;
				copied = true;
			}
			else if (dst_name && !SV_IsCoopInventoryClient(source) &&
				 source->v.netname)
			{
				dst_name->string = source->v.netname;
				copied = true;
			}
			if (!copied)
				continue;

			src_skin = src_name && src_name->string && skin_def
				? GetEdictFieldValue(source, skin_def->ofs) : NULL;
			if (!src_skin)
				src_skin = hudskin_def &&
				((hudskin_def->type & ~DEF_SAVEGLOBAL) == ev_float)
				? GetEdictFieldValue(source, hudskin_def->ofs) : NULL;
			if (dst_skin && src_skin)
				dst_skin->_float = src_skin->_float;
			break;
		}
	}
}

/*
 * Grant every key representation currently understood by the co-op inventory
 * bridge.  Stock Quake uses IT_KEY1/IT_KEY2.  QBJ3 stores additional copies
 * in the low/high nibbles of worldtype, while Drake-family mods use moditems
 * and other mods use customkeys/items2.  Keeping this schema beside pickup
 * sharing prevents the admin command and normal touches from drifting apart.
 */
qboolean SV_CoopGiveKeys (edict_t *player, int key_flags)
{
	client_t *client;
	struct qsocket_s *socket;
	int	i, type, playernum;
	eval_t	*val;
	qboolean native_all, native_key;
	qboolean counted_keys;

	if (!player || player->free || !(key_flags & SV_COOP_GIVEKEYS_ALL) ||
	    !SV_IsCoopInventoryClient(player))
		return false;
	playernum = NUM_FOR_EDICT(player);
	client = &svs.clients[playernum - 1];
	if (!client->active || !client->spawned || client->edict != player ||
	    player->v.health <= 0 || player->v.deadflag != DEAD_NO)
		return false;
	socket = client->netconnection;

	/* Prefer a mod's explicit all-keys helper when present (progs_dump family).
	 * Counted-key Copper descendants expose one-argument helpers instead. Calling
	 * them grants exactly one key and lets the mod maintain worldtype itself. */
	native_all = false;
	if (key_flags == SV_COOP_GIVEKEYS_ALL)
	{
		native_all = SV_CoopCallKeyFunction(player, "GiveAllKeys", 0);
		if (native_all && (!SV_IsCoopInventoryClient(player) ||
		    !client->active || !client->spawned || client->edict != player ||
		    client->netconnection != socket || player->v.health <= 0 ||
		    player->v.deadflag != DEAD_NO))
			return false;
	}
	counted_keys = SV_CoopUsesCountedKeys();
	if ((key_flags & SV_COOP_GIVEKEYS_SILVER) &&
	    (!native_all || !((int)player->v.items & IT_KEY1)))
	{
		native_key = counted_keys &&
			SV_CoopCallKeyFunction(player, "key_give_silver", 1);
		if (native_key && (!SV_IsCoopInventoryClient(player) ||
		    !client->active || !client->spawned || client->edict != player ||
		    client->netconnection != socket || player->v.health <= 0 ||
		    player->v.deadflag != DEAD_NO))
			return false;
		if (!native_key)
			player->v.items = (int)player->v.items | IT_KEY1;
	}

	if ((key_flags & SV_COOP_GIVEKEYS_GOLD) &&
	    (!native_all || !((int)player->v.items & IT_KEY2)))
	{
		native_key = counted_keys &&
			SV_CoopCallKeyFunction(player, "key_give_gold", 1);
		if (native_key && (!SV_IsCoopInventoryClient(player) ||
		    !client->active || !client->spawned || client->edict != player ||
		    client->netconnection != socket || player->v.health <= 0 ||
		    player->v.deadflag != DEAD_NO))
			return false;
		if (!native_key)
			player->v.items = (int)player->v.items | IT_KEY2;
	}

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
	{
		const char *name = sv_coop_shared_fields[i].name;

		if (!SV_CoopSharedGetField(player, i, &val, &type))
			continue;

		if (!q_strcasecmp(name, "key_count_silver") &&
		    (key_flags & SV_COOP_GIVEKEYS_SILVER))
		{
			val->_float = q_max(val->_float, 1.0f);
		}
		else if (!q_strcasecmp(name, "key_count_gold") &&
			 (key_flags & SV_COOP_GIVEKEYS_GOLD))
		{
			val->_float = q_max(val->_float, 1.0f);
		}
		else if (key_flags & SV_COOP_GIVEKEYS_CUSTOM)
		{
			int key_mask = SV_CoopSharedExtraKeyMask(name);
			/* customkeys is key-only but its bit allocation is mod-defined.
			 * Grant only bits declared by entities in the current map instead
			 * of manufacturing undefined ownership with an all-bits value. */
			if (!q_strcasecmp(name, "customkeys"))
				key_mask = SV_CoopDeclaredFieldBits(i);
			else if (!q_strcasecmp(name, "moditems"))
				key_mask &= SV_CoopDeclaredFieldBits(i);
			else if (!q_strcasecmp(name, "items2"))
			{
				if (!ED_FindFunction("item_key_skeleton"))
					key_mask = 0;
				else
					key_mask &= SV_CoopDeclaredFieldBits(i);
			}
			if (key_mask)
			{
				SV_CoopSharedSetExtraBitMask(val, type,
					SV_CoopSharedGetExtraBitMask(val, type) | key_mask);
				if (!q_strcasecmp(name, "moditems"))
					SV_CoopGiveDeclaredCustomKeyMetadata(player, i, key_mask);
			}
		}
	}

	return true;
}

static void SV_CoopSharedSetExtraBitMask (eval_t *val, int type, int bits)
{
	if (!val)
		return;
	if (type == ev_ext_integer)
		val->_int = bits;
	else
		val->_float = (float)bits;
}

static int SV_CoopSharedGetExtraBitMask (eval_t *val, int type)
{
	if (!val)
		return 0;
	return type == ev_ext_integer ? val->_int : (int)val->_float;
}

static qboolean SV_CoopSharedGetField (edict_t *ent, int index, eval_t **val_out, int *type_out)
{
	static dprograms_t	*cached_progs;
	static unsigned short	cached_crc;
	static ddef_t		*cached_defs[SV_COOP_SHARED_FIELD_COUNT];
	const sv_coop_shared_field_t	*field;
	ddef_t				*def;
	int				i, type;

	if (!ent || ent->free || index < 0 || index >= SV_COOP_SHARED_FIELD_COUNT)
		return false;

	field = &sv_coop_shared_fields[index];
	if (cached_progs != qcvm->progs || cached_crc != qcvm->progscrc)
	{
		cached_progs = qcvm->progs;
		cached_crc = qcvm->progscrc;
		for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
			cached_defs[i] = ED_FindField(sv_coop_shared_fields[i].name);
	}
	def = cached_defs[index];
	if (!def)
		return false;

	type = def->type & ~DEF_SAVEGLOBAL;
	if (field->policy == SV_COOP_SHARED_BITMASK)
	{
		if (type != ev_float && type != ev_ext_integer)
			return false;
	}
	else if (type != ev_float)
	{
		return false;
	}

	if (val_out)
		*val_out = GetEdictFieldValue(ent, def->ofs);
	if (type_out)
		*type_out = type;
	return val_out && *val_out;
}

#define SV_COOP_JUMPBOOTS_BIT 1048576
#define SV_COOP_MODITEMS_INDEX 2 /* moditems in sv_coop_shared_fields */
static const char *sv_coop_jumpboots_fields[8] = {
	"jumpboots_finished", "jumpboots_time", "jumpboots_airmax",
	"jumpboots_height", "jumpboots_forward", "jumpboots_airlvl",
	"jumpboots_onground", "jumpboots_sound"};

static qboolean SV_CoopSharedJumpBootFields (edict_t *player, eval_t **values)
{
	static dprograms_t *cached_progs;
	static unsigned short cached_crc;
	static ddef_t *defs[countof(sv_coop_jumpboots_fields)];
	if (cached_progs != qcvm->progs || cached_crc != qcvm->progscrc)
	{
		cached_progs = qcvm->progs;
		cached_crc = qcvm->progscrc;
		for (int i = 0; i < countof(defs); ++i)
			defs[i] = ED_FindField(sv_coop_jumpboots_fields[i]);
	}
	for (int i = 0; i < countof(defs); ++i)
		if (!defs[i] || (defs[i]->type & ~DEF_SAVEGLOBAL) != ev_float ||
		    !(values[i] = GetEdictFieldValue(player, defs[i]->ofs)))
			return false;
	return true;
}

/* A declared boots namespace reserves this bit for the typed bundle, including
 * incompatible schemas. Partial namespaces are conservatively reserved too;
 * a different mod reusing these names/bit may need an explicit adapter. */
static qboolean SV_CoopSharedJumpBootNamespace (void)
{
	for (int i = 0; i < countof(sv_coop_jumpboots_fields); ++i)
		if (ED_FindField(sv_coop_jumpboots_fields[i]))
			return true;
	return false;
}

static qboolean SV_CoopSharedJumpBootLive (const sv_coop_jumpboots_t *boots)
{
	/* Native QC expires strictly before time; -1 is permanent. */
	return boots->valid && (boots->config[0] == -1 ||
		(boots->config[0] > 0 && boots->config[0] >= qcvm->time));
}

static void SV_CoopSharedCaptureJumpBoots (edict_t *player,
	sv_coop_shared_inventory_t *inventory)
{
	eval_t *values[countof(sv_coop_jumpboots_fields)];
	sv_coop_jumpboots_t *boots = &inventory->jumpboots;
	if (!coop.value || deathmatch.value ||
	    !inventory->extra[SV_COOP_MODITEMS_INDEX].valid ||
	    !(inventory->extra[SV_COOP_MODITEMS_INDEX].bits & SV_COOP_JUMPBOOTS_BIT) ||
	    !SV_CoopSharedJumpBootFields(player, values))
		return;
	for (int i = 0; i < countof(boots->config); ++i)
	{
		boots->config[i] = values[i]->_float;
		if (!isfinite(boots->config[i]))
			return;
	}
	boots->valid = boots->config[1] >= 0 &&
		(boots->config[2] == -1 || boots->config[2] >= 0) &&
		boots->config[3] > 0 && boots->config[4] >= 0;
	boots->valid = SV_CoopSharedJumpBootLive(boots);
}

static qboolean SV_CoopSharedJumpBootGain (
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after,
	const sv_coop_shared_inventory_t *declared)
{
	if (!SV_CoopSharedJumpBootLive(&after->jumpboots))
		return false;
	if (!before->extra[SV_COOP_MODITEMS_INDEX].valid ||
	    !(before->extra[SV_COOP_MODITEMS_INDEX].bits & SV_COOP_JUMPBOOTS_BIT))
		return true; /* New typed ownership is an actual inventory gain. */
	/* Native artifacts declare the boot bit and reset time=1 on acquisition.
	 * Warning timers and hazard reductions on unrelated triggers are not gains.
	 * A confirmed replacement may lower a tier/timer: copy that acquired tuple. */
	if (!declared || !declared->extra[SV_COOP_MODITEMS_INDEX].valid ||
	    !(declared->extra[SV_COOP_MODITEMS_INDEX].bits & SV_COOP_JUMPBOOTS_BIT) ||
	    after->jumpboots.config[1] != 1)
		return false;
	return before->jumpboots.config[0] != after->jumpboots.config[0] ||
		memcmp(before->jumpboots.config + 2, after->jumpboots.config + 2,
			3 * sizeof(float)) != 0;
}

static void SV_CoopSharedApplyJumpBoots (edict_t *player,
	const sv_coop_jumpboots_t *boots)
{
	eval_t *values[countof(sv_coop_jumpboots_fields)], *moditems;
	int type, bits;
	if (!coop.value || deathmatch.value ||
	    !SV_CoopFeatureEnabled(&sv_coop_shared_pickups, true) ||
	    !SV_IsCoopInventoryClient(player) || !SV_CoopSharedJumpBootLive(boots) ||
	    !SV_CoopSharedJumpBootFields(player, values) ||
	    !SV_CoopSharedGetField(player, SV_COOP_MODITEMS_INDEX, &moditems, &type))
		return;
	bits = type == ev_ext_integer ? moditems->_int : (int)moditems->_float;
	for (int i = 0; i < countof(boots->config); ++i)
		values[i]->_float = boots->config[i];
	/* Native acquisition initializes airlvl=0. Existing owners keep their own
	 * consumed charges; onground/sound always remain native player state. */
	if (!(bits & SV_COOP_JUMPBOOTS_BIT))
		values[5]->_float = 0;
	bits |= SV_COOP_JUMPBOOTS_BIT;
	if (type == ev_ext_integer) moditems->_int = bits;
	else moditems->_float = (float)bits;
}

typedef struct
{
	qboolean	valid;	/* fields exist */
	qboolean	owned;	/* moditems boots bit */
	float		values[6]; /* finished, time, airmax, height, forward, airlvl */
} sv_coop_boots_touch_t;

static qboolean SV_CoopBootsTouchFields (edict_t *player, eval_t **values,
	eval_t **moditems, int *type)
{
	return coop.value && !deathmatch.value && player && !player->free &&
		SV_CoopSharedJumpBootFields(player, values) &&
		SV_CoopSharedGetField(player, SV_COOP_MODITEMS_INDEX, moditems, type);
}

static void SV_CoopBootsTouchCapture (edict_t *player, sv_coop_boots_touch_t *state)
{
	eval_t *values[countof(sv_coop_jumpboots_fields)], *moditems;
	int type, bits;

	memset(state, 0, sizeof(*state));
	if (!SV_CoopBootsTouchFields(player, values, &moditems, &type))
		return;
	bits = type == ev_ext_integer ? moditems->_int : (int)moditems->_float;
	state->valid = true;
	state->owned = (bits & SV_COOP_JUMPBOOTS_BIT) != 0;
	for (int i = 0; i < countof(state->values); ++i)
		state->values[i] = values[i]->_float;
}

/*
 * AD co-op backpacks copy the dead player's whole moditems word, but copy the
 * jump boot parameters only when coop_artifacts is on (off by default).  The
 * player is reset to "no boots" by death before the pack is touched, so a pack
 * hands out the boots bit with airmax 0 and no timer: the boots click on every
 * air jump and never expire.  The engine respawns players beside their death
 * spot, which makes picking up one's own pack the usual case.  A pickup can
 * never legitimately produce that tuple (artifacts give airmax >= 1 or -1), so
 * repair it from the toucher's own boots, else the team's boots, else drop it.
 */
static void SV_CoopBootsTouchRepair (edict_t *player, const sv_coop_boots_touch_t *before)
{
	eval_t *values[countof(sv_coop_jumpboots_fields)], *moditems;
	int type, bits, i;
	const sv_coop_jumpboots_t *team = &sv_coop_shared_level_progress.jumpboots;

	if (!before->valid || !SV_CoopBootsTouchFields(player, values, &moditems, &type))
		return;
	bits = type == ev_ext_integer ? moditems->_int : (int)moditems->_float;
	if (!(bits & SV_COOP_JUMPBOOTS_BIT) || values[2]->_float != 0 ||
	    values[0]->_float != 0)
		return;
	if (before->owned && before->values[2] != 0)
	{
		for (i = 0; i < countof(before->values); ++i)
			values[i]->_float = before->values[i];
		Con_DPrintf("coop: kept existing jump boots over a backpack copy\n");
		return;
	}
	if (sv_coop_shared_level_progress_valid && SV_CoopSharedJumpBootLive(team) &&
	    team->config[2] != 0)
	{
		for (i = 0; i < countof(team->config); ++i)
			values[i]->_float = team->config[i];
		values[5]->_float = 0;
		Con_DPrintf("coop: restored team jump boots over a backpack copy\n");
		return;
	}
	bits &= ~SV_COOP_JUMPBOOTS_BIT;
	if (type == ev_ext_integer) moditems->_int = bits;
	else moditems->_float = (float)bits;
	Con_DPrintf("coop: dropped jump boots bit without boot parameters\n");
}

#define SV_COOP_AD_UPGRADE_SSG 2
#define SV_COOP_AD_UPGRADE_LG 64
#define SV_COOP_AD_UPGRADE_GHOOK 128
#define SV_COOP_AD_UPGRADE_AXE 4096
#define SV_COOP_AD_UPGRADE_BITS (SV_COOP_AD_UPGRADE_SSG | SV_COOP_AD_UPGRADE_LG | \
	SV_COOP_AD_UPGRADE_GHOOK | SV_COOP_AD_UPGRADE_AXE)

/* AD keeps weapon upgrades (Widowmaker, Plasma Gun, Shadow Axe, Grapple) in
 * moditems beside timed artifacts.  Only those ownership bits are weapons. */
static qboolean SV_CoopSharedHasADUpgrades (void)
{
	static dprograms_t	*cached_progs;
	static unsigned short	cached_crc;
	static qboolean		cached_result;

	if (cached_progs != qcvm->progs || cached_crc != qcvm->progscrc)
	{
		cached_progs = qcvm->progs;
		cached_crc = qcvm->progscrc;
		cached_result = ED_FindFunction("weapon_upgrade_ssg") != NULL &&
			ED_FindFunction("weapon_upgrade_axe") != NULL;
	}
	return cached_result;
}

/* Weapon-ownership bits of an extra inventory field, or 0 for fields that are
 * not weapon rosters (keys, artifacts, perms and progression stay separate). */
static int SV_CoopSharedTeamWeaponExtraMask (int index)
{
	const char *name = sv_coop_shared_fields[index].name;

	if (!q_strcasecmp(name, "weapons") || !q_strcasecmp(name, "weapon2") ||
	    !q_strcasecmp(name, "weapons2") || !q_strcasecmp(name, "items_dwell"))
		return sv_coop_shared_fields[index].mask;
	if (index == SV_COOP_MODITEMS_INDEX && SV_CoopSharedHasADUpgrades())
		return SV_COOP_AD_UPGRADE_BITS;
	return 0;
}

static int SV_CoopSharedTeamWeaponItemMask (void)
{
	return SV_CoopSharedItemMask() & ~SV_CoopSharedStockKeyMask();
}

/* Give a (re)spawned or joining player every weapon the team has picked up on
 * this level.  Additive only: the mod's own spawn inventory is never reduced. */
void SV_CoopSharedApplyTeamWeapons (edict_t *player)
{
	int	i, type;
	eval_t	*val;

	if (!coop.value || deathmatch.value ||
	    !SV_CoopFeatureEnabled(&sv_coop_shared_pickups, true) ||
	    !SV_IsCoopInventoryClient(player))
		return;
	if (sv_coop_shared_team_weapon_items)
		player->v.items = CoopInventoryPolicy_UnionBits((int)player->v.items,
			sv_coop_shared_team_weapon_items &
			SV_CoopSharedTeamWeaponItemMask());
	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
	{
		int bits = sv_coop_shared_team_weapon_extra[i] &
			SV_CoopSharedTeamWeaponExtraMask(i);
		if (!bits || !SV_CoopSharedGetField(player, i, &val, &type))
			continue;
		SV_CoopSharedSetExtraBitMask(val, type,
			SV_CoopSharedGetExtraBitMask(val, type) | bits);
	}
}

static void SV_CoopSharedCopyNamedField (edict_t *source, edict_t *target,
	const char *name, int expected_type)
{
	ddef_t *def;
	eval_t *src, *dst;
	int type;

	def = ED_FindField(name);
	if (!def)
		return;
	type = def->type & ~DEF_SAVEGLOBAL;
	if (type != expected_type)
		return;
	src = GetEdictFieldValue(source, def->ofs);
	dst = GetEdictFieldValue(target, def->ofs);
	if (!src || !dst)
		return;
	if (type == ev_string)
		dst->string = src->string;
	else if (type == ev_float)
		dst->_float = src->_float;
}

static void SV_CoopSharedCopyCustomKeyMetadata (
	edict_t *source, edict_t *target,
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after)
{
	static const int key_bits[4] = {8192, 16384, 32768, 65536};
	static const char *name_fields[4] = {
		"ckeyname1", "ckeyname2", "ckeyname3", "ckeyname4"};
	static const char *skin_fields[4] = {
		"ckeyskin1", "ckeyskin2", "ckeyskin3", "ckeyskin4"};
	int i, index = -1, before_bits, gained;

	if (!source || !target)
		return;
	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
		if (!q_strcasecmp(sv_coop_shared_fields[i].name, "moditems"))
		{
			index = i;
			break;
		}
	if (index < 0 || !after->extra[index].valid)
		return;
	before_bits = before->extra[index].valid ? before->extra[index].bits : 0;
	gained = CoopInventoryPolicy_AddedBits(before_bits,
		after->extra[index].bits) & SV_COOP_SHARED_DRAKE_CUSTOM_KEYS;
	for (i = 0; i < 4; ++i)
	{
		if (!(gained & key_bits[i]))
			continue;
		SV_CoopSharedCopyNamedField(source, target, name_fields[i], ev_string);
		SV_CoopSharedCopyNamedField(source, target, skin_fields[i], ev_float);
	}
}

static qboolean SV_CoopSharedHasPersistentProgressGain (
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after)
{
	int i;

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
	{
		if (!after->extra[i].valid)
			continue;
		if (sv_coop_shared_fields[i].policy == SV_COOP_SHARED_PROGRESS_MAX &&
		    CoopInventoryPolicy_HasValueGain(before->extra[i].valid,
			before->extra[i].value, after->extra[i].valid,
			after->extra[i].value))
			return true;
		if (!q_strcasecmp(sv_coop_shared_fields[i].name, "items_movemod") &&
		    CoopInventoryPolicy_AddedBits(
			before->extra[i].valid ? before->extra[i].bits : 0,
			after->extra[i].bits))
			return true;
	}
	return false;
}

static void SV_CoopSharedRememberLevelProgress (
	edict_t *source, const sv_coop_shared_inventory_t *after)
{
	static const char *name_fields[4] = {
		"ckeyname1", "ckeyname2", "ckeyname3", "ckeyname4"};
	static const char *skin_fields[4] = {
		"ckeyskin1", "ckeyskin2", "ckeyskin3", "ckeyskin4"};
	int i;

	if (!source || !after)
		return;
	if (!sv_coop_shared_level_progress_valid)
		sv_coop_shared_level_progress.jumpboots = after->jumpboots;
	sv_coop_shared_level_progress.items =
		after->items & SV_CoopSharedStockKeyMask();
	if (SV_CoopUsesCountedKeys() && after->worldtype_valid)
	{
		sv_coop_shared_level_progress.worldtype_valid = true;
		sv_coop_shared_level_progress.worldtype = after->worldtype;
	}
	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
	{
		int key_mask = SV_CoopSharedExtraKeyMask(sv_coop_shared_fields[i].name);
		if (!after->extra[i].valid)
			continue;
		if (key_mask)
		{
			sv_coop_shared_level_progress.extra[i].valid = true;
			sv_coop_shared_level_progress.extra[i].bits =
				after->extra[i].bits & key_mask;
		}
		else if (!q_strcasecmp(sv_coop_shared_fields[i].name, "items_movemod"))
		{
			sv_coop_shared_level_progress.extra[i].valid = true;
			sv_coop_shared_level_progress.extra[i].bits = after->extra[i].bits;
		}
		else if (sv_coop_shared_fields[i].policy == SV_COOP_SHARED_PROGRESS_MAX)
		{
			sv_coop_shared_level_progress.extra[i].valid = true;
			sv_coop_shared_level_progress.extra[i].value = q_max(
				sv_coop_shared_level_progress.extra[i].value,
				after->extra[i].value);
		}
		else if (SV_CoopUsesCountedKeys() &&
			 SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name))
		{
			sv_coop_shared_level_progress.extra[i].valid = true;
			sv_coop_shared_level_progress.extra[i].value = after->extra[i].value;
		}
	}

	for (i = 0; i < 4; ++i)
	{
		ddef_t *def = ED_FindField(name_fields[i]);
		eval_t *val;
		if (def && ((def->type & ~DEF_SAVEGLOBAL) == ev_string) &&
		    (val = GetEdictFieldValue(source, def->ofs)) && val->string)
			sv_coop_shared_ckey_names[i] = val->string;
		def = ED_FindField(skin_fields[i]);
		if (def && ((def->type & ~DEF_SAVEGLOBAL) == ev_float) &&
		    (val = GetEdictFieldValue(source, def->ofs)))
			sv_coop_shared_ckey_skins[i] = val->_float;
	}
	sv_coop_shared_level_progress_valid = true;
}

static qboolean SV_CoopSharedIsLivingPlayer (edict_t *player)
{
	return SV_IsCoopInventoryClient(player) && player->v.health > 0 &&
		player->v.deadflag == DEAD_NO;
}

/*
 * Apply only the canonical shared-key subset.  Weapons, ammo, powerups, and
 * map-specific non-key fields remain owned by the player's normal inventory.
 * Exact replacement matters here: a door consumption must clear a key just as
 * reliably as a pickup grants one.
 */
static void SV_CoopSharedApplyCanonicalKeys (edict_t *player)
{
	int	i, type;
	eval_t	*val;

	if (!player || player->free || !sv_coop_shared_level_progress_valid)
		return;

	player->v.items = ((int)player->v.items & ~SV_CoopSharedStockKeyMask()) |
		(sv_coop_shared_level_progress.items & SV_CoopSharedStockKeyMask());
	if (SV_CoopUsesCountedKeys() &&
	    sv_coop_shared_level_progress.worldtype_valid)
	{
		SV_CoopSharedSetWorldKeyCount(player, false,
			SV_CoopSharedWorldSilverCount(
				sv_coop_shared_level_progress.worldtype));
		SV_CoopSharedSetWorldKeyCount(player, true,
			SV_CoopSharedWorldGoldCount(
				sv_coop_shared_level_progress.worldtype));
	}

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
	{
		const sv_coop_shared_value_t *saved =
			&sv_coop_shared_level_progress.extra[i];
		int key_mask =
			SV_CoopSharedExtraKeyMask(sv_coop_shared_fields[i].name);

		if (!SV_CoopSharedGetField(player, i, &val, &type))
			continue;
		if (key_mask)
		{
			int current = SV_CoopSharedGetExtraBitMask(val, type);
			int bits = saved->valid ? saved->bits : 0;
			SV_CoopSharedSetExtraBitMask(val, type,
				(current & ~key_mask) | (bits & key_mask));
		}
		else if (SV_CoopUsesCountedKeys() &&
			 SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name))
		{
			val->_float = saved->valid ? saved->value : 0.0f;
		}
	}
}

static void SV_CoopSharedApplyCanonicalTeamKeys (void)
{
	edict_t	*authority = NULL;
	int	i;

	for (i = 0; i < svs.maxclients; ++i)
	{
		edict_t *player;

		player = svs.clients[i].edict;
		if (!SV_IsCoopInventoryClient(player))
			continue;
		SV_CoopSharedApplyCanonicalKeys(player);
		if (SV_CoopSharedIsLivingPlayer(player))
		{
			SV_CoopRespawnRefreshClientInventory(player);
			if (!authority)
				authority = player;
		}
		else if (!authority)
		{
			authority = player;
		}
	}

	/* Update only key fields in every existing respawn cache.  Refreshing a
	 * dead player's complete inventory here would discard its pre-death weapons. */
	if (authority)
		SV_CoopRespawnSyncSharedKeys(authority);
}

/*
 * A shared inventory is a team union, not the inventory of whichever player
 * touched the most recent pickup.  Rebuild its key portion after every
 * confirmed gain/loss so keys collected by different players cannot replace
 * one another in late-join and respawn state.
 */
static void SV_CoopSharedRebuildTeamKeys (edict_t *source)
{
	sv_coop_shared_inventory_t	current;
	int	items = 0;
	int	silver = 0, gold = 0;
	int	extra_bits[SV_COOP_SHARED_FIELD_COUNT] = {0};
	float	extra_counts[SV_COOP_SHARED_FIELD_COUNT] = {0};
	qboolean extra_valid[SV_COOP_SHARED_FIELD_COUNT] = {false};
	qboolean worldtype_valid = false;
	int	i, j;

	if (!source || source->free)
		return;

	/* Preserve progression maxima and custom-key presentation metadata from
	 * the accepted transaction, then replace only key ownership below. */
	SV_CaptureCoopSharedInventory(source, &current);
	SV_CoopSharedRememberLevelProgress(source, &current);

	for (i = 0; i < svs.maxclients; ++i)
	{
		edict_t *player = svs.clients[i].edict;

		if (!SV_CoopSharedIsLivingPlayer(player))
			continue;
		SV_CaptureCoopSharedInventory(player, &current);
		items |= current.items & SV_CoopSharedStockKeyMask();
		if (SV_CoopUsesCountedKeys() && current.worldtype_valid)
		{
			worldtype_valid = true;
			silver = q_max(silver,
				SV_CoopSharedWorldSilverCount(current.worldtype));
			gold = q_max(gold,
				SV_CoopSharedWorldGoldCount(current.worldtype));
		}
		for (j = 0; j < SV_COOP_SHARED_FIELD_COUNT; ++j)
		{
			int key_mask =
				SV_CoopSharedExtraKeyMask(sv_coop_shared_fields[j].name);

			if (!current.extra[j].valid)
				continue;
			if (key_mask)
			{
				extra_valid[j] = true;
				extra_bits[j] |= current.extra[j].bits & key_mask;
			}
			else if (SV_CoopUsesCountedKeys() &&
				 SV_CoopSharedIsKeyCountField(
					sv_coop_shared_fields[j].name))
			{
				extra_valid[j] = true;
				extra_counts[j] = q_max(extra_counts[j],
					current.extra[j].value);
			}
		}
	}

	sv_coop_shared_level_progress.items = items;
	if (SV_CoopUsesCountedKeys() && worldtype_valid)
	{
		int worldtype = sv_coop_shared_level_progress.worldtype_valid ?
			(int)sv_coop_shared_level_progress.worldtype : 0;
		worldtype = SV_CoopSharedWorldWithSilverCount(worldtype, silver);
		worldtype = SV_CoopSharedWorldWithGoldCount(worldtype, gold);
		sv_coop_shared_level_progress.worldtype_valid = true;
		sv_coop_shared_level_progress.worldtype = (float)worldtype;
	}
	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
	{
		int key_mask =
			SV_CoopSharedExtraKeyMask(sv_coop_shared_fields[i].name);

		if (key_mask)
		{
			sv_coop_shared_level_progress.extra[i].valid = extra_valid[i];
			sv_coop_shared_level_progress.extra[i].bits = extra_bits[i];
		}
		else if (SV_CoopUsesCountedKeys() &&
			 SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name))
		{
			sv_coop_shared_level_progress.extra[i].valid = extra_valid[i];
			sv_coop_shared_level_progress.extra[i].value = extra_counts[i];
		}
	}
	sv_coop_shared_level_progress_valid = true;
	SV_CoopSharedApplyCanonicalTeamKeys();
}

void SV_CoopSharedRebuildGrantedKeys (edict_t *source)
{
	if (!coop.value || !SV_CoopFeatureEnabled(&sv_coop_shared_pickups, true) ||
	    !source || source->free)
		return;

	/* Admin grants enter through host_cmd.c rather than a pickup touch.  Fold
	 * them into the same canonical team state so peers, respawns, and late
	 * joiners see the grant exactly as they would a collected key. */
	SV_CoopSharedRebuildTeamKeys(source);
}

void SV_CoopSharedReconcileClientDeath (edict_t *player)
{
	if (!coop.value || !SV_CoopFeatureEnabled(&sv_coop_shared_pickups, true) ||
	    !player || player->free ||
	    !sv_coop_shared_level_progress_valid)
		return;

	/* Mods may clear, drop, or transfer keys inside PlayerDie.  Copper-family
	 * TransferKeys can additionally duplicate an engine-shared counted key on a
	 * recipient.  The snapshot reflects the last accepted pickup/door
	 * transaction, so restore that exact recognized key state after QuakeC
	 * finishes the death transition.  Classic co-op disables this policy via
	 * sv_coop_shared_pickups/SV_CoopFeatureEnabled above. */
	SV_CoopSharedApplyCanonicalTeamKeys();
}

void SV_CoopSharedApplyToJoiningClient (edict_t *player)
{
	static const char *name_fields[4] = {
		"ckeyname1", "ckeyname2", "ckeyname3", "ckeyname4"};
	static const char *skin_fields[4] = {
		"ckeyskin1", "ckeyskin2", "ckeyskin3", "ckeyskin4"};
	int i, type;
	eval_t *val;

	if (!coop.value || !SV_CoopFeatureEnabled(&sv_coop_shared_pickups, true) ||
	    !player || player->free)
		return;
	/* Weapons picked up on this level before the player arrived. */
	SV_CoopSharedApplyTeamWeapons(player);
	if (!sv_coop_shared_level_progress_valid)
	{
		sv_coop_shared_inventory_t current;
		/* The first Begin after a savegame load seeds the level snapshot from
		 * the restored player; on a fresh map this simply records empty keys. */
		SV_CaptureCoopSharedInventory(player, &current);
		SV_CoopSharedRememberLevelProgress(player, &current);
		SV_CoopRespawnRefreshClientInventory(player);
		return;
	}
	player->v.items = (int)player->v.items |
		sv_coop_shared_level_progress.items;
	if (SV_CoopUsesCountedKeys() &&
	    sv_coop_shared_level_progress.worldtype_valid)
	{
		SV_CoopSharedSetWorldKeyCount(player, false,
			SV_CoopSharedWorldSilverCount(
				sv_coop_shared_level_progress.worldtype));
		SV_CoopSharedSetWorldKeyCount(player, true,
			SV_CoopSharedWorldGoldCount(
				sv_coop_shared_level_progress.worldtype));
	}

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
	{
		const sv_coop_shared_value_t *saved =
			&sv_coop_shared_level_progress.extra[i];
		int key_mask;
		if (!saved->valid || !SV_CoopSharedGetField(player, i, &val, &type))
			continue;
		key_mask = SV_CoopSharedExtraKeyMask(sv_coop_shared_fields[i].name);
		if (key_mask ||
		    !q_strcasecmp(sv_coop_shared_fields[i].name, "items_movemod"))
		{
			SV_CoopSharedSetExtraBitMask(val, type,
				SV_CoopSharedGetExtraBitMask(val, type) | saved->bits);
		}
		else if (sv_coop_shared_fields[i].policy == SV_COOP_SHARED_PROGRESS_MAX ||
			 (SV_CoopUsesCountedKeys() &&
			  SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name)))
		{
			val->_float = q_max(val->_float, saved->value);
		}
	}

	for (i = 0; i < 4; ++i)
	{
		ddef_t *def;
		if (sv_coop_shared_ckey_names[i] &&
		    (def = ED_FindField(name_fields[i])) &&
		    ((def->type & ~DEF_SAVEGLOBAL) == ev_string))
		{
			val = GetEdictFieldValue(player, def->ofs);
			if (val)
				val->string = sv_coop_shared_ckey_names[i];
		}
		def = ED_FindField(skin_fields[i]);
		if (def && ((def->type & ~DEF_SAVEGLOBAL) == ev_float))
		{
			val = GetEdictFieldValue(player, def->ofs);
			if (val)
				val->_float = sv_coop_shared_ckey_skins[i];
		}
	}
	/* A saved player may reconnect after the team spent a key.  Their old
	 * snapshot is not a new pickup: use today's exact team key state, while
	 * retaining the additive handling above for non-key progression. */
	SV_CoopSharedApplyCanonicalKeys(player);
	SV_CoopSharedApplyJumpBoots(player, &sv_coop_shared_level_progress.jumpboots);
	SV_CoopRespawnRefreshClientInventory(player);
}

static void SV_CaptureCoopSharedInventory (edict_t *player, sv_coop_shared_inventory_t *inventory)
{
	int	i, type;
	eval_t	*val;

	memset(inventory, 0, sizeof(*inventory));
	if (!player || player->free)
		return;

	inventory->items = (int)player->v.items & SV_CoopSharedItemMask();
	inventory->ammo_shells = player->v.ammo_shells;
	inventory->ammo_nails = player->v.ammo_nails;
	inventory->ammo_rockets = player->v.ammo_rockets;
	inventory->ammo_cells = player->v.ammo_cells;
	if (SV_CoopSharedGetWorldType(player, &val, &type))
	{
		inventory->worldtype_valid = true;
		inventory->worldtype = type == ev_ext_integer ? (float)val->_int : val->_float;
	}

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; i++)
	{
		if (!SV_CoopSharedGetField(player, i, &val, &type))
			continue;

		inventory->extra[i].valid = true;
		if (sv_coop_shared_fields[i].policy == SV_COOP_SHARED_BITMASK)
		{
			if (type == ev_ext_integer)
				inventory->extra[i].bits = val->_int & sv_coop_shared_fields[i].mask;
			else
				inventory->extra[i].bits = (int)val->_float & sv_coop_shared_fields[i].mask;
			inventory->extra[i].bits &= ~SV_CoopTimedPowerupBits (sv_coop_shared_fields[i].name);
		}
		else
		{
			inventory->extra[i].value = val->_float;
		}
	}
	SV_CoopSharedCaptureJumpBoots(player, inventory);
}

void SV_CoopSharedMergeRestoredClient (edict_t *source)
{
	static const char *name_fields[4] = {
		"ckeyname1", "ckeyname2", "ckeyname3", "ckeyname4"};
	static const char *skin_fields[4] = {
		"ckeyskin1", "ckeyskin2", "ckeyskin3", "ckeyskin4"};
	sv_coop_shared_inventory_t current;
	int i;

	if (!coop.value || !SV_CoopFeatureEnabled(&sv_coop_shared_pickups, true) ||
	    !source || source->free)
		return;
	SV_CaptureCoopSharedInventory(source, &current);
	if (!sv_coop_shared_level_progress_valid)
	{
		SV_CoopSharedRememberLevelProgress(source, &current);
	}
	else
	{
		/* Preserve one restored bundle, never synthesize a tier by field maxima. */
		if (!SV_CoopSharedJumpBootLive(&sv_coop_shared_level_progress.jumpboots))
			sv_coop_shared_level_progress.jumpboots = current.jumpboots;
		sv_coop_shared_level_progress.items = CoopInventoryPolicy_UnionBits(
			sv_coop_shared_level_progress.items,
			current.items & SV_CoopSharedStockKeyMask());
		if (SV_CoopUsesCountedKeys() && current.worldtype_valid)
		{
			int saved_world = sv_coop_shared_level_progress.worldtype_valid
				? (int)sv_coop_shared_level_progress.worldtype : 0;
			saved_world = SV_CoopSharedWorldWithSilverCount(saved_world,
				q_max(SV_CoopSharedWorldSilverCount(saved_world),
				      SV_CoopSharedWorldSilverCount(current.worldtype)));
			saved_world = SV_CoopSharedWorldWithGoldCount(saved_world,
				q_max(SV_CoopSharedWorldGoldCount(saved_world),
				      SV_CoopSharedWorldGoldCount(current.worldtype)));
			sv_coop_shared_level_progress.worldtype_valid = true;
			sv_coop_shared_level_progress.worldtype = (float)saved_world;
		}
		for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
		{
			sv_coop_shared_value_t *saved =
				&sv_coop_shared_level_progress.extra[i];
			int key_mask =
				SV_CoopSharedExtraKeyMask(sv_coop_shared_fields[i].name);
			if (!current.extra[i].valid)
				continue;
			if (key_mask ||
			    !q_strcasecmp(sv_coop_shared_fields[i].name, "items_movemod"))
			{
				saved->valid = true;
				saved->bits = CoopInventoryPolicy_UnionBits(saved->bits,
					current.extra[i].bits & (key_mask ? key_mask :
					SV_COOP_SHARED_ALL_BITS));
			}
			else if (sv_coop_shared_fields[i].policy ==
				 SV_COOP_SHARED_PROGRESS_MAX ||
				 (SV_CoopUsesCountedKeys() &&
				  SV_CoopSharedIsKeyCountField(
					sv_coop_shared_fields[i].name)))
			{
				saved->valid = true;
				saved->value = q_max(saved->value, current.extra[i].value);
			}
		}
		for (i = 0; i < 4; ++i)
		{
			ddef_t *def = ED_FindField(name_fields[i]);
			eval_t *val;
			if (def && ((def->type & ~DEF_SAVEGLOBAL) == ev_string) &&
			    (val = GetEdictFieldValue(source, def->ofs)) && val->string)
				sv_coop_shared_ckey_names[i] = val->string;
			def = ED_FindField(skin_fields[i]);
			if (def && ((def->type & ~DEF_SAVEGLOBAL) == ev_float) &&
			    (val = GetEdictFieldValue(source, def->ofs)))
				sv_coop_shared_ckey_skins[i] = val->_float;
		}
	}

	/* A restored player may arrive after an unmatched client seeded an empty
	 * snapshot. Bring every QC-initialized client up to the merged state. */
	for (i = 0; i < svs.maxclients; ++i)
		if (SV_IsCoopInventoryClient(svs.clients[i].edict))
			SV_CoopSharedApplyToJoiningClient(svs.clients[i].edict);
}

static qboolean SV_IsCoopSharedPickupCandidate (edict_t *pickup, edict_t *player)
{
	if (!coop.value || !SV_CoopFeatureEnabled(&sv_coop_shared_pickups, true))
		return false;
	if (!SV_IsCoopInventoryClient(player))
		return false;
	if (!pickup || pickup->free || pickup->v.solid != SOLID_TRIGGER)
		return false;

	/* Classnames are mod-defined and cannot reliably identify progression.
	 * Snapshot every player-trigger touch and share only a verified inventory
	 * delta after QuakeC accepts it. */
	return true;
}

static qboolean SV_CoopSharedInventoryHasAmmoGain (
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after)
{
	int	i;
	const float before_ammo[] = {
		before->ammo_shells, before->ammo_nails, before->ammo_rockets,
		before->ammo_cells};
	const float after_ammo[] = {
		after->ammo_shells, after->ammo_nails, after->ammo_rockets,
		after->ammo_cells};

	if (CoopInventoryPolicy_HasFloatGain(before_ammo, after_ammo,
		sizeof(before_ammo) / sizeof(before_ammo[0])))
		return true;

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
	{
		if (sv_coop_shared_fields[i].policy != SV_COOP_SHARED_MAXFLOAT ||
		    SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name) ||
		    !after->extra[i].valid)
			continue;
		if (CoopInventoryPolicy_HasValueGain(before->extra[i].valid,
			before->extra[i].value, after->extra[i].valid,
			after->extra[i].value))
			return true;
	}

	return false;
}

static qboolean SV_CoopSharedInventoryHasAcceptedGain (
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after,
	const sv_coop_shared_inventory_t *declared,
	qboolean counted_keys)
{
	int	i;
	const float before_ammo[] = {
		before->ammo_shells, before->ammo_nails, before->ammo_rockets,
		before->ammo_cells};
	const float after_ammo[] = {
		after->ammo_shells, after->ammo_nails, after->ammo_rockets,
		after->ammo_cells};

	if (SV_CoopSharedJumpBootGain(before, after, declared))
		return true;
	if (CoopInventoryPolicy_HasAcceptedBaseGain(before->items, after->items,
		before_ammo, after_ammo,
		sizeof(before_ammo) / sizeof(before_ammo[0])) ||
	    SV_CoopSharedInventoryHasAmmoGain(before, after))
		return true;
	if (counted_keys && after->worldtype_valid)
	{
		int	before_silver = before->worldtype_valid ? SV_CoopSharedWorldSilverCount(before->worldtype) : 0;
		int	before_gold = before->worldtype_valid ? SV_CoopSharedWorldGoldCount(before->worldtype) : 0;
		if (SV_CoopSharedWorldSilverCount(after->worldtype) > before_silver ||
		    SV_CoopSharedWorldGoldCount(after->worldtype) > before_gold)
			return true;
	}

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; i++)
	{
		if (!after->extra[i].valid)
			continue;
		if (sv_coop_shared_fields[i].policy == SV_COOP_SHARED_BITMASK)
		{
			int	before_bits = before->extra[i].valid ? before->extra[i].bits : 0;
			if (CoopInventoryPolicy_AddedBits(before_bits,
				after->extra[i].bits) != 0)
				return true;
		}
		else if ((!SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name) ||
			  counted_keys) &&
			 CoopInventoryPolicy_HasValueGain(before->extra[i].valid,
				before->extra[i].value, after->extra[i].valid,
				after->extra[i].value))
		{
			/* Extra ammo proves that a duplicate mod weapon was accepted;
			 * counted-key fields prove a quantity pickup.  Neither value is
			 * copied unless its policy below explicitly permits it. */
			return true;
		}
	}

	return false;
}

static qboolean SV_CoopSharedInventoryHasKeyGain (
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after,
	qboolean counted_keys)
{
	int	i;
	int	before_items = before->items;
	int	after_items = after->items;

	if ((CoopInventoryPolicy_AddedBits(before_items, after_items) &
		SV_CoopSharedStockKeyMask()) != 0)
		return true;
	if (counted_keys && after->worldtype_valid)
	{
		int	before_silver = before->worldtype_valid ? SV_CoopSharedWorldSilverCount(before->worldtype) : 0;
		int	before_gold = before->worldtype_valid ? SV_CoopSharedWorldGoldCount(before->worldtype) : 0;

		if (SV_CoopSharedWorldSilverCount(after->worldtype) > before_silver ||
		    SV_CoopSharedWorldGoldCount(after->worldtype) > before_gold)
			return true;
	}

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
	{
		int	key_mask = SV_CoopSharedExtraKeyMask(sv_coop_shared_fields[i].name);
		int	before_bits;
		int	gain;

		if (counted_keys &&
		    SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name) &&
		    after->extra[i].valid &&
		    after->extra[i].value >
			(before->extra[i].valid ? before->extra[i].value : 0.0f))
			return true;
		if (!key_mask || !after->extra[i].valid)
			continue;
		before_bits = before->extra[i].valid ? before->extra[i].bits : 0;
		gain = CoopInventoryPolicy_AddedBits(before_bits,
			after->extra[i].bits);
		if (gain & key_mask)
			return true;
	}

	return false;
}

static void SV_CoopSharedApplyInventoryGain (
	edict_t *player,
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after,
	const sv_coop_shared_inventory_t *declared,
	int declared_weapon_bits,
	qboolean share_key_counts,
	qboolean key_gain,
	qboolean direct_weapon_touch)
{
	int	i, type, gain;
	eval_t	*val;
	qboolean	ammo_gain;

	if (!SV_IsCoopInventoryClient(player))
		return;

	ammo_gain = SV_CoopSharedInventoryHasAmmoGain(before, after);

	/* Exact QuakeC deltas are authoritative.  A pickup declaration is used
	 * only in a matching accepted domain: ammo growth through the progs'
	 * direct weapon_touch confirms a duplicate weapon, while a key delta/count
	 * confirms a counted key.  This avoids treating unrelated SOLID_TRIGGER
	 * mapper fields as inventory. */
	gain = CoopInventoryPolicy_AddedBits(before->items, after->items);
	if (ammo_gain && direct_weapon_touch)
	{
		gain |= CoopInventoryPolicy_ConfirmedDeclaredBits(after->items,
			declared->items, SV_CoopSharedItemMask() &
			~SV_CoopSharedStockKeyMask());
		/* AD-style pickups declare the granted stock weapon in self.weapon
		 * instead of self.items.  Only trust it after the progs' exact
		 * weapon_touch accepted the pickup and changed ammo, and intersect it
		 * with ownership the source player actually has after the touch. */
		gain |= CoopInventoryPolicy_ConfirmedDeclaredBits(after->items,
			declared_weapon_bits, SV_CoopSharedItemMask() &
			~SV_CoopSharedStockKeyMask());
	}
	if (key_gain)
		gain |= CoopInventoryPolicy_ConfirmedDeclaredBits(after->items,
			declared->items, SV_CoopSharedStockKeyMask());
	if (gain)
		player->v.items = CoopInventoryPolicy_UnionBits(
			(int)player->v.items, gain);

	if (share_key_counts && after->worldtype_valid)
	{
		int	before_silver = before->worldtype_valid ? SV_CoopSharedWorldSilverCount(before->worldtype) : 0;
		int	before_gold = before->worldtype_valid ? SV_CoopSharedWorldGoldCount(before->worldtype) : 0;
		int	after_silver = SV_CoopSharedWorldSilverCount(after->worldtype);
		int	after_gold = SV_CoopSharedWorldGoldCount(after->worldtype);

		if (after_silver > before_silver)
		{
			eval_t	*world_val;
			int	world_type;
			int	current_silver = 0;

			if (SV_CoopSharedGetWorldType(player, &world_val, &world_type))
				current_silver = SV_CoopSharedWorldSilverCount(world_type == ev_ext_integer ? (float)world_val->_int : world_val->_float);
			SV_CoopSharedSetWorldKeyCount(player, false, q_max(current_silver, after_silver));
		}
		if (after_gold > before_gold)
		{
			eval_t	*world_val;
			int	world_type;
			int	current_gold = 0;

			if (SV_CoopSharedGetWorldType(player, &world_val, &world_type))
				current_gold = SV_CoopSharedWorldGoldCount(world_type == ev_ext_integer ? (float)world_val->_int : world_val->_float);
			SV_CoopSharedSetWorldKeyCount(player, true, q_max(current_gold, after_gold));
		}
	}

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; i++)
	{
		if (!SV_CoopSharedGetField(player, i, &val, &type))
			continue;

		if (sv_coop_shared_fields[i].policy == SV_COOP_SHARED_BITMASK)
		{
			int	before_bits = before->extra[i].valid ? before->extra[i].bits : 0;

			gain = after->extra[i].valid ?
				CoopInventoryPolicy_AddedBits(before_bits,
					after->extra[i].bits) : 0;
			if (ammo_gain && direct_weapon_touch && declared->extra[i].valid &&
			    after->extra[i].valid)
				gain |= CoopInventoryPolicy_ConfirmedDeclaredBits(
					after->extra[i].bits, declared->extra[i].bits,
					SV_COOP_SHARED_ALL_BITS);
			if (key_gain && declared->extra[i].valid && after->extra[i].valid)
				gain |= CoopInventoryPolicy_ConfirmedDeclaredBits(
					after->extra[i].bits, declared->extra[i].bits,
					SV_CoopSharedExtraKeyMask(sv_coop_shared_fields[i].name));
			if (i == SV_COOP_MODITEMS_INDEX && (gain & SV_COOP_JUMPBOOTS_BIT) &&
			    SV_CoopSharedJumpBootNamespace())
				gain &= ~SV_COOP_JUMPBOOTS_BIT;
			if (!gain)
				continue;

			if (type == ev_ext_integer)
				val->_int = CoopInventoryPolicy_UnionBits(val->_int, gain);
			else
				val->_float = (float)CoopInventoryPolicy_UnionBits(
					(int)val->_float, gain);
		}
		else
		{
			float	before_value = before->extra[i].valid ? before->extra[i].value : 0.0f;

			if (!after->extra[i].valid || after->extra[i].value <= before_value)
				continue;
			if (sv_coop_shared_fields[i].policy == SV_COOP_SHARED_PROGRESS_MAX)
			{
				val->_float = q_max(val->_float, after->extra[i].value);
				continue;
			}
			if (SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name) && !share_key_counts)
				continue;
			if (!SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name))
				continue;

			val->_float = q_max(val->_float, after->extra[i].value);
		}
	}
}

static qboolean SV_CoopSharedInventoryHasKeyLoss (
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after)
{
	int	i;

	if ((CoopInventoryPolicy_RemovedBits(before->items, after->items) &
		SV_CoopSharedStockKeyMask()) != 0)
		return true;
	if (SV_CoopUsesCountedKeys() && after->worldtype_valid)
	{
		int	before_silver = before->worldtype_valid ? SV_CoopSharedWorldSilverCount(before->worldtype) : 0;
		int	before_gold = before->worldtype_valid ? SV_CoopSharedWorldGoldCount(before->worldtype) : 0;
		if (SV_CoopSharedWorldSilverCount(after->worldtype) < before_silver ||
		    SV_CoopSharedWorldGoldCount(after->worldtype) < before_gold)
			return true;
	}

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; i++)
	{
		if (!before->extra[i].valid || !after->extra[i].valid)
			continue;
		if (sv_coop_shared_fields[i].policy == SV_COOP_SHARED_BITMASK)
		{
			int	key_mask = SV_CoopSharedExtraKeyMask(sv_coop_shared_fields[i].name);
			if (key_mask && (CoopInventoryPolicy_RemovedBits(
				before->extra[i].bits, after->extra[i].bits) & key_mask) != 0)
				return true;
		}
		else if (SV_CoopUsesCountedKeys() &&
			 SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name) &&
			 after->extra[i].value < before->extra[i].value)
		{
			return true;
		}
	}

	return false;
}

static void SV_CoopSharedApplyKeyLoss (
	edict_t *player,
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after)
{
	int	i, type;
	int	lost_items;
	eval_t	*val;

	if (!SV_IsCoopInventoryClient(player))
		return;

	lost_items = CoopInventoryPolicy_RemovedBits(before->items, after->items) &
		SV_CoopSharedStockKeyMask();
	if (lost_items)
		player->v.items = (int)player->v.items & ~lost_items;

	if (SV_CoopUsesCountedKeys() && after->worldtype_valid)
	{
		int	before_silver = before->worldtype_valid ? SV_CoopSharedWorldSilverCount(before->worldtype) : 0;
		int	before_gold = before->worldtype_valid ? SV_CoopSharedWorldGoldCount(before->worldtype) : 0;
		int	after_silver = SV_CoopSharedWorldSilverCount(after->worldtype);
		int	after_gold = SV_CoopSharedWorldGoldCount(after->worldtype);

		if (after_silver < before_silver)
			SV_CoopSharedSetWorldKeyCount(player, false, after_silver);
		if (after_gold < before_gold)
			SV_CoopSharedSetWorldKeyCount(player, true, after_gold);
	}

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; i++)
	{
		if (!before->extra[i].valid || !after->extra[i].valid)
			continue;
		if (!SV_CoopSharedGetField(player, i, &val, &type))
			continue;

		if (sv_coop_shared_fields[i].policy == SV_COOP_SHARED_BITMASK)
		{
			int	key_mask = SV_CoopSharedExtraKeyMask(sv_coop_shared_fields[i].name);
			int	lost_bits;
			int	current_bits;

			if (!key_mask)
				continue;
			lost_bits = CoopInventoryPolicy_RemovedBits(before->extra[i].bits,
				after->extra[i].bits) & key_mask;
			if (!lost_bits)
				continue;

			current_bits = SV_CoopSharedGetExtraBitMask(val, type);
			SV_CoopSharedSetExtraBitMask(val, type, current_bits & ~lost_bits);
		}
		else if (SV_CoopUsesCountedKeys() &&
			 SV_CoopSharedIsKeyCountField(sv_coop_shared_fields[i].name) &&
			 after->extra[i].value < before->extra[i].value)
		{
			val->_float = after->extra[i].value;
		}
	}
}

static void SV_SyncCoopSharedKeyLoss (
	edict_t *source,
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after)
{
	int	i;

	if (!coop.value || !SV_IsCoopInventoryClient(source))
		return;
	if (!SV_CoopSharedInventoryHasKeyLoss(before, after))
		return;

	for (i = 1; i <= svs.maxclients; i++)
	{
		edict_t	*client = EDICT_NUM(i);
		SV_CoopSharedApplyKeyLoss(client, before, after);
	}

	SV_CoopSharedRebuildTeamKeys(source);
}

static int SV_CoopSharedClientIndex (edict_t *client)
{
	int	num;

	if (!SV_IsCoopInventoryClient(client))
		return -1;

	num = NUM_FOR_EDICT(client);
	if (num < 1 || num > svs.maxclients || num > MAX_SCOREBOARD)
		return -1;
	return num - 1;
}

qboolean SV_CoopSharedBeginClientTouch (edict_t *client)
{
	int	index;

	if (!coop.value || !SV_CoopFeatureEnabled(&sv_coop_shared_pickups, true))
		return false;
	/* A dead client has no consumable inventory.  In particular, do not let a
	 * corpse touching another trigger establish the "before" side of a key
	 * consumption transaction. */
	if (!client || client->v.health <= 0 || client->v.deadflag != DEAD_NO)
		return false;

	index = SV_CoopSharedClientIndex(client);
	if (index < 0)
		return false;

	if (sv_coop_shared_touch_depth[index] == 0)
	{
		SV_CaptureCoopSharedInventory(client, &sv_coop_shared_touch_before[index]);
		sv_coop_shared_touch_valid[index] = true;
	}
	sv_coop_shared_touch_depth[index]++;
	return true;
}

void SV_CoopSharedEndClientTouch (edict_t *client)
{
	int	index;
	sv_coop_shared_inventory_t	after;

	index = SV_CoopSharedClientIndex(client);
	if (index < 0)
		return;
	if (!sv_coop_shared_touch_valid[index])
		return;
	if (sv_coop_shared_touch_depth[index] <= 0)
	{
		sv_coop_shared_touch_valid[index] = false;
		return;
	}
	sv_coop_shared_touch_depth[index]--;
	if (sv_coop_shared_touch_depth[index] > 0)
		return;

	/* Door/trigger scripts legitimately remove shared keys, but lethal touches
	 * also commonly clear the player's whole inventory.  The latter is death
	 * state, not progression: propagating it makes every player lose keys and
	 * overwrites the remembered level inventory before respawn can restore it. */
	if (client->v.health <= 0 || client->v.deadflag != DEAD_NO)
	{
		sv_coop_shared_touch_valid[index] = false;
		return;
	}

	SV_CaptureCoopSharedInventory(client, &after);
	SV_SyncCoopSharedKeyLoss(client, &sv_coop_shared_touch_before[index], &after);
	sv_coop_shared_touch_valid[index] = false;
}

/* Fold one accepted pickup's weapon gain into the level's team weapon set.
 * Uses the same confirmation rules as SV_CoopSharedApplyInventoryGain, so the
 * set never contains a weapon that was not actually shared with peers. */
static void SV_CoopSharedRememberTeamWeapons (
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after,
	const sv_coop_shared_inventory_t *declared,
	int declared_weapon_bits,
	qboolean direct_weapon_touch)
{
	int		i, gain, mask;
	qboolean	confirmed;

	confirmed = direct_weapon_touch &&
		SV_CoopSharedInventoryHasAmmoGain(before, after);
	mask = SV_CoopSharedTeamWeaponItemMask();
	gain = CoopInventoryPolicy_AddedBits(before->items, after->items);
	if (confirmed)
	{
		gain |= CoopInventoryPolicy_ConfirmedDeclaredBits(after->items,
			declared->items, mask);
		gain |= CoopInventoryPolicy_ConfirmedDeclaredBits(after->items,
			declared_weapon_bits, mask);
	}
	sv_coop_shared_team_weapon_items |= gain & mask;

	for (i = 0; i < SV_COOP_SHARED_FIELD_COUNT; ++i)
	{
		int before_bits;

		mask = SV_CoopSharedTeamWeaponExtraMask(i);
		if (!mask || !after->extra[i].valid)
			continue;
		before_bits = before->extra[i].valid ? before->extra[i].bits : 0;
		gain = CoopInventoryPolicy_AddedBits(before_bits, after->extra[i].bits);
		if (confirmed && declared->extra[i].valid)
			gain |= CoopInventoryPolicy_ConfirmedDeclaredBits(
				after->extra[i].bits, declared->extra[i].bits,
				SV_COOP_SHARED_ALL_BITS);
		gain &= mask;
		if (!gain)
			continue;
		/* AD: the Shadow Axe and the Grapple Hook replace each other. */
		if (i == SV_COOP_MODITEMS_INDEX && SV_CoopSharedHasADUpgrades())
		{
			if (gain & SV_COOP_AD_UPGRADE_AXE)
				sv_coop_shared_team_weapon_extra[i] &= ~SV_COOP_AD_UPGRADE_GHOOK;
			if (gain & SV_COOP_AD_UPGRADE_GHOOK)
				sv_coop_shared_team_weapon_extra[i] &= ~SV_COOP_AD_UPGRADE_AXE;
		}
		sv_coop_shared_team_weapon_extra[i] |= gain;
	}
}

static void SV_ShareCoopPickupInventory (
	edict_t *pickup,
	edict_t *source,
	const sv_coop_shared_inventory_t *before,
	const sv_coop_shared_inventory_t *after,
	const sv_coop_shared_inventory_t *declared,
	int declared_weapon_bits,
	qboolean direct_weapon_touch)
{
	int		i;
	const char	*classname;
	qboolean	share_key_counts;
	qboolean	key_gain;
	qboolean	boots_gain;

	if (!pickup || !declared)
		return;

	classname = pickup->v.classname ? PR_GetString(pickup->v.classname) : "trigger";
	share_key_counts = SV_CoopUsesCountedKeys();

	if (!SV_CoopSharedInventoryHasAcceptedGain(before, after, declared, share_key_counts))
		return;
	key_gain = SV_CoopSharedInventoryHasKeyGain(before, after,
		share_key_counts);
	boots_gain = SV_CoopSharedJumpBootGain(before, after, declared);

	for (i = 1; i <= svs.maxclients; i++)
	{
		edict_t	*client = EDICT_NUM(i);

		SV_CoopSharedApplyInventoryGain(client, before, after, declared,
			declared_weapon_bits, share_key_counts, key_gain,
			direct_weapon_touch);
		if (key_gain)
			SV_CoopSharedCopyCustomKeyMetadata(source, client, before, after);
		if (boots_gain)
			SV_CoopSharedApplyJumpBoots(client, &after->jumpboots);
	}

	SV_CoopSharedRememberTeamWeapons(before, after, declared,
		declared_weapon_bits, direct_weapon_touch);
	if (key_gain)
		SV_CoopSharedRebuildTeamKeys(source);
	else if (SV_CoopSharedHasPersistentProgressGain(before, after))
		SV_CoopSharedRememberLevelProgress(source, after);
	if (boots_gain)
	{
		sv_coop_shared_level_progress.jumpboots = after->jumpboots;
		sv_coop_shared_level_progress_valid = true;
	}

	Con_DPrintf("coop pickup share: %s from %s\n",
		classname,
		source && source->v.netname ? PR_GetString(source->v.netname) : "client");
}

/*
====================
SV_TouchLinks

ericw -- copy the touching edicts to an array (on the hunk) so we can avoid
iteating the trigger_edicts linked list while calling PR_ExecuteProgram
which could potentially corrupt the list while it's being iterated.
Based on code from Spike.
====================
*/
static void SV_TouchLinks (edict_t *ent)
{
	int old_self, old_other;
	int listcount, retainedcount;

	assert_always (!ent->free);

	// Make a list of edicts num to take less stack space that edict_t*
	// TODO : can list be a static variable ? SV_TouchLinks is only called from the main thread,
	// but it is unclear if recursion could happen.
	TEMP_ALLOC (uint16_t, list, qcvm->num_edicts);

	listcount = 0;
	SV_AreaTriggerEdicts (ent, qcvm->areanodes, ent->v.absmin, ent->v.absmax,
		list, &listcount, qcvm->num_edicts, NULL);
	SV_ClearRecentTeleportTriggerIfExited (ent, list, listcount);
	ED_Retain (ent);

	retainedcount = 0;
	for (int i = 0; i < listcount; i++)
	{
		edict_t *touch = EDICT_NUM (list[i]);
		if (touch->free || touch == ent)
			continue;

		ED_Retain (touch);
		list[retainedcount++] = list[i];
	}

	old_self = pr_global_struct->self;
	old_other = pr_global_struct->other;

	for (int i = 0; i < retainedcount; i++)
	{
		edict_t *touch = EDICT_NUM (list[i]);
		qboolean coop_inventory_client, shared_pickup, shared_touch_sync;
		qboolean direct_weapon_touch, weapon_targetfix, pickup_targetfix;
		qboolean targetlog, progression_respawn;
		qboolean capture_inventory, target_accepted, target_called;
		int declared_weapon_bits;
		sv_coop_shared_inventory_t shared_before, shared_after, shared_declared;
		sv_coop_target_state_t targets_before;
		sv_coop_supply_touch_t supply_before;
		func_t pickup_touch, pickup_use;

		// Touch only live triggers that still overlap the entity.
		if (touch->free || touch == ent)
			continue;
		if (!touch->v.touch || touch->v.solid != SOLID_TRIGGER)
			continue;
		if (ent->v.absmin[0] > touch->v.absmax[0] || ent->v.absmin[1] > touch->v.absmax[1] || ent->v.absmin[2] > touch->v.absmax[2] ||
			ent->v.absmax[0] < touch->v.absmin[0] || ent->v.absmax[1] < touch->v.absmin[1] || ent->v.absmax[2] < touch->v.absmin[2])
			continue;
		if (SV_ShouldSkipRecentTeleportTrigger (touch, ent))
			continue;
		if (SV_ShouldSuppressCoopTelefrag (touch, ent))
			continue;

		coop_inventory_client = coop.value && SV_IsCoopInventoryClient (ent);
		shared_pickup = SV_IsCoopSharedPickupCandidate (touch, ent);
		weapon_targetfix = SV_IsCoopWeaponTargetFixCandidate (touch, ent);
		pickup_targetfix = SV_IsCoopPickupTargetFixCandidate (touch, ent);
		targetlog = coop_inventory_client && sv_coop_pickup_targetlog.value &&
			touch->v.classname;
		if (weapon_targetfix || pickup_targetfix || targetlog)
			SV_CaptureCoopTargetState (touch, &targets_before);
		else
			memset (&targets_before, 0, sizeof (targets_before));
		weapon_targetfix = weapon_targetfix && targets_before.has_any;
		pickup_targetfix = pickup_targetfix && targets_before.has_any;
		targetlog = targetlog && targets_before.has_any;
		SV_CaptureCoopSupply (touch, ent, &supply_before);
		progression_respawn = SV_IsCoopProgressionRespawnCandidate (touch, ent);
		pickup_touch = touch->v.touch;
		pickup_use = touch->v.use;
		capture_inventory = shared_pickup || weapon_targetfix || pickup_targetfix;
		direct_weapon_touch = shared_pickup &&
			SV_IsDirectWeaponTouch (touch->v.touch);
		declared_weapon_bits = 0;
		if (capture_inventory)
			SV_CaptureCoopSharedInventory (ent, &shared_before);
		if (shared_pickup)
		{
			SV_CaptureCoopSharedInventory (touch, &shared_declared);
			declared_weapon_bits = (int)touch->v.weapon &
				(SV_CoopSharedItemMask() & ~SV_CoopSharedStockKeyMask());
		}
		shared_touch_sync = SV_CoopSharedBeginClientTouch (ent);

		pr_global_struct->self = EDICT_TO_PROG (touch);
		pr_global_struct->other = EDICT_TO_PROG (ent);
		pr_global_struct->time = qcvm->time;
		vec3_t origin_before;
		const qboolean executed_teleport = SV_IsTeleportTrigger (touch);
		const int resetinv_items = (int)ent->v.items;
		const float resetinv_moditems = SV_CoopResetInvModItems (ent);
		VectorCopy (ent->v.origin, origin_before);
		if (coop_inventory_client)
		{
			sv_coop_boots_touch_t boots_before;
			SV_CoopBootsTouchCapture (ent, &boots_before);
			if (!SV_CoopPickupTouch (touch, ent))
				break;
			SV_CoopBootsTouchRepair (ent, &boots_before);
		}
		else
			PR_ExecuteProgram (touch->v.touch);
		SV_CoopResetInvTouch (touch, ent, resetinv_items, resetinv_moditems);
		SV_RecordRecentTeleportTrigger (touch, ent, origin_before,
			executed_teleport);

		if (capture_inventory)
			SV_CaptureCoopSharedInventory (ent, &shared_after);
		target_accepted = (weapon_targetfix || pickup_targetfix) &&
			SV_CoopSharedInventoryHasAcceptedGain (&shared_before, &shared_after,
				shared_pickup ? &shared_declared : NULL,
				SV_CoopUsesCountedKeys());
		if (shared_pickup)
		{
			SV_ShareCoopPickupInventory (touch, ent, &shared_before,
				&shared_after, &shared_declared, declared_weapon_bits,
				direct_weapon_touch);
		}
		if (shared_touch_sync)
			SV_CoopSharedEndClientTouch (ent);

		if ((weapon_targetfix || pickup_targetfix) && target_accepted &&
			!touch->free && touch->v.solid == SOLID_TRIGGER &&
			SV_CoopTargetStateUnchanged (touch, &targets_before))
		{
			target_called = false;
			if (!SV_CoopPickupUseTargets (touch, ent, &target_called))
				break;
			if (target_called && !touch->free)
				SV_ClearMatchingCoopTargets (touch, &targets_before);
		}
		if (targetlog && !touch->free && touch->v.solid == SOLID_TRIGGER &&
			SV_CoopTargetStateUnchanged (touch, &targets_before))
			SV_LogCoopPickupTargets (touch, ent, "still has unchanged targets");
		SV_FinishCoopSupply (touch, &supply_before);
		if (progression_respawn)
			SV_ScheduleCoopPickupRespawn (touch,
				sv_coop_progression_item_respawn_time.value,
				"sv_coop_progression_item_respawn", pickup_touch, pickup_use);

		// Stop after the moving entity is removed.
		if (ent->free)
			break;
	}

	pr_global_struct->self = old_self;
	pr_global_struct->other = old_other;

	for (int i = retainedcount - 1; i >= 0; i--)
		ED_Release (EDICT_NUM (list[i]));
	ED_Release (ent);

	TEMP_FREE (list);
}

/*
===============
SV_FindTouchedLeafs

===============
*/
void SV_FindTouchedLeafs (edict_t *ent, mnode_t *node)
{
	mplane_t *splitplane;
	mleaf_t	 *leaf;
	int		  sides;
	int		  leafnum;

	if (node->contents == CONTENTS_SOLID)
		return;

	if (ent->num_leafs == MAX_ENT_LEAFS)
		return;

	// add an efrag if the node is a leaf

	if (node->contents < 0)
	{
		leaf = (mleaf_t *)node;
		leafnum = leaf - qcvm->worldmodel->leafs - 1;

		ent->leafnums[ent->num_leafs] = leafnum;
		ent->num_leafs++;
		return;
	}

	// NODE_MIXED

	splitplane = node->plane;
	sides = BOX_ON_PLANE_SIDE (ent->v.absmin, ent->v.absmax, splitplane);

	// recurse down the contacted sides
	if (sides & 1)
		SV_FindTouchedLeafs (ent, node->children[0]);

	if (sides & 2)
		SV_FindTouchedLeafs (ent, node->children[1]);
}

/*
===============
SV_LinkEdict

===============
*/
void SV_LinkEdict (edict_t *ent, qboolean touch_triggers)
{
	areanode_t *node;
	SV_VRWeaponPoseLinked (ent);

	if (ent->area.prev)
		SV_UnlinkEdict (ent); // unlink from old position

	if (ent == qcvm->edicts)
		return; // don't add the world

	if (ent->free)
		return;

	// set the abs box
	if (ent->v.solid == SOLID_BSP && pr_checkextension.value && IsOriginWithinMinMax (ent->v.origin, ent->v.mins, ent->v.maxs) &&
		!IsAxisAlignedDeg (ent->v.angles))
	{ // expand for rotation the lame way. hopefully there's an origin brush in there.
		int	   i;
		float  v1, v2;
		vec3_t max;
		// q2 method
		for (i = 0; i < 3; i++)
		{
			v1 = fabs (ent->v.mins[i]);
			v2 = fabs (ent->v.maxs[i]);
			max[i] = q_max (v1, v2);
		}
		v1 = sqrt (DotProduct (max, max));
		for (i = 0; i < 3; i++)
		{
			ent->v.absmin[i] = ent->v.origin[i] - v1;
			ent->v.absmax[i] = ent->v.origin[i] + v1;
		}
	}
	else
	{
		VectorAdd (ent->v.origin, ent->v.mins, ent->v.absmin);
		VectorAdd (ent->v.origin, ent->v.maxs, ent->v.absmax);
	}

	//
	// to make items easier to pick up and allow them to be grabbed off
	// of shelves, the abs sizes are expanded
	//
	if ((int)ent->v.flags & FL_ITEM)
	{
		ent->v.absmin[0] -= 15;
		ent->v.absmin[1] -= 15;
		ent->v.absmax[0] += 15;
		ent->v.absmax[1] += 15;
	}
	else
	{ // because movement is clipped an epsilon away from an actual edge,
		// we must fully check even when bounding boxes don't quite touch
		ent->v.absmin[0] -= 1;
		ent->v.absmin[1] -= 1;
		ent->v.absmin[2] -= 1;
		ent->v.absmax[0] += 1;
		ent->v.absmax[1] += 1;
		ent->v.absmax[2] += 1;
	}

	// link to PVS leafs
	ent->num_leafs = 0;
	if (ent->v.modelindex)
		SV_FindTouchedLeafs (ent, qcvm->worldmodel->nodes);

	SV_PushGridEntityLinked (ent);

	if (ent->v.solid == SOLID_NOT)
		return;

	// find the first node that the ent's box crosses
	node = qcvm->areanodes;
	while (1)
	{
		if (node->axis == -1)
			break;
		if (ent->v.absmin[node->axis] > node->dist)
			node = node->children[0];
		else if (ent->v.absmax[node->axis] < node->dist)
			node = node->children[1];
		else
			break; // crosses the node
	}

	// link it in

	if (ent->v.solid == SOLID_TRIGGER)
		InsertLinkBefore (&ent->area, &node->trigger_edicts);
	else
		InsertLinkBefore (&ent->area, &node->solid_edicts);

	// if touch_triggers, touch all entities at this node and decend for more
	if (touch_triggers)
		SV_TouchLinks (ent);
}

static unsigned int SV_PMoveContentsMaskFromSkin (float skin)
{
	if (skin == CONTENTS_WATER)
		return CONTENTBIT_WATER;
	if (skin == CONTENTS_LAVA)
		return CONTENTBIT_LAVA;
	if (skin == CONTENTS_SLIME)
		return CONTENTBIT_SLIME;
	if (skin == CONTENTS_SKY)
		return CONTENTBIT_SKY;
	if (skin == CONTENTS_CLIP)
		return CONTENTBIT_CLIP;
	if (skin == CONTENTS_LADDER)
		return CONTENTBIT_LADDER;
	return 0;
}

static qboolean SV_AreaAddPMovePhysents (edict_t *ignore, areanode_t *node,
	const vec3_t boxminmax[2])
{
	link_t *link, *next;
	int axis;

	if (!node || (node->axis < -1 || node->axis > 2))
		return false;

	for (link = node->solid_edicts.next; link != &node->solid_edicts; link = next)
	{
		edict_t *other = EDICT_FROM_AREA (link);
		physent_t *phys;
		int modelindex = 0;
		qmodel_t *model = NULL;

		next = link->next;
		/* SOLID_NOT (including negative-skin snapshot-only solids) is not linked. */
		if (other == ignore || other->v.solid == SOLID_NOT ||
			other->v.solid == SOLID_TRIGGER)
			continue;

		/* Linked BSP abs bounds already include vkQuake's rotated-BSP expansion. */
		if (boxminmax[0][0] > other->v.absmax[0] ||
			boxminmax[0][1] > other->v.absmax[1] ||
			boxminmax[0][2] > other->v.absmax[2] ||
			boxminmax[1][0] < other->v.absmin[0] ||
			boxminmax[1][1] < other->v.absmin[1] ||
			boxminmax[1][2] < other->v.absmin[2])
			continue;

		if (ignore && ignore->v.size[0] && !other->v.size[0])
			continue; // match SV_ClipToLinks: points never interact

		if (ignore && (PROG_TO_EDICT (other->v.owner) == ignore ||
			PROG_TO_EDICT (ignore->v.owner) == other))
			continue;
		if (SV_ShouldSkipCoopPlayerPair (ignore, other) &&
			(ignore->v.mins[0] != ignore->v.maxs[0] ||
			ignore->v.mins[1] != ignore->v.maxs[1] ||
			ignore->v.mins[2] != ignore->v.maxs[2]))
			continue;

		if (pmove.numphysent >= MAX_PHYSENTS)
		{
			sv_pmove_physents_overflowed = true;
			return false;
		}

		if (other->v.solid == SOLID_BSP)
		{
			if (!isfinite (other->v.modelindex) || other->v.modelindex < 1 ||
				other->v.modelindex >= MAX_MODELS ||
				other->v.modelindex != (int)other->v.modelindex || !qcvm->GetModel)
				return false;

			modelindex = (int)other->v.modelindex;
			model = qcvm->GetModel (modelindex);
			if (!model || model->needload || model->type != mod_brush)
				return false;
		}

		phys = &pmove.physents[pmove.numphysent];
		phys->info = NUM_FOR_EDICT (other);
		phys->model = model;
		phys->modelindex = model ? (unsigned int)modelindex : 0;
		VectorCopy (other->v.origin, phys->origin);
		VectorCopy (other->v.mins, phys->mins);
		VectorCopy (other->v.maxs, phys->maxs);
		VectorCopy (other->v.angles, phys->angles);
		phys->forcecontentsmask = SV_PMoveContentsMaskFromSkin (other->v.skin);
		pmove.numphysent++;
	}

	axis = node->axis;
	if (axis == -1)
		return true;

	/* Include split-plane equality so touching bounds remain candidates. */
	if (boxminmax[1][axis] >= node->dist &&
		(!node->children[0] ||
		 !SV_AreaAddPMovePhysents (ignore, node->children[0], boxminmax)))
		return false;
	if (boxminmax[0][axis] <= node->dist &&
		(!node->children[1] ||
		 !SV_AreaAddPMovePhysents (ignore, node->children[1], boxminmax)))
		return false;

	return true;
}

qboolean sv_pmove_physents_overflowed;

qboolean SV_CollectPMovePhysents (edict_t *ignore, vec3_t boxminmax[2])
{
	int i, ignore_index = -1;

	sv_pmove_physents_overflowed = false;
	memset (pmove.physents, 0, sizeof (pmove.physents));
	pmove.numphysent = 0;
	pmove.skipent = -1;

	if (!qcvm || qcvm != &sv.qcvm || !qcvm->edicts || qcvm->edict_size <= 0 ||
		qcvm->num_edicts <= 0 || !qcvm->worldmodel || qcvm->worldmodel->needload ||
		qcvm->worldmodel->type != mod_brush || !qcvm->GetModel ||
		qcvm->numareanodes <= 0 || qcvm->numareanodes > AREA_NODES || !boxminmax)
		return false;

	for (i = 0; i < 3; i++)
		if (!isfinite (boxminmax[0][i]) || !isfinite (boxminmax[1][i]) ||
			boxminmax[0][i] > boxminmax[1][i])
			return false;

	if (ignore)
	{
		ignore_index = NUM_FOR_EDICT (ignore);
		if (ignore_index <= 0 || ignore_index >= qcvm->num_edicts || ignore->free)
			return false;
	}

	pmove.skipent = ignore_index;
	pmove.physents[0].model = qcvm->worldmodel;
	pmove.physents[0].info = 0;
	pmove.numphysent = 1;

	if (!SV_AreaAddPMovePhysents (ignore, qcvm->areanodes, boxminmax))
	{
		memset (pmove.physents, 0, sizeof (pmove.physents));
		pmove.numphysent = 0;
		return false;
	}

	return true;
}

/*
===============================================================================

POINT TESTING IN HULLS

===============================================================================
*/

/*
==================
SV_HullPointContents

==================
*/
int SV_HullPointContents (hull_t *hull, int num, vec3_t p)
{
	float		 d;
	mclipnode_t *node; // johnfitz -- was dclipnode_t
	mplane_t	*plane;

	while (num >= 0)
	{
		if (num < hull->firstclipnode || num > hull->lastclipnode)
			Sys_Error ("SV_HullPointContents: bad node number");

		node = hull->clipnodes + num;
		plane = hull->planes + node->planenum;

		if (plane->type < 3)
			d = p[plane->type] - plane->dist;
		else
			d = DoublePrecisionDotProduct (plane->normal, p) - plane->dist;
		if (d < 0)
			num = node->children[1];
		else
			num = node->children[0];
	}

	return num;
}

/*
==================
SV_PointContents

==================
*/
int SV_PointContents (vec3_t p)
{
	int cont;

	cont = SV_HullPointContents (&qcvm->worldmodel->hulls[0], 0, p);
	if (cont <= CONTENTS_CURRENT_0 && cont >= CONTENTS_CURRENT_DOWN)
		cont = CONTENTS_WATER;
	return cont;
}

int SV_TruePointContents (vec3_t p)
{
	return SV_HullPointContents (&qcvm->worldmodel->hulls[0], 0, p);
}

int SV_PointContentsAllBsps (vec3_t p, edict_t *forent)
{
	trace_t trace = SV_Move (p, vec3_origin, vec3_origin, p, MOVE_NOMONSTERS | MOVE_HITALLCONTENTS, forent);
	if (trace.contents <= CONTENTS_CURRENT_0 && trace.contents >= CONTENTS_CURRENT_DOWN)
		trace.contents = CONTENTS_WATER;
	return trace.contents;
}

//===========================================================================

/*
============
SV_TestEntityPosition

This could be a lot more efficient...
============
*/
edict_t *SV_TestEntityPosition (edict_t *ent)
{
	trace_t trace;

	trace = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, ent->v.origin, 0, ent);

	if (trace.startsolid)
		return trace.ent ? trace.ent : qcvm->edicts;

	return NULL;
}

/*
===============================================================================

LINE TESTING IN HULLS

===============================================================================
*/
#define VectorNegate(a, b)				 ((b)[0] = -(a)[0], (b)[1] = -(a)[1], (b)[2] = -(a)[2])
#define FloatInterpolate(a, bness, b, c) ((c) = (a) + (b - a) * bness)
#define VectorInterpolate(a, bness, b, c) \
	FloatInterpolate ((a)[0], bness, (b)[0], (c)[0]), FloatInterpolate ((a)[1], bness, (b)[1], (c)[1]), FloatInterpolate ((a)[2], bness, (b)[2], (c)[2])

/*
==================
Q1BSP_RecursiveHullTrace

This does the core traceline/tracebox logic.
This version is from FTE and attempts to be more numerically stable than vanilla.
This is achieved by recursing at the actual decision points instead of vanilla's habit using points that are outside of the child's
volume. It also uses itself to test solidity on the other side of the node, which ensures consistent precision. The actual collision point is (still) biased by
an epsilon, so the end point shouldn't be inside walls either way. FTE's version 'should' be more compatible with vanilla than DP's (which doesn't take care
with allsolid). ezQuake also has a version of this logic, but I trust mine more.
==================
*/
int Q1BSP_RecursiveHullTrace (struct rhtctx_s *ctx, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, trace_t *trace)
{
	mclipnode_t *node;
	mplane_t	*plane;
	float		 t1, t2;
	vec3_t		 mid;
	int			 side;
	float		 midf;
	int			 rht;

reenter:

	if (num < 0)
	{
		/*hit a leaf*/
		trace->contents = num;
		if (ctx->hitcontents & CONTENTMASK_FROMQ1 (num))
		{
			if (trace->allsolid)
				trace->startsolid = true;
			return rht_solid;
		}
		else
		{
			trace->allsolid = false;
			if (num == CONTENTS_EMPTY)
				trace->inopen = true;
			else if (num != CONTENTS_SOLID)
				trace->inwater = true;
			return rht_empty;
		}
	}

	/*its a node*/

	/*get the node info*/
	node = ctx->clipnodes + num;
	plane = ctx->planes + node->planenum;

	if (plane->type < 3)
	{
		t1 = p1[plane->type] - plane->dist;
		t2 = p2[plane->type] - plane->dist;
	}
	else
	{
		t1 = DoublePrecisionDotProduct (plane->normal, p1) - plane->dist;
		t2 = DoublePrecisionDotProduct (plane->normal, p2) - plane->dist;
	}

	/*if its completely on one side, resume on that side*/
	if (t1 >= 0 && t2 >= 0)
	{
		// return Q1BSP_RecursiveHullTrace (hull, node->children[0], p1f, p2f, p1, p2, trace);
		num = node->children[0];
		goto reenter;
	}
	if (t1 < 0 && t2 < 0)
	{
		// return Q1BSP_RecursiveHullTrace (hull, node->children[1], p1f, p2f, p1, p2, trace);
		num = node->children[1];
		goto reenter;
	}

	if (plane->type < 3)
	{
		t1 = ctx->start[plane->type] - plane->dist;
		t2 = ctx->end[plane->type] - plane->dist;
	}
	else
	{
		t1 = DotProduct (plane->normal, ctx->start) - plane->dist;
		t2 = DotProduct (plane->normal, ctx->end) - plane->dist;
	}

	side = t1 < 0;

	midf = t1 / (t1 - t2);
	if (midf < p1f)
		midf = p1f;
	if (midf > p2f)
		midf = p2f;
	VectorInterpolate (ctx->start, midf, ctx->end, mid);

	rht = Q1BSP_RecursiveHullTrace (ctx, node->children[side], p1f, midf, p1, mid, trace);
	if (rht != rht_empty && !trace->allsolid)
		return rht;
	rht = Q1BSP_RecursiveHullTrace (ctx, node->children[side ^ 1], midf, p2f, mid, p2, trace);
	if (rht != rht_solid)
		return rht;

	if (side)
	{
		/*we impacted the back of the node, so flip the plane*/
		trace->plane.dist = -plane->dist;
		VectorNegate (plane->normal, trace->plane.normal);
		midf = (t1 + DIST_EPSILON) / (t1 - t2);
	}
	else
	{
		/*we impacted the front of the node*/
		trace->plane.dist = plane->dist;
		VectorCopy (plane->normal, trace->plane.normal);
		midf = (t1 - DIST_EPSILON) / (t1 - t2);
	}

	t1 = DoublePrecisionDotProduct (trace->plane.normal, ctx->start) - trace->plane.dist;
	t2 = DoublePrecisionDotProduct (trace->plane.normal, ctx->end) - trace->plane.dist;
	midf = (t1 - DIST_EPSILON) / (t1 - t2);

	midf = CLAMP (0, midf, 1);
	trace->fraction = midf;
	VectorCopy (mid, trace->endpos);
	VectorInterpolate (ctx->start, midf, ctx->end, trace->endpos);

	return rht_impact;
}

static qboolean SV_SlowRecursiveHullCheck (hull_t *hull, int num, float p1f, float p2f, vec3_t p1, vec3_t p2, trace_t *trace)
{
	mclipnode_t *node; // johnfitz -- was dclipnode_t
	mplane_t	*plane;
	float		 t1, t2;
	float		 frac;
	int			 i;
	vec3_t		 mid;
	int			 side;
	float		 midf;

	// check for empty
	if (num < 0)
	{
		if (num != CONTENTS_SOLID)
		{
			trace->allsolid = false;
			if (num == CONTENTS_EMPTY)
				trace->inopen = true;
			else
				trace->inwater = true;
		}
		else
			trace->startsolid = true;
		return true; // empty
	}

	if (num < hull->firstclipnode || num > hull->lastclipnode)
		Sys_Error ("SV_RecursiveHullCheck: bad node number");

	//
	// find the point distances
	//
	node = hull->clipnodes + num;
	plane = hull->planes + node->planenum;

	if (plane->type < 3)
	{
		t1 = p1[plane->type] - plane->dist;
		t2 = p2[plane->type] - plane->dist;
	}
	else
	{
		t1 = DoublePrecisionDotProduct (plane->normal, p1) - plane->dist;
		t2 = DoublePrecisionDotProduct (plane->normal, p2) - plane->dist;
	}

#if 1
	if (t1 >= 0 && t2 >= 0)
		return SV_SlowRecursiveHullCheck (hull, node->children[0], p1f, p2f, p1, p2, trace);
	if (t1 < 0 && t2 < 0)
		return SV_SlowRecursiveHullCheck (hull, node->children[1], p1f, p2f, p1, p2, trace);
#else
	if ((t1 >= DIST_EPSILON && t2 >= DIST_EPSILON) || (t2 > t1 && t1 >= 0))
		return SV_SlowRecursiveHullCheck (hull, node->children[0], p1f, p2f, p1, p2, trace);
	if ((t1 <= -DIST_EPSILON && t2 <= -DIST_EPSILON) || (t2 < t1 && t1 <= 0))
		return SV_SlowRecursiveHullCheck (hull, node->children[1], p1f, p2f, p1, p2, trace);
#endif

	// put the crosspoint DIST_EPSILON pixels on the near side
	if (t1 < 0)
		frac = (t1 + DIST_EPSILON) / (t1 - t2);
	else
		frac = (t1 - DIST_EPSILON) / (t1 - t2);
	if (frac < 0)
		frac = 0;
	if (frac > 1)
		frac = 1;

	midf = p1f + (p2f - p1f) * frac;
	for (i = 0; i < 3; i++)
		mid[i] = p1[i] + frac * (p2[i] - p1[i]);

	side = (t1 < 0);

	// move up to the node
	if (!SV_SlowRecursiveHullCheck (hull, node->children[side], p1f, midf, p1, mid, trace))
		return false;

	if (SV_HullPointContents (hull, node->children[side ^ 1], mid) != CONTENTS_SOLID)
		// go past the node
		return SV_SlowRecursiveHullCheck (hull, node->children[side ^ 1], midf, p2f, mid, p2, trace);

	if (trace->allsolid)
		return false; // never got out of the solid area

	//==================
	// the other side of the node is solid, this is the impact point
	//==================
	if (!side)
	{
		VectorCopy (plane->normal, trace->plane.normal);
		trace->plane.dist = plane->dist;
	}
	else
	{
		VectorSubtract (vec3_origin, plane->normal, trace->plane.normal);
		trace->plane.dist = -plane->dist;
	}

	while (SV_HullPointContents (hull, hull->firstclipnode, mid) == CONTENTS_SOLID)
	{ // shouldn't really happen, but does occasionally
		frac -= 0.1;
		if (frac < 0)
		{
			trace->fraction = midf;
			VectorCopy (mid, trace->endpos);
			Con_DPrintf ("backup past 0\n");
			return false;
		}
		midf = p1f + (p2f - p1f) * frac;
		for (i = 0; i < 3; i++)
			mid[i] = p1[i] + frac * (p2[i] - p1[i]);
	}

	trace->fraction = midf;
	VectorCopy (mid, trace->endpos);

	return false;
}

/*
==================
SV_RecursiveHullCheck

Decides if its a simple point test, or does a slightly more expensive check.
==================
*/
qboolean SV_RecursiveHullCheck (hull_t *hull, vec3_t p1, vec3_t p2, trace_t *trace, unsigned int hitcontents)
{
	if (sv_fte_recursivehullckeck.value <= 0.0f || !pr_checkextension.value)
		return SV_SlowRecursiveHullCheck (hull, hull->firstclipnode, 0, 1, p1, p2, trace);
	else if (p1[0] == p2[0] && p1[1] == p2[1] && p1[2] == p2[2])
	{
		/*points cannot cross planes, so do it faster*/
		int c = SV_HullPointContents (hull, hull->firstclipnode, p1);
		trace->contents = c;
		if (hitcontents & CONTENTMASK_FROMQ1 (c))
			trace->startsolid = true;
		else
		{
			trace->allsolid = false;
			if (c == CONTENTS_EMPTY)
				trace->inopen = true;
			else if (c != CONTENTS_SOLID)
				trace->inwater = true;
		}
		return true;
	}
	else
	{
		struct rhtctx_s ctx;
		VectorCopy (p1, ctx.start);
		VectorCopy (p2, ctx.end);
		ctx.clipnodes = hull->clipnodes;
		ctx.planes = hull->planes;
		ctx.hitcontents = hitcontents;
		return Q1BSP_RecursiveHullTrace (&ctx, hull->firstclipnode, 0, 1, p1, p2, trace) != rht_impact;
	}
}

/*
==================
SV_ClipMoveToEntity

Handles selection or creation of a clipping hull, and offseting (and
eventually rotation) of the end points
==================
*/
trace_t SV_ClipMoveToEntity (edict_t *ent, vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, unsigned int hitcontents)
{
	trace_t trace;
	vec3_t	offset;
	vec3_t	start_l, end_l;
	hull_t *hull;

	// fill in a default trace
	memset (&trace, 0, sizeof (trace_t));
	trace.fraction = 1;
	trace.allsolid = true;
	VectorCopy (end, trace.endpos);

	// get the clipping hull
	hull = SV_HullForEntity (ent, mins, maxs, offset);

	VectorSubtract (start, offset, start_l);
	VectorSubtract (end, offset, end_l);

	// trace a line through the apropriate clipping hull
	if (ent->v.solid == SOLID_BSP && pr_checkextension.value && !IsAxisAlignedDeg (ent->v.angles) &&
		qcvm->edicts != ent) // don't rotate the world entity's collisions (its not networked, and some maps are buggy, resulting in screwed collisions)
	{
#define DotProductTranspose(v, m, a) ((v)[0] * (m)[0][a] + (v)[1] * (m)[1][a] + (v)[2] * (m)[2][a])
		vec3_t axis[3], start_r, end_r, tmp;
		AngleVectors (ent->v.angles, axis[0], axis[1], axis[2]);
		VectorInverse (axis[1]);
		start_r[0] = DotProduct (start_l, axis[0]);
		start_r[1] = DotProduct (start_l, axis[1]);
		start_r[2] = DotProduct (start_l, axis[2]);
		end_r[0] = DotProduct (end_l, axis[0]);
		end_r[1] = DotProduct (end_l, axis[1]);
		end_r[2] = DotProduct (end_l, axis[2]);
		SV_RecursiveHullCheck (hull, start_r, end_r, &trace, hitcontents);
		VectorCopy (trace.endpos, tmp);
		trace.endpos[0] = DotProductTranspose (tmp, axis, 0);
		trace.endpos[1] = DotProductTranspose (tmp, axis, 1);
		trace.endpos[2] = DotProductTranspose (tmp, axis, 2);
		VectorCopy (trace.plane.normal, tmp);
		trace.plane.normal[0] = DotProductTranspose (tmp, axis, 0);
		trace.plane.normal[1] = DotProductTranspose (tmp, axis, 1);
		trace.plane.normal[2] = DotProductTranspose (tmp, axis, 2);
	}
	else
		SV_RecursiveHullCheck (hull, start_l, end_l, &trace, hitcontents);

	// fix trace up by the offset
	if (trace.fraction != 1)
		VectorAdd (trace.endpos, offset, trace.endpos);

	// did we clip the move?
	if (trace.fraction < 1 || trace.startsolid)
		trace.ent = ent;

	return trace;
}

//===========================================================================

/*
====================
SV_ClipToLinks

Mins and maxs enclose the entire area swept by the move
====================
*/
static void SV_ClipToLinks (areanode_t *node, moveclip_t *clip, const sv_ignore_edicts_t *ignore_edicts)
{
	link_t	*l, *next;
	edict_t *touch;
	trace_t	 trace;

	// touch linked edicts
	for (l = node->solid_edicts.next; l != &node->solid_edicts; l = next)
	{
		next = l->next;
		touch = EDICT_FROM_AREA (l);
		if (touch->v.solid == SOLID_NOT)
			continue;
		if (touch == clip->passedict)
			continue;
		if (touch->v.solid == SOLID_TRIGGER)
			Sys_Error ("Trigger in clipping list");

		if (clip->type == MOVE_NOMONSTERS && touch->v.solid != SOLID_BSP)
			continue;

		if (clip->boxmins[0] > touch->v.absmax[0] || clip->boxmins[1] > touch->v.absmax[1] || clip->boxmins[2] > touch->v.absmax[2] ||
			clip->boxmaxs[0] < touch->v.absmin[0] || clip->boxmaxs[1] < touch->v.absmin[1] || clip->boxmaxs[2] < touch->v.absmin[2])
			continue;

		if (clip->passedict && clip->passedict->v.size[0] && !touch->v.size[0])
			continue; // points never interact

		// last, after the cheap rejections: this walks a list, and almost every
		// edict reaching this loop is discarded by the bbox test above
		if (SV_MoveIgnoresEdict (ignore_edicts, touch))
			continue;

		// might intersect, so do an exact clip
		if (clip->trace.allsolid)
			return;
		if (clip->passedict)
		{
			if (PROG_TO_EDICT (touch->v.owner) == clip->passedict)
				continue; // don't clip against own missiles
			if (PROG_TO_EDICT (clip->passedict->v.owner) == touch)
				continue; // don't clip against owner
		}
		if (SV_ShouldSkipCoopPlayerClip (clip, touch))
			continue;

		if (touch->v.skin < 0)
		{
			if (!(clip->hitcontents & (1 << -(int)touch->v.skin)))
				continue; // not solid, don't bother trying to clip.
			if ((int)touch->v.flags & FL_MONSTER)
				trace = SV_ClipMoveToEntity (touch, clip->start, clip->mins2, clip->maxs2, clip->end, ~(1u << -CONTENTS_EMPTY));
			else
				trace = SV_ClipMoveToEntity (touch, clip->start, clip->mins, clip->maxs, clip->end, ~(1u << -CONTENTS_EMPTY));
			if (trace.contents != CONTENTS_EMPTY)
				trace.contents = touch->v.skin;
		}
		else
		{
			if ((int)touch->v.flags & FL_MONSTER)
				trace = SV_ClipMoveToEntity (touch, clip->start, clip->mins2, clip->maxs2, clip->end, clip->hitcontents);
			else
				trace = SV_ClipMoveToEntity (touch, clip->start, clip->mins, clip->maxs, clip->end, clip->hitcontents);
		}

		if (trace.allsolid || trace.startsolid || trace.fraction < clip->trace.fraction)
		{
			trace.ent = touch;
			if (clip->trace.startsolid)
			{
				clip->trace = trace;
				clip->trace.startsolid = true;
			}
			else
				clip->trace = trace;
		}
		else if (trace.startsolid)
			clip->trace.startsolid = true;
	}

	// recurse down both sides
	if (node->axis == -1)
		return;

	if (clip->boxmaxs[node->axis] > node->dist)
		SV_ClipToLinks (node->children[0], clip, ignore_edicts);
	if (clip->boxmins[node->axis] < node->dist)
		SV_ClipToLinks (node->children[1], clip, ignore_edicts);
}

static void World_ClipToNetwork (moveclip_t *clip)
{
	entity_t *touch;
	trace_t	  trace;
	int		  i;

	for (i = 1, touch = cl.entities + 1; i < cl.num_entities; i++, touch++)
	{
		if (!touch->model)
			continue;

		if (touch->netstate.solidsize == ES_SOLID_NOT)
			continue;
		//		if (touch == clip->passedict)
		//			continue;

		if (clip->type == MOVE_NOMONSTERS && touch->netstate.solidsize != ES_SOLID_BSP)
			continue;

		/*		if (clip->boxmins[0] > touch->v.absmax[0]
				|| clip->boxmins[1] > touch->v.absmax[1]
				|| clip->boxmins[2] > touch->v.absmax[2]
				|| clip->boxmaxs[0] < touch->v.absmin[0]
				|| clip->boxmaxs[1] < touch->v.absmin[1]
				|| clip->boxmaxs[2] < touch->v.absmin[2] )
					continue;
		*/

		// might intersect, so do an exact clip
		if (clip->trace.allsolid)
			return;
		/*		if (clip->passedict)
				{
					if (PROG_TO_EDICT(touch->v.owner) == clip->passedict)
						continue;	// don't clip against own missiles
					if (PROG_TO_EDICT(clip->passedict->v.owner) == touch)
						continue;	// don't clip against owner
				}
		*/

		//:: trace = SV_ClipMoveToEntity (touch, clip->start, clip->mins, clip->maxs, clip->end);
		{
			vec3_t	offset;
			vec3_t	start_l, end_l;
			hull_t *hull;

			// fill in a default trace
			memset (&trace, 0, sizeof (trace_t));
			trace.fraction = 1;
			trace.allsolid = true;
			VectorCopy (clip->end, trace.endpos);

			// get the clipping hull
			//:: hull = SV_HullForEntity (ent, clip->mins, clip->maxs, offset);
			{
				vec3_t size;
				if (touch->netstate.solidsize == ES_SOLID_BSP && touch->model && touch->model->type == mod_brush)
				{ // explicit hulls in the BSP model
					VectorSubtract (clip->maxs, clip->mins, size);
					if (size[0] < 3)
						hull = &touch->model->hulls[0];
					else if (size[0] <= 32)
						hull = &touch->model->hulls[1];
					else
						hull = &touch->model->hulls[2];

					// calculate an offset value to center the origin
					VectorSubtract (hull->clip_mins, clip->mins, offset);
					VectorAdd (offset, touch->origin, offset);
				}
				else
				{ // create a temp hull from bounding box sizes
					vec3_t hullmins, hullmaxs;
					vec3_t touch_mins, touch_maxs;

					touch_maxs[0] = touch_maxs[1] = touch->netstate.solidsize & 255;
					touch_mins[0] = touch_mins[1] = -touch_maxs[0];
					touch_mins[2] = -(int)((touch->netstate.solidsize >> 8) & 255);
					touch_maxs[2] = (int)((touch->netstate.solidsize >> 16) & 65535) - 32768;

					VectorSubtract (touch_mins, clip->maxs, hullmins);
					VectorSubtract (touch_maxs, clip->mins, hullmaxs);
					hull = SV_HullForBox (hullmins, hullmaxs);

					VectorCopy (touch->origin, offset);
				}
			}

			VectorSubtract (clip->start, offset, start_l);
			VectorSubtract (clip->end, offset, end_l);

			// trace a line through the apropriate clipping hull
			if (touch->netstate.solidsize == ES_SOLID_BSP && (touch->angles[0] || touch->angles[1] || touch->angles[2]) && pr_checkextension.value)
			{
				// don't rotate the world entity's collisions (its not networked, and some maps are buggy, resulting in screwed collisions)
#define DotProductTranspose(v, m, a) ((v)[0] * (m)[0][a] + (v)[1] * (m)[1][a] + (v)[2] * (m)[2][a])
				vec3_t axis[3], start_r, end_r, tmp;
				AngleVectors (touch->angles, axis[0], axis[1], axis[2]);
				VectorInverse (axis[1]);
				start_r[0] = DotProduct (start_l, axis[0]);
				start_r[1] = DotProduct (start_l, axis[1]);
				start_r[2] = DotProduct (start_l, axis[2]);
				end_r[0] = DotProduct (end_l, axis[0]);
				end_r[1] = DotProduct (end_l, axis[1]);
				end_r[2] = DotProduct (end_l, axis[2]);
				SV_RecursiveHullCheck (hull, start_r, end_r, &trace, clip->hitcontents);
				VectorCopy (trace.endpos, tmp);
				trace.endpos[0] = DotProductTranspose (tmp, axis, 0);
				trace.endpos[1] = DotProductTranspose (tmp, axis, 1);
				trace.endpos[2] = DotProductTranspose (tmp, axis, 2);
				VectorCopy (trace.plane.normal, tmp);
				trace.plane.normal[0] = DotProductTranspose (tmp, axis, 0);
				trace.plane.normal[1] = DotProductTranspose (tmp, axis, 1);
				trace.plane.normal[2] = DotProductTranspose (tmp, axis, 2);
			}
			else
				SV_RecursiveHullCheck (hull, start_l, end_l, &trace, clip->hitcontents);

			// fix trace up by the offset
			if (trace.fraction != 1)
				VectorAdd (trace.endpos, offset, trace.endpos);

			// did we clip the move?
			if (trace.fraction < 1 || trace.startsolid)
				trace.ent = qcvm->edicts;
		}

		// The legacy checker reports solid hits without contents metadata.
		// Supply it here before the network-entity contents filter consumes it.
		if ((sv_fte_recursivehullckeck.value <= 0.0f || !pr_checkextension.value) &&
			(trace.fraction < 1 || trace.startsolid || trace.allsolid))
			trace.contents = CONTENTS_SOLID;
		if (trace.contents == CONTENTS_SOLID && touch->skinnum < 0)
			trace.contents = touch->skinnum;
		if (!((1 << (-trace.contents)) & clip->hitcontents))
			continue;

		if (trace.allsolid || trace.startsolid || trace.fraction < clip->trace.fraction)
		{
			trace.ent = qcvm->edicts; // no real way to return entity number.
			if (clip->trace.startsolid)
			{
				clip->trace = trace;
				clip->trace.startsolid = true;
			}
			else
				clip->trace = trace;
		}
		else if (trace.startsolid)
			clip->trace.startsolid = true;
	}
}

/*
==================
SV_MoveBounds
==================
*/
void SV_MoveBounds (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, vec3_t boxmins, vec3_t boxmaxs)
{
#if 0
// debug to test against everything
boxmins[0] = boxmins[1] = boxmins[2] = -9999;
boxmaxs[0] = boxmaxs[1] = boxmaxs[2] = 9999;
#else
	int i;

	for (i = 0; i < 3; i++)
	{
		if (end[i] > start[i])
		{
			boxmins[i] = start[i] + mins[i] - 1;
			boxmaxs[i] = end[i] + maxs[i] + 1;
		}
		else
		{
			boxmins[i] = end[i] + mins[i] - 1;
			boxmaxs[i] = start[i] + maxs[i] + 1;
		}
	}
#endif
}

/*
==================
SV_Move
==================
*/
trace_t SV_MoveWithEdictIgnoreMask (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int type, edict_t *passedict, const sv_ignore_edicts_t *ignore_edicts)
{
	moveclip_t clip;
	int		   i;

	memset (&clip, 0, sizeof (moveclip_t));

	if (type & MOVE_HITALLCONTENTS)
		clip.hitcontents = ~0u;
	else
		clip.hitcontents = CONTENTMASK_ANYSOLID;

	// clip to world
	clip.trace = SV_ClipMoveToEntity (qcvm->edicts, start, mins, maxs, end, clip.hitcontents);

	clip.start = start;
	clip.end = end;
	clip.mins = mins;
	clip.maxs = maxs;
	clip.type = type & 3;
	clip.passedict = passedict;

	if (type == MOVE_MISSILE)
	{
		for (i = 0; i < 3; i++)
		{
			clip.mins2[i] = -15;
			clip.maxs2[i] = 15;
		}
	}
	else
	{
		VectorCopy (mins, clip.mins2);
		VectorCopy (maxs, clip.maxs2);
	}

	// create the bounding box of the entire move
	SV_MoveBounds (start, clip.mins2, clip.maxs2, end, clip.boxmins, clip.boxmaxs);

	// clip to entities
	SV_ClipToLinks (qcvm->areanodes, &clip, ignore_edicts);

	if (qcvm == &cl.qcvm)
		World_ClipToNetwork (&clip);

	if (clip.trace.ent)
		assert_always (!clip.trace.ent->free);

	return clip.trace;
}

trace_t SV_Move (vec3_t start, vec3_t mins, vec3_t maxs, vec3_t end, int type, edict_t *passedict)
{
	return SV_MoveWithEdictIgnoreMask (start, mins, maxs, end, type, passedict, NULL);
}
