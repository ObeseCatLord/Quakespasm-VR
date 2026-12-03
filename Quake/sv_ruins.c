/*
 * Hyperborean ruins: now and then a generated cave holds a building of the far north, cut from the
 * Nordic hill fort of Mjolnir's fourth episode (a round hall under a conical snow-capped roof, a
 * stave gate crowned with spires, a spired lantern shrine), or one of the pale stone city modelled
 * for this mod (a stepped pyramid with its stair, a snow-domed stupa, a tiered tower under an onion
 * dome). They are maps/hyperborea/ in the engine pak; sources and credits in Misc/hyperborea_assets.
 *
 * Each is an ordinary brush model on a server edict (SOLID_BSP), so it collides, is networked with
 * the map and is saved like any entity. Placement is decided once, while a drg* map loads, from its
 * own stream of the terrain seed (so the seed's monsters and items land where they always did): a
 * floor spot well away from the start and the map's own things, the spot whose box the cave fills
 * least. The cave is then dug back where it still fills the box, with ordinary logged dig ops, so
 * the room is the same on every client. Walking routes and monster and item spots stay out of it.
 *
 * The buildings keep the heading they had in their map: rotated brush models collide only with the
 * checkextension code path, which a stock progs.dat does not turn on.
 *
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"

static cvar_t terrain_ruins = {"terrain_ruins", "0.4", CVAR_NONE};	  // chance a generated cave holds ruins at all
static cvar_t terrain_ruins_max = {"terrain_ruins_max", "2", CVAR_NONE}; // most buildings in one cave

typedef struct
{
	const char *name;
	const char *model;
} ruin_kind_t;

static const ruin_kind_t ruin_kinds[] = {
	{"hall", "maps/hyperborea/nordic_hall.bsp"},
	{"gate", "maps/hyperborea/nordic_gate.bsp"},
	{"shrine", "maps/hyperborea/nordic_shrine.bsp"},
	{"pyramid", "maps/hyperborea/hb_pyramid.bsp"},
	{"stupa", "maps/hyperborea/hb_stupa.bsp"},
	{"tower", "maps/hyperborea/hb_tower.bsp"},
};
#define NUM_RUIN_KINDS ((int)(sizeof (ruin_kinds) / sizeof (ruin_kinds[0])))

#define MAX_RUINS 8
#define RUIN_MARGIN 192.0f // from the region's sides: digs never open the cave onto the map's own walls
typedef struct
{
	int	   kind;
	vec3_t origin, mins, maxs; // world box: origin + the model's bounds
} ruin_t;

// Positions, not edicts: a saved game puts its own edicts back, and the seed puts the ruins (and the
// room dug for them) in the same places, so these stay right across loads.
static ruin_t	ruins[MAX_RUINS];
static int		num_ruins;
static qboolean ruins_precached, ruins_resync;

static uint32_t RuinRandom (uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}

static float RuinFrac (uint32_t *s)
{
	return (float)(RuinRandom (s) & 0xffff) / 65536.0f; // 0 <= f < 1
}

void SV_Ruins_Clear (void)
{
	num_ruins = 0;
	ruins_precached = ruins_resync = false;
}

// A saved game is being loaded: its edicts say where the buildings stand (the seed usually puts them
// in the same places, but not with other cvars, nor for ones put down by hand).
void SV_Ruins_LoadingSave (void)
{
	ruins_resync = true;
}

// The kind's model when it is in the game path and precached, else NULL.
static qmodel_t *RuinModel (int kind)
{
	if (!ruins_precached)
		return NULL;
	for (int i = 1; i < MAX_MODELS && sv.model_precache[i]; ++i)
		if (!strcmp (sv.model_precache[i], ruin_kinds[kind].model))
			return sv.models[i] && sv.models[i]->type == mod_brush ? sv.models[i] : NULL;
	return NULL;
}

// While a drg* map loads: the buildings that are in the game path, so every client has them.
void SV_Ruins_Precache (void)
{
	ruins_precached = true;
	for (int k = 0; k < NUM_RUIN_KINDS; ++k)
		if (COM_FileExists (ruin_kinds[k].model, NULL))
			SV_Precache_Model (ruin_kinds[k].model);
}

// A point inside one of the buildings' solids (the player-sized clipping hull, so it is closed to walkers).
int SV_Ruins_PointSolid (const float p[3])
{
	for (int i = 0; i < num_ruins; ++i)
	{
		const ruin_t *r = &ruins[i];
		if (p[0] < r->mins[0] - 16 || p[1] < r->mins[1] - 16 || p[2] < r->mins[2] - 32 || p[0] > r->maxs[0] + 16 || p[1] > r->maxs[1] + 16 ||
			p[2] > r->maxs[2] + 24)
			continue;
		qmodel_t *mod = RuinModel (r->kind);
		if (!mod)
			continue;
		vec3_t local;
		VectorSubtract (p, r->origin, local);
		if (SV_HullPointContents (&mod->hulls[1], mod->hulls[1].firstclipnode, local) == CONTENTS_SOLID)
			return 1;
	}
	return 0;
}

// A box (origin + mins..maxs) that reaches into a building's bounds.
int SV_Ruins_BoxOverlaps (const float origin[3], const float mins[3], const float maxs[3])
{
	for (int i = 0; i < num_ruins; ++i)
	{
		const ruin_t *r = &ruins[i];
		int			  a = 0;
		while (a < 3 && origin[a] + maxs[a] > r->mins[a] && origin[a] + mins[a] < r->maxs[a])
			++a;
		if (a == 3)
			return 1;
	}
	return 0;
}

// How much of the box the cave fills, sampled on a 5 x 5 x 5 lattice: 0 open .. 1 solid.
static float RuinFilled (const terrain_t *t, const vec3_t lo, const vec3_t hi)
{
	int solid = 0;
	for (int z = 0; z < 5; ++z)
		for (int y = 0; y < 5; ++y)
			for (int x = 0; x < 5; ++x)
			{
				const float p[3] = {lo[0] + (hi[0] - lo[0]) * (x + 0.5f) / 5.0f, lo[1] + (hi[1] - lo[1]) * (y + 0.5f) / 5.0f, lo[2] + (hi[2] - lo[2]) * (z + 0.5f) / 5.0f};
				solid += Terrain_SampleWorld (t, p) < 0.0f;
			}
	return (float)solid / 125.0f;
}

// Things already on the map (the start, monsters, items, Karst's targets) the box must keep clear of.
static qboolean RuinCrowds (const vec3_t lo, const vec3_t hi, const float start[3], float reach)
{
	const float m = q_max (96.0f, reach + 32.0f); // what the digs round the box may take away
	if (start && start[0] > lo[0] - 640 && start[0] < hi[0] + 640 && start[1] > lo[1] - 640 && start[1] < hi[1] + 640 && start[2] > lo[2] - 256 &&
		start[2] < hi[2] + 256)
		return true;
	for (int e = 1; e < qcvm->num_edicts; ++e)
	{
		const edict_t *ed = EDICT_NUM (e);
		if (ed->free || (!ed->v.classname && !ed->v.modelindex))
			continue;
		vec3_t o;
		for (int a = 0; a < 3; ++a) // a brush entity's middle, a point entity's origin
			o[a] = ed->v.solid == SOLID_BSP ? (ed->v.absmin[a] + ed->v.absmax[a]) * 0.5f : ed->v.origin[a];
		if (!strncmp (PR_GetString (ed->v.classname), "info_player", 11) && o[0] > lo[0] - 512 && o[0] < hi[0] + 512 && o[1] > lo[1] - 512 &&
			o[1] < hi[1] + 512 && o[2] > lo[2] - 256 && o[2] < hi[2] + 256)
			return true; // room to look round at the start
		if (o[0] > lo[0] - m && o[0] < hi[0] + m && o[1] > lo[1] - m && o[1] < hi[1] + m && o[2] > lo[2] - m && o[2] < hi[2] + m)
			return true;
	}
	for (int i = 0; i < num_ruins; ++i)
	{
		const ruin_t *r = &ruins[i];
		if (lo[0] < r->maxs[0] + 128 && hi[0] > r->mins[0] - 128 && lo[1] < r->maxs[1] + 128 && hi[1] > r->mins[1] - 128 && lo[2] < r->maxs[2] + 64 &&
			hi[2] > r->mins[2] - 64)
			return true;
	}
	return false;
}

// A dig sphere that would reach into the map's brushes (sampled on 26 directions and half way in).
static qboolean RuinDigHitsBrushes (const float p[3], float r)
{
	hull_t *hull = &qcvm->worldmodel->hulls[0];
	for (int k = 0; k < 27; ++k)
	{
		if (k == 13)
			continue;
		vec3_t d = {(float)(k % 3) - 1.0f, (float)((k / 3) % 3) - 1.0f, (float)(k / 9) - 1.0f};
		VectorNormalize (d);
		for (int f = 1; f <= 2; ++f)
		{
			vec3_t q;
			VectorMA (p, r * (float)f * 0.5f, d, q);
			const int c = SV_HullPointContents (hull, 0, q);
			if (c == CONTENTS_SOLID || c == CONTENTS_SKY)
				return true;
		}
	}
	return false;
}

// Digs the cave back out of the box, where it still fills it: a few overlapping logged dig ops.
// The dig spheres' radius for a footprint: a 3 x 3 grid of them, overlapping.
static float RuinDigRadius (const vec3_t lo, const vec3_t hi)
{
	return CLAMP (48.0f, 0.8f * q_max (hi[0] - lo[0], hi[1] - lo[1]) / 3.0f, 512.0f);
}

/*
Digs the cave back out of the box, where it still fills it: overlapping logged dig ops, sized by the
footprint, in as many layers as the height needs. base is the building's base and below how far
under it a sphere may reach (its foundation's depth).
*/
static int RuinDig (const terrain_t *t, const vec3_t lo, const vec3_t hi, float base, float below)
{
	int			ops = 0;
	const int	nx = 3, ny = 3;
	const float radius = RuinDigRadius (lo, hi);
	const int	nz = CLAMP (1, (int)ceilf ((hi[2] - lo[2]) / radius), 8);
	const float sx = (hi[0] - lo[0]) / nx, sy = (hi[1] - lo[1]) / ny, sz = (hi[2] - lo[2]) / nz;
	const float lowest = base - below + radius; // a sphere's bottom never deeper than the foundation
	for (int z = 0; z < nz; ++z)
		for (int y = 0; y < ny; ++y)
			for (int x = 0; x < nx; ++x)
			{
				const float p[3] = {lo[0] + sx * (x + 0.5f), lo[1] + sy * (y + 0.5f), q_max (lo[2] + sz * (z + 0.5f), lowest)};
				// only where the cave still fills this part of the box (the field saturates near 63
				// units, so its distance alone cannot tell)
				qboolean solid = false;
				for (int k = 0; k < 27 && !solid; ++k)
				{
					const float q[3] = {lo[0] + sx * (x + 0.5f * (k % 3)), lo[1] + sy * (y + 0.5f * ((k / 3) % 3)), lo[2] + sz * (z + 0.5f * (k / 9))};
					solid = Terrain_SampleWorld (t, q) < 0.0f;
				}
				// never closer to the region's sides than half the margin
				float r = radius;
				for (int a = 0; a < 3; ++a)
				{
					r = q_min (r, p[a] - (float)t->origin[a] - RUIN_MARGIN * 0.5f);
					r = q_min (r, (float)(t->origin[a] + t->size[a] * TERRAIN_CHUNK_UNITS) - RUIN_MARGIN * 0.5f - p[a]);
				}
				// and never into the map's own brushes, which the cave hides
				while (r >= 24.0f && RuinDigHitsBrushes (p, r))
					r *= 0.8f;
				if (solid && r >= 24.0f)
					ops += SV_Terrain_Edit (TERRAIN_OP_DIG, p, r) > 0;
			}
	return ops;
}

// Puts a building of this kind at origin (its model's own origin) and remembers its box.
static edict_t *RuinSpawn (int kind, const vec3_t origin)
{
	qmodel_t *mod = RuinModel (kind);
	if (!mod || num_ruins == MAX_RUINS)
		return NULL;
	edict_t *ed = ED_Alloc ();
	ed->v.classname = PR_SetEngineString ("terrain_ruin");
	ed->v.model = PR_SetEngineString (ruin_kinds[kind].model);
	ed->v.modelindex = SV_Precache_Model (ruin_kinds[kind].model);
	ed->v.solid = SOLID_BSP;
	ed->v.movetype = MOVETYPE_PUSH;
	VectorCopy (mod->mins, ed->v.mins);
	VectorCopy (mod->maxs, ed->v.maxs);
	VectorSubtract (mod->maxs, mod->mins, ed->v.size);
	VectorCopy (origin, ed->v.origin);
	SV_LinkEdict (ed, false);
	ruin_t *r = &ruins[num_ruins++];
	r->kind = kind;
	VectorCopy (origin, r->origin);
	VectorAdd (origin, mod->mins, r->mins);
	VectorAdd (origin, mod->maxs, r->maxs);
	return ed;
}

/*
Tries to stand a building of this kind on the cave floor: the best of many floor spots (the one
whose box the cave fills least), away from the start and the map's things; then digs it free.
*/
static qboolean RuinPlace (const terrain_t *t, uint32_t *rng, int kind, const float start[3])
{
	qmodel_t *mod = RuinModel (kind);
	if (!mod)
		return false;
	const float probe_mins[3] = {-24, -24, 0}, probe_maxs[3] = {24, 24, 48};
	float		best = 0.45f; // more filled than this is not worth digging out
	vec3_t		best_origin = {0, 0, 0};
	for (int attempt = 0; attempt < 600; ++attempt)
	{
		vec3_t p, end, lo, hi;
		for (int a = 0; a < 3; ++a)
		{
			const float extent = (float)(t->size[a] * TERRAIN_CHUNK_UNITS);
			p[a] = (float)t->origin[a] + 64.0f + RuinFrac (rng) * (extent - 128.0f);
		}
		if (Terrain_SampleWorld (t, p) < 48.0f)
			continue;
		VectorCopy (p, end);
		end[2] -= 768.0f;
		terrain_hit_t hit;
		if (!Terrain_TraceBox (t, p, probe_mins, probe_maxs, end, &hit) || hit.startsolid || hit.normal[2] < 0.8f)
			continue;
		vec3_t origin = {p[0] - (mod->mins[0] + mod->maxs[0]) * 0.5f, p[1] - (mod->mins[1] + mod->maxs[1]) * 0.5f, 0};
		origin[2] = p[2] - 768.0f * hit.fraction - 16.0f; // the base (model z 0) a little into the floor
		for (int a = 0; a < 3; ++a)
			origin[a] = floorf (origin[a] + 0.5f); // whole units: drawn and collided exactly alike
		VectorAdd (origin, mod->mins, lo);
		VectorAdd (origin, mod->maxs, hi);
		lo[2] = origin[2]; // the foundation below the base may sit in the floor
		qboolean inside = true;
		for (int a = 0; a < 3 && inside; ++a)
			inside = lo[a] > (float)t->origin[a] + RUIN_MARGIN && hi[a] < (float)(t->origin[a] + t->size[a] * TERRAIN_CHUNK_UNITS) - RUIN_MARGIN;
		if (!inside || RuinCrowds (lo, hi, start, RuinDigRadius (lo, hi)))
			continue;
		// floor under most of the footprint, not a ledge's lip or a pinnacle
		int under = 0;
		for (int k = 0; k < 9; ++k)
		{
			const float q[3] = {lo[0] + (hi[0] - lo[0]) * (0.1f + 0.4f * (k % 3)), lo[1] + (hi[1] - lo[1]) * (0.1f + 0.4f * (k / 3)), origin[2] - 8.0f};
			under += Terrain_SampleWorld (t, q) < 0.0f;
		}
		if (under < 7)
			continue;
		lo[2] += 24.0f;
		const float filled = RuinFilled (t, lo, hi);
		if (filled < best)
		{
			best = filled;
			VectorCopy (origin, best_origin);
			if (filled <= 0.02f)
				break;
		}
	}
	if (best >= 0.45f)
		return false;
	vec3_t lo, hi;
	VectorAdd (best_origin, mod->mins, lo);
	VectorAdd (best_origin, mod->maxs, hi);
	lo[2] = best_origin[2] + 24.0f;
	hi[2] += 24.0f;
	const int dug = RuinDig (t, lo, hi, best_origin[2], q_max (8.0f, -mod->mins[2] - 8.0f));
	if (!RuinSpawn (kind, best_origin))
		return false;
	Con_DPrintf ("terrain: %s ruin at %.0f %.0f %.0f (%.0f%% filled, %d digs)\n", ruin_kinds[kind].name, best_origin[0], best_origin[1], best_origin[2], best * 100.0f, dug);
	return true;
}

/*
While a drg* map loads, after its things are where they will be: maybe a building or two. Its own
random stream, and after the map's own monsters and items are placed, so those do not move because
of it (the crawlers, saucers, yetis and props placed after it see the room dug and stay out of it).
*/
int SV_Ruins_Place (const float start[3])
{
	const terrain_t *t = terrain_active;
	if (!t || !ruins_precached)
		return 0;
	uint32_t rng = t->seed * 2654435761u ^ 0x5bd1e995u;
	if (!rng)
		rng = 1;
	if (!(RuinFrac (&rng) < terrain_ruins.value)) // (and none for a NaN)
		return 0;
	const int max = (int)CLAMP (0.0f, terrain_ruins_max.value, (float)MAX_RUINS);
	int		  want = max ? 1 + (int)(RuinRandom (&rng) % (uint32_t)max) : 0, made = 0;
	const int first = (int)(RuinRandom (&rng) % NUM_RUIN_KINDS);
	for (int i = 0; i < want; ++i)
		made += RuinPlace (t, &rng, (first + i) % NUM_RUIN_KINDS, start);
	if (made)
		Con_Printf ("terrain: %d hyperborean ruin%s\n", made, made == 1 ? "" : "s");
	return made;
}

// Once a server frame: after a load, the list of buildings is made again from the edicts that hold them.
void SV_Ruins_Frame (void)
{
	if (!ruins_resync)
		return;
	ruins_resync = false;
	num_ruins = 0;
	for (int e = 1; e < qcvm->num_edicts && num_ruins < MAX_RUINS; ++e)
	{
		const edict_t *ed = EDICT_NUM (e);
		if (ed->free || strcmp (PR_GetString (ed->v.classname), "terrain_ruin"))
			continue;
		for (int k = 0; k < NUM_RUIN_KINDS; ++k)
		{
			qmodel_t *mod = RuinModel (k);
			if (!mod || strcmp (PR_GetString (ed->v.model), ruin_kinds[k].model))
				continue;
			ruin_t *r = &ruins[num_ruins++];
			r->kind = k;
			VectorCopy (ed->v.origin, r->origin);
			VectorAdd (ed->v.origin, mod->mins, r->mins);
			VectorAdd (ed->v.origin, mod->maxs, r->maxs);
			break;
		}
	}
	SV_Terrain_InvalidateNav ();
}

/*
terrain_spawnruin <hall|gate|shrine|pyramid|stupa|tower> [distance] | <kind> x y z
Debug: puts a building in front of the local player on the floor (no digging), or with its model's
origin exactly at x y z.
*/
static void SV_Ruins_Spawn_f (void)
{
	if (!sv.active || !sv_player || Cmd_Argc () < 2)
	{
		Con_Printf ("terrain_spawnruin <hall|gate|shrine|pyramid|stupa|tower> [distance] | <kind> x y z\n");
		return;
	}
	int kind = -1;
	for (int k = 0; k < NUM_RUIN_KINDS; ++k)
		if (!strcmp (Cmd_Argv (1), ruin_kinds[k].name))
			kind = k;
	PR_SwitchQCVM (&sv.qcvm);
	qmodel_t *mod = kind >= 0 ? RuinModel (kind) : NULL;
	if (!mod)
	{
		Con_Printf ("terrain_spawnruin: no such building here (drg* maps precache every kind)\n");
		PR_SwitchQCVM (NULL);
		return;
	}
	vec3_t origin;
	if (Cmd_Argc () >= 5)
		for (int a = 0; a < 3; ++a)
			origin[a] = (float)atof (Cmd_Argv (2 + a));
	else
	{
		const float distance = Cmd_Argc () >= 3 ? (float)atof (Cmd_Argv (2)) : 400.0f;
		vec3_t		forward, right, up, flat = {0, sv_player->v.v_angle[1], 0};
		AngleVectors (flat, forward, right, up);
		VectorMA (sv_player->v.origin, distance, forward, origin);
		origin[0] -= (mod->mins[0] + mod->maxs[0]) * 0.5f;
		origin[1] -= (mod->mins[1] + mod->maxs[1]) * 0.5f;
		origin[2] = sv_player->v.origin[2] + sv_player->v.mins[2] - 8.0f;
	}
	edict_t *ed = RuinSpawn (kind, origin);
	if (!ed)
		Con_Printf ("terrain_spawnruin: no room for more than %d buildings\n", MAX_RUINS);
	else
		SV_Terrain_InvalidateNav (); // monsters route round it from now on
	if (ed)
		Con_Printf ("terrain_spawnruin: %s at %.0f %.0f %.0f (entity %d)\n", ruin_kinds[kind].name, origin[0], origin[1], origin[2], NUM_FOR_EDICT (ed));
	PR_SwitchQCVM (NULL);
}

/*
terrain_viewruin [n] [variant]
Debug, for tests and pictures: puts the local player where ruin n can be seen whole, on the open
side nearest the cave's middle height, looking at it. variant picks another such spot.
*/
static void SV_Ruins_View_f (void)
{
	const terrain_t *t = terrain_active;
	const int		 n = Cmd_Argc () >= 2 ? atoi (Cmd_Argv (1)) : 0, variant = Cmd_Argc () >= 3 ? atoi (Cmd_Argv (2)) : 0;
	if (!t || !sv.active || !sv_player || n < 0 || n >= num_ruins)
	{
		Con_Printf ("terrain_viewruin <0..%d> [variant]\n", num_ruins - 1);
		return;
	}
	const ruin_t *r = &ruins[n];
	vec3_t		  centre;
	for (int a = 0; a < 3; ++a)
		centre[a] = (r->mins[a] + r->maxs[a]) * 0.5f;
	const float size = q_max (r->maxs[0] - r->mins[0], q_max (r->maxs[1] - r->mins[1], r->maxs[2] - r->mins[2]));
	int			found = 0;
	for (int ring = 0; ring < 6; ++ring)
		for (int step = 0; step < 24; ++step)
			for (int lift = 0; lift < 4; ++lift)
			{
				const float ang = (float)step * (float)M_PI / 12.0f, dist = size * (0.9f + 0.25f * ring);
				const vec3_t eye = {centre[0] + cosf (ang) * dist, centre[1] + sinf (ang) * dist, centre[2] + size * (0.15f * lift)};
				if (Terrain_SampleWorld (t, eye) < 40.0f)
					continue;
				// the building's middle and both ends of its top in sight
				qboolean clear = true;
				for (int k = 0; k < 3 && clear; ++k)
				{
					vec3_t target = {centre[0], centre[1], k ? r->maxs[2] - 8.0f : centre[2]};
					if (k)
						target[0] += (k == 1 ? -0.3f : 0.3f) * (r->maxs[0] - r->mins[0]);
					for (int s = 1; s < 24 && clear; ++s)
					{
						vec3_t q;
						for (int a = 0; a < 3; ++a)
							q[a] = eye[a] + (target[a] - eye[a]) * (float)s / 24.0f;
						clear = Terrain_SampleWorld (t, q) > 0.0f;
					}
				}
				if (!clear || found++ < variant)
					continue;
				vec3_t dir, angles;
				VectorSubtract (centre, eye, dir);
				VectorAngles (dir, NULL, angles);
				angles[PITCH] = -angles[PITCH];
				VectorCopy (eye, sv_player->v.origin);
				VectorCopy (angles, sv_player->v.angles);
				VectorCopy (angles, sv_player->v.v_angle);
				sv_player->v.fixangle = 1;
				sv_player->v.movetype = MOVETYPE_NOCLIP;
				VectorCopy (vec3_origin, sv_player->v.velocity);
				PR_SwitchQCVM (&sv.qcvm);
				SV_LinkEdict (sv_player, false);
				PR_SwitchQCVM (NULL);
				Con_Printf ("terrain_viewruin: %s from %.0f %.0f %.0f\n", ruin_kinds[r->kind].name, eye[0], eye[1], eye[2]);
				return;
			}
	Con_Printf ("terrain_viewruin: no clear view of %s\n", ruin_kinds[r->kind].name);
}

/*
terrain_ents: where each building stands, and whether its entity is there and solid: linked as a
SOLID_BSP, and a player-sized move from beside its box toward its middle stops on it (tested against
the entity alone, so the cave round it does not get in the way).
*/
void SV_Ruins_Report (void)
{
	// (called from terrain_ents, with the server's QuakeC VM current)
	for (int i = 0; i < num_ruins; ++i)
	{
		const ruin_t *r = &ruins[i];
		edict_t		 *ent = NULL;
		for (int e = 1; e < qcvm->num_edicts && !ent; ++e)
		{
			edict_t *ed = EDICT_NUM (e);
			if (!ed->free && !strcmp (PR_GetString (ed->v.classname), "terrain_ruin") && VectorCompare (ed->v.origin, r->origin))
				ent = ed;
		}
		qboolean solid = false;
		if (ent && ent->v.solid == SOLID_BSP && ent->area.prev)
		{
			vec3_t		 mid, from;
			vec3_t		 mins = {-16, -16, -24}, maxs = {16, 16, 32};
			for (int a = 0; a < 3; ++a)
				mid[a] = (r->mins[a] + r->maxs[a]) * 0.5f;
			mid[2] = r->origin[2] + 64.0f;
			for (int side = 0; side < 4 && !solid; ++side)
			{
				VectorCopy (mid, from);
				from[side >> 1] = (side & 1) ? r->maxs[side >> 1] + 64.0f : r->mins[side >> 1] - 64.0f;
				const trace_t tr = SV_ClipMoveToEntity (ent, from, mins, maxs, mid, ~0u);
				solid = tr.fraction < 1.0f || tr.startsolid;
			}
		}
		Con_Printf ("terrain_ruin: %s at %.0f %.0f %.0f, %s\n", ruin_kinds[r->kind].name, r->origin[0], r->origin[1], r->origin[2], solid ? "solid" : "NOT SOLID");
	}
}

void SV_Ruins_Init (void)
{
	Cvar_RegisterVariable (&terrain_ruins);
	Cvar_RegisterVariable (&terrain_ruins_max);
	Cmd_AddCommand ("terrain_spawnruin", SV_Ruins_Spawn_f);
	Cmd_AddCommand ("terrain_viewruin", SV_Ruins_View_f);
}
