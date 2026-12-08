/*
 * Server side of the editable terrain prototype: owns the region, the log of edits, and the
 * player hooks that edit it (axe digging) or help cross it (jetpack).
 * GPL-2.0-or-later, as the rest of the engine.
 *
 * The whole terrain state is (seed, size, origin, ordered op log). Every edit goes through
 * SV_Terrain_Edit, so replicating that log is all a remote client will need; today the listen
 * server's own client simply reads terrain_active.
 */
#include "quakedef.h"
#include "terrain.h"

unsigned terrain_epoch; // bumped whenever terrain_active is replaced or freed

static terrain_op_t *sv_terrain_ops;
static uint64_t		 sv_terrain_base_hash;

static cvar_t		 terrain_karst = {"terrain_karst", "0", CVAR_NONE};
static int			 sv_karst_version;
static cvar_t sv_relief_cvars[RELIEF_PARAM_COUNT] = {
	[RELIEF_WARP] = {"terrain_relief_warp", "100", CVAR_NONE},
	[RELIEF_ROUGHNESS] = {"terrain_relief_roughness", "100", CVAR_NONE},
	[RELIEF_FIT] = {"terrain_relief_fit", "6", CVAR_NONE},
	[RELIEF_FRACTURES] = {"terrain_relief_fractures", "1", CVAR_NONE},
	[RELIEF_ICE] = {"terrain_relief_ice", "1", CVAR_NONE},
};
static int sv_relief[RELIEF_PARAM_COUNT];
static cvar_t karst_features = {"terrain_karst_features", "63", CVAR_NONE};
static cvar_t karst_fiends = {"terrain_karst_fiends", "12", CVAR_NONE};
static cvar_t karst_fiend_health = {"terrain_karst_fiend_health", "65", CVAR_NONE};
static cvar_t karst_fiend_speed = {"terrain_karst_fiend_speed", "0.42", CVAR_NONE};
static cvar_t karst_ground_normal = {"terrain_karst_ground_normal", "0.74", CVAR_NONE};
static cvar_t karst_ground_climb = {"terrain_karst_ground_climb", "0", CVAR_NONE};
static unsigned sv_karst_features;
static cvar_t sv_vault_cvars[VAULT_PARAM_COUNT] = {
	[VAULT_HEIGHT] = {"terrain_karst_vaults", "100", CVAR_NONE},
	[VAULT_ARCHES] = {"terrain_karst_arches", "100", CVAR_NONE},
	[VAULT_BRIDGES] = {"terrain_karst_bridges", "100", CVAR_NONE},
	[VAULT_FRACTURE] = {"terrain_karst_ice_joints", "100", CVAR_NONE},
};
static int sv_vault[VAULT_PARAM_COUNT];
static double karst_started;
static int karst_result_seconds, karst_result_kills, karst_result_total;

static int			 karst_targets[2], karst_beacon;
static enum { KARST_IN_PROGRESS, KARST_COMPLETE, KARST_ENTERING_FINALE } karst_finished;
static unsigned karst_dead;
static int			 karst_reported[MAX_SCOREBOARD];
static qboolean		 sv_terrain_ice_used; // whether the region was generated with ice; clients regenerate it the same way
static int			 sv_terrain_arena_floor = INT_MIN; // a drgarena* map's flat floor (lattice height); INT_MIN: a cave
static int			 sv_terrain_num_ops, sv_terrain_cap_ops;
static double		 sv_terrain_next_dig[MAX_SCOREBOARD + 1];

static cvar_t terrain_seed = {"terrain_seed", "1", CVAR_NONE};			   // cave seed for drg* maps
static cvar_t terrain_axedig = {"terrain_axedig", "1", CVAR_NONE};		   // the axe digs
static cvar_t terrain_axefx = {"terrain_axefx", "1", CVAR_NONE};		   // axe bites sound and throw chips
static cvar_t terrain_jetpack = {"terrain_jetpack", "1", CVAR_NONE};	   // hold jump in the air to climb
static cvar_t terrain_jetpack_thrust = {"terrain_jetpack_thrust", "1500", CVAR_NONE}; // units/s^2, against sv_gravity
static cvar_t terrain_blast = {"terrain_blast", "64", CVAR_NONE};				   // radius an explosion digs; 0 turns it off
static cvar_t terrain_slope = {"terrain_slope", "0.55", CVAR_NONE};					   // least walkable floor normal z on terrain (BSP: 0.7)
static cvar_t terrain_vault = {"terrain_vault", "1", CVAR_NONE};					   // hold jump at a ledge to climb onto it
static cvar_t terrain_vault_height = {"terrain_vault_height", "76", CVAR_NONE};		   // highest ledge above the feet
static cvar_t terrain_crawlers = {"terrain_crawlers", "4", CVAR_NONE};				   // surface-crawling fiends added to a drg* map
// Which monsters crawl: a comma list of classname[:scale[:health[:speed[:spawnflags]]]], used in
// turn. The classname must be a spawn function of the running progs.dat.
static cvar_t terrain_crawler_types = {"terrain_crawler_types", "monster_demon1:1:60:0.5", CVAR_NONE};
static cvar_t terrain_crawler_speed = {"terrain_crawler_speed", "210", CVAR_NONE};
static cvar_t terrain_crawler_nav = {"terrain_crawler_nav", "2", CVAR_NONE};	   // 0 straight at the enemy, 1 flow field through open air, 2 along surfaces
static cvar_t terrain_crawler_pounce = {"terrain_crawler_pounce", "360", CVAR_NONE}; // a stalled crawler jumps at an enemy this close and in sight; 0 is off
static int	  nav_stats[4];															   // shell cells, seeds, reached cells, pounces
static float  nav_ms;
static cvar_t terrain_crawler_sense = {"terrain_crawler_sense", "900", CVAR_NONE}; // crawlers wake for a player this close, seen or not
static cvar_t terrain_monsterstep = {"terrain_monsterstep", "1", CVAR_NONE};		   // slope-tolerant monster steps on terrain
static cvar_t terrain_jetpack_speed = {"terrain_jetpack_speed", "260", CVAR_NONE};	  // fastest climb
static cvar_t terrain_monsterclimb = {"terrain_monsterclimb", "3", CVAR_NONE};		  // levels (32 units each) a walking monster may jump up onto a ledge
static cvar_t terrain_pathfind = {"terrain_pathfind", "1", CVAR_NONE};				  // walking monsters follow a route through the cave
static cvar_t terrain_ice = {"terrain_ice", "1", CVAR_NONE}; // grow ice pillars and icicles in new caves; 0 is the plain worm cave

#define FLARE_MODEL "progs/s_light.spr"
#define WORKSHOP_FLARE_MODEL "progs/workshop/flare.mdl" // the hand flare, when the engine pak has it
#define MAX_FLARE_LIGHTS 8
#define MAX_FLARE_ENTITIES 64
static cvar_t terrain_flare_burn = {"terrain_flare_burn", "75", CVAR_NONE};

static struct
{
	double until, next;
	float  top_z, dir[2];
} sv_terrain_vaults[MAX_SCOREBOARD + 1];

#define MAX_CRAWLERS   32
typedef struct
{
	edict_t *ent;
	int		 attached;
	float	 normal[3], forward[3];
	double	 air_since;
	float	 scale, speed, want_health;
	float	 feet, half_width, height; // from the monster's own box, times scale, once QuakeC has set it
	int		 sized;
	float	 best_dist;				 // closest it has been to its enemy since it last made headway
	double	 stall_since, pounce_at; // when headway stopped; when it last jumped
	float	 nav_goal[3];			 // the point on the way it has committed to
	double	 nav_until;
	int		 dbg;
	int		 nav_best;	 // fewest cells from the goal it has been
	double	 nav_gain_at; // when it last got a cell nearer
} terrain_crawler_t;
static terrain_crawler_t sv_terrain_crawlers[MAX_CRAWLERS];
static int				 sv_terrain_num_crawlers;
static int				 nav_ops_seen = -1; // op count the crawler flow field was built for
static int		sv_terrain_sniff_state, sv_terrain_sniff_count;
static float	sv_terrain_sniff_pos[3];

#define DRG_SIZE_X 6
#define DRG_SIZE_Y 6
#define DRG_SIZE_Z 3
#define DRG_SIZE_MAX 12 // chunks per axis at most (6144 units): keeps the walking grid and its fields a few MB

static unsigned KarstFeatureMask (void)
{
	const float value = karst_features.value;
	return isfinite (value) ? (unsigned)CLAMP (0.0f, value, (float)KARST_FULL_ALL) : KARST_FULL_ALL;
}

static void WalkReset (void);

void SV_Terrain_Clear (void)
{
	SV_Terrain_WormReset ();
	SV_Terrain_IceReset ();
	SV_Terrain_LavaReset ();
	if (!terrain_active)
		return;
	Terrain_Free (terrain_active);
	terrain_active = NULL;
	sv_terrain_num_ops = 0;
	++terrain_epoch;
	WalkReset ();
}

void SV_Terrain_SpawnAt (const float center[3], uint32_t seed, const int32_t size[3])
{
	int32_t origin[3];
	SV_Terrain_Clear ();
	for (int i = 0; i < 3; ++i)
		origin[i] = (int)floorf (center[i] / TERRAIN_CELL + 0.5f) * TERRAIN_CELL - size[i] * TERRAIN_CHUNK_UNITS / 2;
	terrain_t	*t = Terrain_Create (origin, size, seed);
	const double start = Sys_DoubleTime ();
	if (sv_terrain_arena_floor != INT_MIN)
		Terrain_GenerateFlat (t, sv_terrain_arena_floor); // a debug arena: a flat floor, no cave
	else if (sv_karst_version >= TERRAIN_KARST_RELIEF_VERSION)
	{
		for (int i = 0; i < RELIEF_PARAM_COUNT; ++i)
		{
			const float value = sv_relief_cvars[i].value;
			sv_relief[i] = isfinite (value) ? (int)CLAMP (0.0f, value, (float)terrain_relief_max[i]) : terrain_relief_defaults[i];
		}
		Con_Printf ("Karst relief: warp %d, roughness %d, fit %d, fractures %d, ice %d\n",
			sv_relief[RELIEF_WARP], sv_relief[RELIEF_ROUGHNESS], sv_relief[RELIEF_FIT], sv_relief[RELIEF_FRACTURES], sv_relief[RELIEF_ICE]);
		if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
		{
			sv_karst_features = KarstFeatureMask ();
			if (sv_karst_version == TERRAIN_KARST_GLACIER_VERSION)
				Terrain_GenerateKarstGlacier (t, sv_relief, sv_karst_features);
			else if (sv_karst_version == TERRAIN_KARST_VAULT_VERSION)
			{
				for (int i = 0; i < VAULT_PARAM_COUNT; ++i)
				{
					const float value = sv_vault_cvars[i].value;
					sv_vault[i] = isfinite (value) ? (int)CLAMP (0.0f, value, (float)VAULT_PARAM_MAX) : terrain_vault_defaults[i];
				}
				Con_Printf ("Karst vaults: height %d, arches %d, bridges %d, ice joints %d\n",
					sv_vault[VAULT_HEIGHT], sv_vault[VAULT_ARCHES], sv_vault[VAULT_BRIDGES], sv_vault[VAULT_FRACTURE]);
				Terrain_GenerateKarstVaults (t, sv_relief, sv_karst_features, sv_vault);
			}
			else
				Terrain_GenerateKarstFull (t, sv_relief, sv_karst_features);
		}
		else
			Terrain_GenerateKarstSlices (t, sv_relief);
	}
	else if (sv_karst_version == TERRAIN_KARST_SLICES_VERSION)
		Terrain_GenerateKarstSlices (t, NULL);
	else if (sv_karst_version == TERRAIN_KARST_CAMPAIGN_VERSION)
		Terrain_GenerateKarstCampaign (t);
	else if (sv_karst_version == TERRAIN_KARST_VERSION)
		Terrain_GenerateKarst (t);
	else
		Terrain_Generate (t);
	const int ice = !sv_karst_version && sv_terrain_arena_floor == INT_MIN && terrain_ice.value ? Terrain_GenerateIce (t) : 0;
	t->walk_normal = CLAMP (0.0f, terrain_slope.value, 1.0f);
	sv_terrain_ice_used = !sv_karst_version && sv_terrain_arena_floor == INT_MIN && terrain_ice.value != 0;
	terrain_active = t;
	++terrain_epoch;
	memset (sv_terrain_next_dig, 0, sizeof (sv_terrain_next_dig));
	memset (sv_terrain_vaults, 0, sizeof (sv_terrain_vaults));
	sv_terrain_num_crawlers = 0;
	nav_ops_seen = -1;
	memset (sv_terrain_step_stats, 0, sizeof (sv_terrain_step_stats));
	sv_terrain_sniff_state = 0;
	sv_terrain_base_hash = Terrain_Hash (t);
	Con_Printf (
		"terrain: seed %u, %dx%dx%d chunks, %d ice features, generate %.1f ms, hash %016llx\n", seed, size[0], size[1], size[2], ice,
		(Sys_DoubleTime () - start) * 1000.0, (unsigned long long)sv_terrain_base_hash);
}

// Called while a map loads, before its entities spawn. Maps named drg* are shells for a cave that
// fills the middle of the map.
void SV_Terrain_NewMap (void)
{
	SV_Terrain_Clear ();
	SV_Workshop_Clear ();
	sv_karst_version = 0;
	if (!strcmp (sv.name, "drgbox") && terrain_karst.value && !deathmatch.value)
		sv_karst_version = terrain_karst.value >= 7 ? TERRAIN_KARST_GLACIER_VERSION :
			terrain_karst.value >= 6 ? TERRAIN_KARST_VAULT_VERSION :
			terrain_karst.value >= 5 ? TERRAIN_KARST_FULL_VERSION :
			terrain_karst.value >= 4 ? TERRAIN_KARST_RELIEF_VERSION :
			terrain_karst.value >= 3 ? TERRAIN_KARST_SLICES_VERSION :
			terrain_karst.value >= 2 ? TERRAIN_KARST_CAMPAIGN_VERSION : TERRAIN_KARST_VERSION;
	karst_targets[0] = karst_targets[1] = karst_beacon = 0;
	karst_finished = KARST_IN_PROGRESS;
	karst_dead = 0;
	karst_started = 0;
	karst_result_seconds = karst_result_kills = karst_result_total = 0;
	memset (karst_reported, 0, sizeof (karst_reported));
	SV_Enemies_Clear ();
	SV_Ruins_Clear ();
	sv_terrain_arena_floor = INT_MIN;
	if (strncmp (sv.name, "drg", 3))
		return;
	// The region covers the whole map, so its outer layer (which always stays solid to keep the
	// surface closed) lies behind the map's own walls: digging stops at the map, not at a flat
	// wall in the middle of the cave.
	vec3_t	center;
	int32_t size[3];
	for (int i = 0; i < 3; ++i)
	{
		const float extent = qcvm->worldmodel->maxs[i] - qcvm->worldmodel->mins[i];
		const int	least = i == 2 ? DRG_SIZE_Z : DRG_SIZE_X;
		size[i] = CLAMP (least, (int)ceilf ((extent + 2 * TERRAIN_CELL) / TERRAIN_CHUNK_UNITS), DRG_SIZE_MAX);
		center[i] = (qcvm->worldmodel->mins[i] + qcvm->worldmodel->maxs[i]) * 0.5f;
	}
	// drgarena* maps are for tests and pictures: a flat terrain floor at world height 0 instead of a
	// cave, and nothing moved or added at random (tests place what they need: terrain_spawnenemy)
	if (!strncmp (sv.name, "drgarena", 8))
	{
		int32_t origin_z = (int)floorf (center[2] / TERRAIN_CELL + 0.5f) * TERRAIN_CELL - size[2] * TERRAIN_CHUNK_UNITS / 2;
		sv_terrain_arena_floor = -origin_z / TERRAIN_CELL;
		// clients build the arena only for a floor inside the region (as here); otherwise a cave
		if (sv_terrain_arena_floor < 0 || sv_terrain_arena_floor > size[2] * TERRAIN_CHUNK)
			sv_terrain_arena_floor = INT_MIN;
	}
	SV_Terrain_SpawnAt (center, (uint32_t)terrain_seed.value, size);
}

// Grounded step monsters are normally excluded from gravity. If a Karst dig
// removes their support, clear the cached floor so the physics step can settle
// them even while they have no chase goal.
static void KarstReleaseDugFloor (const terrain_op_t *op)
{
	if (!sv_karst_version || op->kind != TERRAIN_OP_DIG || qcvm != &sv.qcvm)
		return;
	vec3_t center;
	for (int axis = 0; axis < 3; ++axis)
		center[axis] = terrain_active->origin[axis] + (float)op->center[axis] * TERRAIN_CELL / TERRAIN_SUB;
	const float reach = (float)op->radius * TERRAIN_CELL / TERRAIN_SUB + TERRAIN_CELL;
	for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ent = EDICT_NUM (i);
		if (ent->free || ent->v.movetype != MOVETYPE_STEP || ent->v.health <= 0)
			continue;
		const int flags = (int)ent->v.flags;
		if ((flags & (FL_MONSTER | FL_ONGROUND | FL_FLY | FL_SWIM)) != (FL_MONSTER | FL_ONGROUND) || SV_Terrain_IsCrawler (ent))
			continue;
		const float feet = ent->v.origin[2] + ent->v.mins[2];
		if (center[0] < ent->v.origin[0] + ent->v.mins[0] - reach || center[0] > ent->v.origin[0] + ent->v.maxs[0] + reach ||
			center[1] < ent->v.origin[1] + ent->v.mins[1] - reach || center[1] > ent->v.origin[1] + ent->v.maxs[1] + reach ||
			fabsf (center[2] - feet) > reach + 4)
			continue;
		vec3_t down = {ent->v.origin[0], ent->v.origin[1], ent->v.origin[2] - 4};
		const trace_t floor = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, down, MOVE_NORMAL, ent);
		if (floor.fraction == 1)
		{
			ent->v.flags = flags & ~FL_ONGROUND;
			ent->v.groundentity = 0;
		}
	}
}

/*
The one way the terrain changes after generation. The op is quantized here and logged; the
quantized op is what every peer would replay. Radius and position are in Quake units.
*/
// Applies an op of any kind to the region and logs it; every peer replays the log in this order.
int SV_Terrain_PushOp (const terrain_op_t *op)
{
	terrain_t *t = terrain_active;
	if (!t)
		return 0;
	const int changed = Terrain_ApplyOp (t, op);
	if (!changed)
		return 0;
	if (sv_terrain_num_ops == sv_terrain_cap_ops)
	{
		sv_terrain_cap_ops = sv_terrain_cap_ops ? sv_terrain_cap_ops * 2 : 256;
		sv_terrain_ops = (terrain_op_t *)realloc (sv_terrain_ops, sv_terrain_cap_ops * sizeof (*sv_terrain_ops));
	}
	sv_terrain_ops[sv_terrain_num_ops++] = *op;
	KarstReleaseDugFloor (op);
	return changed;
}

int SV_Terrain_Edit (int kind, const float pos[3], float radius)
{
	terrain_t *t = terrain_active;
	if (!t)
		return 0;
	terrain_op_t op;
	memset (&op, 0, sizeof (op));
	op.kind = (uint8_t)kind;
	op.material = TERRAIN_MAT_FILL;
	op.radius = (uint16_t)(CLAMP (8.0f, radius, 512.0f) * TERRAIN_SUB / TERRAIN_CELL);
	for (int i = 0; i < 3; ++i)
		op.center[i] = (int32_t)floorf ((pos[i] - (float)t->origin[i]) * TERRAIN_SUB / TERRAIN_CELL + 0.5f);
	const int changed = SV_Terrain_PushOp (&op);
	if (changed)
		SV_Terrain_IceEdited (&op); // a dig may have cut an island loose
	return changed;
}

/*
Fills a gingerbread disk: radius across its axis, half_thickness along it (Quake units), the axis
given by normal (any length). The platform gun's way of adding to the cave.
*/
int SV_Terrain_Disk (const float pos[3], const float normal[3], float radius, float half_thickness)
{
	terrain_t  *t = terrain_active;
	const float len = t ? sqrtf (DotProduct (normal, normal)) : 0.0f;
	if (!t || len < 1e-3f)
		return 0;
	terrain_op_t op;
	memset (&op, 0, sizeof (op));
	op.kind = TERRAIN_OP_DISK;
	op.material = TERRAIN_MAT_GINGER;
	op.radius = (uint16_t)(CLAMP (8.0f, radius, 512.0f) * TERRAIN_SUB / TERRAIN_CELL);
	op.thickness = (uint8_t)(CLAMP (2.0f, half_thickness, 120.0f) * TERRAIN_SUB / TERRAIN_CELL);
	for (int i = 0; i < 3; ++i)
	{
		op.center[i] = (int32_t)floorf ((pos[i] - (float)t->origin[i]) * TERRAIN_SUB / TERRAIN_CELL + 0.5f);
		op.normal[i] = (int8_t)floorf (normal[i] / len * 127.0f + 0.5f);
	}
	return SV_Terrain_PushOp (&op);
}

int SV_Terrain_OpLog (const terrain_op_t **ops)
{
	*ops = sv_terrain_ops;
	return sv_terrain_num_ops;
}

static uint32_t PlaceRandom (uint32_t *s)
{
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s;
}

// Finds a spot where a box of this size rests on a walkable part of the cave floor.
static qboolean PlaceFindFloor (uint32_t *rng, const float mins[3], const float maxs[3], const float near[3], float min_dist, float max_dist, float out[3])
{
	const terrain_t *t = terrain_active;
	for (int attempt = 0; attempt < 3000; ++attempt)
	{
		float p[3], end[3];
		for (int a = 0; a < 3; ++a)
		{
			const float extent = (float)(t->size[a] * TERRAIN_CHUNK_UNITS);
			p[a] = (float)t->origin[a] + 64.0f + (float)(PlaceRandom (rng) % 4096) / 4096.0f * (extent - 128.0f);
		}
		const float d[3] = {p[0] - near[0], p[1] - near[1], p[2] - near[2]};
		const float dist = sqrtf (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
		if (dist < min_dist || dist > max_dist || Terrain_BoxOverlaps (t, p, mins, maxs) || SV_Ruins_BoxOverlaps (p, mins, maxs))
			continue;
		terrain_hit_t hit;
		end[0] = p[0];
		end[1] = p[1];
		end[2] = p[2] - 768.0f;
		if (!Terrain_TraceBox (t, p, mins, maxs, end, &hit) || hit.startsolid || hit.normal[2] < 0.85f)
			continue;
		out[0] = p[0];
		out[1] = p[1];
		out[2] = p[2] - 768.0f * hit.fraction + 1.0f;
		if (Terrain_BoxOverlaps (t, out, mins, maxs) || SV_Ruins_BoxOverlaps (out, mins, maxs))
			continue;
		return true;
	}
	return false;
}

int SV_Terrain_RelaxedSteps (void)
{
	return terrain_active && terrain_monsterstep.value;
}

float SV_Terrain_WalkNormal (void)
{
	return terrain_active ? terrain_active->walk_normal : 0.7f; // the slope cvar applies to the next cave
}

/*
Surface crawler prototype. The edict is an ordinary QuakeC fiend (its think, pain, death and melee
all still run), but its position is owned here: it is glued to the zero surface of the terrain
field, on floors, walls and ceilings alike, and walks at its enemy along that surface, through the
cave by the flow field below. A leap (QuakeC clears FL_ONGROUND and sets a velocity) lets go of the
surface until it lands or a second passes.
*/
static terrain_crawler_t *CrawlerFind (edict_t *ent)
{
	for (int i = 0; i < sv_terrain_num_crawlers; ++i)
		if (sv_terrain_crawlers[i].ent == ent)
			return &sv_terrain_crawlers[i];
	return NULL;
}

int SV_Terrain_IsCrawler (edict_t *ent)
{
	terrain_crawler_t *c = sv_terrain_num_crawlers ? CrawlerFind (ent) : NULL;
	return c && c->attached;
}

/*
Walking routes for ordinary monsters. terrain.c keeps a grid of cells a body can stand in and how
they join up (no climbs steeper than the monsters' terrain step); here it learns which cells the
map's own brushes fill, follows edits as they are made, and floods a distance field from whatever a
monster is chasing. SV_MoveToGoal asks for a heading from it before trying its stock chase, so the
QuakeC (ai_run and movetogoal) is unchanged. Fields are kept per player and body size, a few at once.
*/
#define WALK_SLOTS 8
static terrain_nav_t walk_nav;
static uint8_t		*walk_bsp_tested; // per walking cell: the map's brushes were asked about it
static unsigned		 walk_nav_epoch;
static int			 walk_nav_ops = -1, walk_nav_version;
// Each chased player has two fields per body size. The near one covers about WALK_NEAR_COST of
// walking around them and is flooded again whenever they reach another cell or the cave changes,
// in the same frame, so the monsters close by react to a new tunnel or platform at once; it costs
// only the cells it covers. The far one covers the whole cave for the monsters beyond that and is
// brought up to date every couple of seconds.
#define WALK_NEAR_COST	   120 // about 1900 units of walking
#define WALK_NEAR_COST_TOP 180 // for the most chased player
#define WALK_FAR_EVERY	   2.0
#define WALK_FAR_EVERY_TOP 1.0
static struct
{
	edict_t			  *goal;
	int				   cls, used_once;
	double			   used;
	int				   asks, demand; // monsters' requests this second, and over the last full second
	double			   demand_since;
	terrain_navfield_t near;
	int				   near_seed, near_version;
	double			   near_built;
	uint16_t		  *far;
	int				   far_seed, far_version;
	double			   far_built;
} walk_fields[WALK_SLOTS];

static double walk_far_frame = -1.0; // server time of the last whole-cave flood: one a frame at most

/*
Priority: a field's demand is how many monster thinks asked for it over the last second, i.e. how
hard that player is being chased. The most wanted field gets the larger near area and the faster
whole-cave refresh, takes the frame's one whole-cave flood first, and fields in demand are never
given up for another target. A player who outruns the pack keeps a fresh field behind them, so the
monsters follow their trail instead of losing them.
*/
// A field's demand, gone once nothing has asked for it for a second (its pack died or gave up).
static int WalkDemand (int i)
{
	const double used = walk_fields[i].used;
	return walk_fields[i].used_once && qcvm->time >= used && qcvm->time < used + 1.0 ? walk_fields[i].demand : 0;
}

static int WalkTopDemand (void)
{
	int top = 0;
	for (int i = 0; i < WALK_SLOTS; ++i)
		top = q_max (top, WalkDemand (i));
	return top;
}

// Fields nothing has asked for in a while give their memory back (a large cave's are megabytes each).
static void WalkFreeIdle (void)
{
	for (int i = 0; i < WALK_SLOTS; ++i)
		if (walk_fields[i].used_once && (qcvm->time < walk_fields[i].used || qcvm->time > walk_fields[i].used + 10.0))
		{
			Terrain_NavFieldFree (&walk_fields[i].near);
			free (walk_fields[i].far);
			walk_fields[i].far = NULL;
			walk_fields[i].used_once = 0;
			walk_fields[i].goal = NULL;
		}
}

// Per monster: where it last got to and when, to notice one that has stopped getting anywhere.
typedef struct
{
	vec3_t anchor; // where it was when it last moved 32 units
	double since, stock_until, last_chase;
	float retreat_yaw;
	qboolean retreat;
} walk_progress_t;
static walk_progress_t *walk_progress;
static int				walk_progress_cap;

static void WalkReset (void)
{
	free (walk_progress);
	walk_progress = NULL;
	walk_far_frame = -1.0;
	free (walk_bsp_tested);
	walk_bsp_tested = NULL;
	walk_progress_cap = 0;
	Terrain_NavFree (&walk_nav);
	walk_nav_ops = -1;
	for (int i = 0; i < WALK_SLOTS; ++i)
	{
		Terrain_NavFieldFree (&walk_fields[i].near);
		free (walk_fields[i].far);
	}
	memset (walk_fields, 0, sizeof (walk_fields)); // qcvm->time restarts with the map, so the stamps go too
}

// Asks the map whether a cell's centre is inside a brush, once per cell; 1 when it is.
static int WalkNavTestCell (int cell)
{
	if (walk_bsp_tested[cell])
		return 0;
	walk_bsp_tested[cell] = 1;
	vec3_t p;
	Terrain_NavCellCenter (&walk_nav, cell, p);
	const int contents = SV_HullPointContents (&qcvm->worldmodel->hulls[0], 0, p);
	if (contents != CONTENTS_SOLID && contents != CONTENTS_SKY && !SV_Ruins_PointSolid (p))
		return 0;
	Terrain_NavSetBlocked (&walk_nav, cell, 1);
	return 1;
}

// Brings the walking grid up to date with the terrain and its op log.
static qboolean WalkNavUpdate (void)
{
	const terrain_t *t = terrain_active;
	if (!t)
		return false;
	if (!walk_nav.flags || walk_nav_epoch != terrain_epoch)
	{
		WalkReset ();
		Terrain_NavInit (&walk_nav, t);
		walk_nav_epoch = terrain_epoch;
		// cells inside the map's brushes are closed whatever the field says; only open cells need
		// asking, and a dig that opens more asks about those as it comes (WalkNavTestCell)
		Terrain_NavRefreshAll (&walk_nav, t);
		free (walk_bsp_tested);
		walk_bsp_tested = (uint8_t *)calloc (walk_nav.count, 1);
		int blocked = 0;
		for (int i = 0; i < walk_nav.count; ++i)
			if (walk_nav.flags[i] & TERRAIN_NAV_AIR)
				blocked += WalkNavTestCell (i);
		Terrain_NavRefreshAll (&walk_nav, t);
		walk_nav_ops = sv_terrain_num_ops;
		++walk_nav_version;
		Con_DPrintf ("terrain: walking grid %dx%dx%d, %d cells inside brushes\n", walk_nav.dim[0], walk_nav.dim[1], walk_nav.dim[2], blocked);
	}
	const float climb_setting = sv_karst_version >= TERRAIN_KARST_FULL_VERSION ? karst_ground_climb.value : terrain_monsterclimb.value;
	const int climb = CLAMP (0, (int)climb_setting, TERRAIN_NAV_MAX_CLIMB);
	if (walk_nav.max_climb != climb)
	{
		walk_nav.max_climb = climb;
		++walk_nav_version;
	}
	if (walk_nav_ops != sv_terrain_num_ops)
	{
		for (int i = walk_nav_ops; i < sv_terrain_num_ops; ++i)
		{
			int lo[3], hi[3];
			Terrain_NavOpBox (&walk_nav, t, &sv_terrain_ops[i], lo, hi);
			for (int z = q_max (lo[2], 0); z <= q_min (hi[2], walk_nav.dim[2] - 1); ++z)
				for (int y = q_max (lo[1], 0); y <= q_min (hi[1], walk_nav.dim[1] - 1); ++y)
					for (int x = q_max (lo[0], 0); x <= q_min (hi[0], walk_nav.dim[0] - 1); ++x)
						WalkNavTestCell ((z * walk_nav.dim[1] + y) * walk_nav.dim[0] + x);
			Terrain_NavRefreshOp (&walk_nav, t, &sv_terrain_ops[i]);
		}
		walk_nav_ops = sv_terrain_num_ops;
		++walk_nav_version;
	}
	return true;
}

static int WalkClass (const edict_t *ent)
{
	return ent->v.maxs[0] - ent->v.mins[0] > 40.0f || ent->v.maxs[2] - ent->v.mins[2] > 72.0f;
}

static int WalkStandCell (const edict_t *ent, int cls, int down)
{
	const float feet[3] = {ent->v.origin[0], ent->v.origin[1], ent->v.origin[2] + ent->v.mins[2] + 8.0f};
	return Terrain_NavFindStand (&walk_nav, cls, feet, 1, down);
}

// The distance field toward goal for bodies of this class, or NULL when the goal has no floor.
/*
The field toward goal for bodies of this class that covers cell (the monster's): the near one when
the monster is inside it, else the far one. NULL when there is none yet or the goal has no floor.
*/
static const uint16_t *WalkField (edict_t *goal, int cls, int cell)
{
	WalkFreeIdle ();
	// a target in the air (jetpack, a jump) is chased to the floor under it
	const int seed = WalkStandCell (goal, cls, 8);
	int		  slot = -1;
	for (int i = 0; i < WALK_SLOTS && slot < 0; ++i)
		if (walk_fields[i].goal == goal && walk_fields[i].cls == cls && walk_fields[i].used_once)
			slot = i;
	if (slot < 0)
	{
		if (seed < 0)
			return NULL;
		// an empty slot, else the least wanted (then the one unused longest); a field still in use is
		// not given up
		slot = 0;
		for (int i = 1; i < WALK_SLOTS; ++i)
		{
			const qboolean empty = !walk_fields[i].used_once, slot_empty = !walk_fields[slot].used_once;
			if (slot_empty)
				break;
			if (empty || WalkDemand (i) < WalkDemand (slot) || (WalkDemand (i) == WalkDemand (slot) && walk_fields[i].used < walk_fields[slot].used))
				slot = i;
		}
		if (walk_fields[slot].used_once && qcvm->time >= walk_fields[slot].used && qcvm->time < walk_fields[slot].used + 1.0)
			return NULL;
		__typeof__ (walk_fields[0]) *f = &walk_fields[slot];
		if (!f->near.dist)
			Terrain_NavFieldInit (&walk_nav, &f->near);
		if (!f->far)
			f->far = (uint16_t *)malloc ((size_t)walk_nav.count * sizeof (uint16_t));
		f->goal = goal;
		f->cls = cls;
		f->used_once = 1;
		f->near_seed = f->far_seed = -1;
		f->near_built = f->far_built = -1.0;
		f->asks = f->demand = 0;
		f->demand_since = qcvm->time;
	}
	__typeof__ (walk_fields[0]) *f = &walk_fields[slot];
	f->used = qcvm->time;
	++f->asks;
	if (qcvm->time < f->demand_since || qcvm->time >= f->demand_since + 1.0)
	{
		f->demand = f->asks;
		f->asks = 0;
		f->demand_since = qcvm->time;
	}
	const qboolean top = f->demand > 0 && f->demand >= WalkTopDemand ();
	if (seed >= 0)
	{
		// near: redone the frame anything it depends on changes
		if ((seed != f->near_seed || f->near_version != walk_nav_version) && f->near_built != qcvm->time)
		{
			Terrain_NavFloodNear (&walk_nav, cls, &seed, 1, &f->near, top ? WALK_NEAR_COST_TOP : WALK_NEAR_COST);
			f->near_seed = seed;
			f->near_version = walk_nav_version;
			f->near_built = qcvm->time;
		}
		// far: the whole cave, every couple of seconds at most
		// far: the whole cave, every second or two, one such flood a frame, the most chased first
		// (a field never built yet goes first of all: until then its monsters have nothing)
		const qboolean far_stale = f->far_seed < 0 || seed != f->far_seed || f->far_version != walk_nav_version;
		const double   every = top ? WALK_FAR_EVERY_TOP : WALK_FAR_EVERY;
		const qboolean frame_free = walk_far_frame != qcvm->time || f->far_built < 0.0;
		if (far_stale && frame_free && (f->far_built < 0.0 || qcvm->time < f->far_built || qcvm->time >= f->far_built + every))
		{
			walk_far_frame = qcvm->time;
			Terrain_NavFlood (&walk_nav, cls, &seed, 1, f->far);
			f->far_seed = seed;
			f->far_version = walk_nav_version;
			f->far_built = qcvm->time;
		}
	}
	if (cell >= 0 && f->near_seed >= 0 && f->near.dist[cell] != TERRAIN_NAV_FAR)
		return f->near.dist;
	return f->far_seed >= 0 ? f->far : NULL;
}

static int WalkSteps (edict_t *ent, edict_t *goal)
{
	if (!WalkNavUpdate () || goal == qcvm->edicts || goal->free)
		return -1;
	const int		cls = WalkClass (ent);
	const int		cell = WalkStandCell (ent, cls, 2);
	const uint16_t *dist = WalkField (goal, cls, cell);
	if (cell < 0)
		return -2; // not standing anywhere the grid knows
	return dist && dist[cell] != TERRAIN_NAV_FAR ? dist[cell] : -1;
}

// Turns toward yaw and steps, but keeps the turn only when a step that way is possible: turning
// toward one heading and then another in the same think would leave the monster facing neither.
static qboolean WalkTry (edict_t *ent, float yaw, float dist)
{
	const float angle = ent->v.angles[YAW], ideal = ent->v.ideal_yaw;
	if (SV_StepDirection (ent, anglemod (yaw), dist))
		return true;
	ent->v.angles[YAW] = angle; // a refused heading leaves the monster facing as it was
	ent->v.ideal_yaw = ideal;
	return false;
}

// True when the way ahead is clear and there is no floor within a step of the feet: the monster is
// at a ledge, not held back by something in its way.
static qboolean WalkAtLip (edict_t *ent, float yaw)
{
	vec3_t		ahead, below;
	const float reach = (ent->v.maxs[0] - ent->v.mins[0]) * 0.5f + 16.0f;
	ahead[0] = ent->v.origin[0] + cosf (yaw * M_PI / 180.0f) * reach;
	ahead[1] = ent->v.origin[1] + sinf (yaw * M_PI / 180.0f) * reach;
	ahead[2] = ent->v.origin[2];
	trace_t way = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, ahead, MOVE_NORMAL, ent);
	if (way.startsolid || way.allsolid || way.fraction < 1.0f)
		return false;
	VectorCopy (ahead, below);
	below[2] -= 42.0f; // the deepest step SV_movestep takes on terrain
	trace_t floor = SV_Move (ahead, ent->v.mins, ent->v.maxs, below, MOVE_NOMONSTERS, ent);
	return !floor.startsolid && floor.fraction == 1.0f;
}

/*
Called by SV_MoveToGoal for a monster on the ground. Steps the monster along its route toward goal
and returns true; returns false when the stock chase should decide (no terrain, a flyer or crawler,
a target that is not a player, no route, or the target close by).
*/
void PF_changeyaw (void);
extern cvar_t sv_gravity;

// A monster whose box ended up inside the terrain (a fill, an explosion's dig next to it, a bad
// landing) can take no step at all. Push it out along the field's gradient, a little at a time.
static float CrawlerGradient (const terrain_t *t, const float p[3], float g[3]);

// Something solid came or went outside the op log (a building): the walking grid and the crawlers'
// flow field are built again when next asked.
void SV_Terrain_InvalidateNav (void)
{
	WalkReset ();
	nav_ops_seen = -1;
}

int SV_Terrain_BoxInBrushes (const float origin[3], const float mins[3], const float maxs[3])
{
	for (int k = 0; k < 9; ++k)
	{
		vec3_t p;
		for (int a = 0; a < 3; ++a)
			p[a] = origin[a] + (k == 8 ? (mins[a] + maxs[a]) * 0.5f : ((k >> a) & 1) ? maxs[a] - 1.0f : mins[a] + 1.0f);
		if (SV_HullPointContents (&qcvm->worldmodel->hulls[0], 0, p) == CONTENTS_SOLID)
			return 1;
	}
	return 0;
}

static void WalkUnstick (edict_t *ent)
{
	const terrain_t *t = terrain_active;
	for (int i = 0; i < 4 && Terrain_BoxOverlaps (t, ent->v.origin, ent->v.mins, ent->v.maxs); ++i)
	{
		float centre[3], g[3];
		for (int a = 0; a < 3; ++a)
			centre[a] = ent->v.origin[a] + (ent->v.mins[a] + ent->v.maxs[a]) * 0.5f;
		if (CrawlerGradient (t, centre, g) < 0.05f)
			break;
		vec3_t to;
		VectorMA (ent->v.origin, 4.0f, g, to);
		if (SV_Terrain_BoxInBrushes (to, ent->v.mins, ent->v.maxs))
			break; // out of the cave but into the map: stay put
		VectorCopy (to, ent->v.origin);
	}
	SV_LinkEdict (ent, false);
}

// Jumps from the foot of a ledge onto it, the way a drop goes off one: just enough to clear the lip.
static void WalkLeap (edict_t *ent, int target, float yaw_deg)
{
	vec3_t top;
	Terrain_NavCellCenter (&walk_nav, target, top);
	const float rise = q_max (top[2] - TERRAIN_NAV_CELL * 0.5f - (ent->v.origin[2] + ent->v.mins[2]), 16.0f) + 24.0f;
	const float g = q_max (sv_gravity.value, 100.0f), up = sqrtf (2.0f * g * rise);
	const float yaw = yaw_deg * M_PI / 180.0f;
	ent->v.velocity[0] = cosf (yaw) * 110.0f;
	ent->v.velocity[1] = sinf (yaw) * 110.0f;
	ent->v.velocity[2] = up;
	ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
	ent->v.groundentity = 0;
}

// Turns toward yaw and reports whether it already faces it closely enough to jump or drop.
static qboolean WalkFace (edict_t *ent, float yaw)
{
	ent->v.ideal_yaw = anglemod (yaw);
	PF_changeyaw ();
	return fabsf (anglemod (ent->v.angles[YAW] - ent->v.ideal_yaw + 180.0f) - 180.0f) < 30.0f;
}

float SV_Terrain_MonsterFloorNormal (void)
{
	return sv_karst_version >= TERRAIN_KARST_FULL_VERSION ? CLAMP (0.0f, karst_ground_normal.value, 1.0f) : 0.0f;
}

static qboolean WalkBackOut (edict_t *ent, float distance)
{
	const float yaw = ent->v.angles[YAW];
	return WalkTry (ent, yaw + 180.0f, distance) ||
		WalkTry (ent, yaw + 130.0f, distance) || WalkTry (ent, yaw - 130.0f, distance);
}

int SV_Terrain_MoveToGoal (edict_t *ent, edict_t *goal, float dist)
{
	if (!terrain_active || !terrain_pathfind.value || ((int)ent->v.flags & (FL_FLY | FL_SWIM)) || SV_Terrain_IsCrawler (ent))
		return false;
	// players only: monsters fighting each other are usually close, and a field per monster would
	// churn the few kept
	if (goal == qcvm->edicts || goal->free || !((int)goal->v.flags & FL_CLIENT) || !WalkNavUpdate ())
		return false;
	WalkUnstick (ent);
	const int		cls = WalkClass (ent);
	const int		cell = WalkStandCell (ent, cls, 2);
	const uint16_t *field = cell >= 0 ? WalkField (goal, cls, cell) : NULL;
	if (cell < 0 || !field || field[cell] == TERRAIN_NAV_FAR || field[cell] <= 3)
		return false;

	// A monster that has not got closer in a few seconds is stuck on something the grid cannot see
	// (another monster, a step the slope rules refuse): give it a second of the stock chase, whose
	// random turns usually shake it loose.
	const int num = NUM_FOR_EDICT (ent);
	if (num >= walk_progress_cap)
	{
		const int cap = q_max (num + 1, qcvm->num_edicts);
		walk_progress = (walk_progress_t *)realloc (walk_progress, cap * sizeof (*walk_progress));
		memset (walk_progress + walk_progress_cap, 0, (cap - walk_progress_cap) * sizeof (*walk_progress));
		walk_progress_cap = cap;
	}
	walk_progress_t *wp = &walk_progress[num];
	// stuck means not getting anywhere itself: it has stayed within 32 units of one spot for three
	// seconds (a player outrunning it is not that)
	vec3_t			 moved;
	VectorSubtract (ent->v.origin, wp->anchor, moved);
	// (time spent standing to fire, not chasing, does not count)
	const qboolean gap = qcvm->time < wp->last_chase || qcvm->time > wp->last_chase + 0.5;
	wp->last_chase = qcvm->time;
	if (gap || qcvm->time < wp->since || !wp->since || DotProduct (moved, moved) > 32.0f * 32.0f)
	{
		VectorCopy (ent->v.origin, wp->anchor);
		wp->since = qcvm->time;
	}
	if (qcvm->time < wp->stock_until)
	{
		if (wp->retreat && WalkTry (ent, wp->retreat_yaw, dist))
			return true;
		wp->retreat = false;
		return false;
	}
	if (qcvm->time > wp->since + 3.0)
	{
		wp->stock_until = qcvm->time + 1.0;
		wp->since = qcvm->time + 1.0;
		wp->retreat = sv_karst_version >= TERRAIN_KARST_FULL_VERSION && WalkBackOut (ent, dist);
		wp->retreat_yaw = ent->v.ideal_yaw;
		return wp->retreat;
	}

	// look a few cells down the route; aiming past the next cell cuts the grid's corners. Not past a
	// ledge, up or down: that is taken square on.
	int route[4], n = 0;
	for (int c = cell, next; n < 4 && (next = Terrain_NavNext (&walk_nav, cls, field, c)) >= 0; c = next)
	{
		route[n++] = next;
		if (Terrain_NavIsDrop (&walk_nav, c, next) || Terrain_NavIsClimb (&walk_nav, c, next))
			break;
	}
	if (!n)
		return false;
	float yaws[2];
	for (int k = 0; k < 2; ++k)
	{
		vec3_t p;
		Terrain_NavCellCenter (&walk_nav, route[k ? 0 : n - 1], p);
		yaws[k] = atan2f (p[1] - ent->v.origin[1], p[0] - ent->v.origin[0]) * 180.0f / M_PI;
	}
	if (WalkTry (ent, yaws[0], dist) || (n > 1 && WalkTry (ent, yaws[1], dist)))
		return true;
	if (Terrain_NavIsDrop (&walk_nav, cell, route[0]) && WalkAtLip (ent, yaws[1]))
	{
		// At the lip, where a step is refused for walking off an edge: once it faces the drop, it
		// steps off and falls as ordinary step physics, just fast enough to clear the lip and land
		// in the next cell.
		if (WalkFace (ent, yaws[1]))
		{
			vec3_t		landing;
			const float yaw = yaws[1] * M_PI / 180.0f;
			Terrain_NavCellCenter (&walk_nav, route[0], landing);
			const float fall = q_max (ent->v.origin[2] + ent->v.mins[2] - (landing[2] - TERRAIN_NAV_CELL * 0.5f), 16.0f);
			const float airtime = sqrtf (2.0f * fall / q_max (sv_gravity.value, 100.0f));
			const float speed = CLAMP (60.0f, 48.0f / airtime, 160.0f);
			ent->v.velocity[0] = cosf (yaw) * speed;
			ent->v.velocity[1] = sinf (yaw) * speed;
			ent->v.velocity[2] = 0;
			ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
			ent->v.groundentity = 0;
		}
		return true;
	}
	if (Terrain_NavIsClimb (&walk_nav, cell, route[0]))
	{
		// At the foot of a ledge on the route: once it faces it, it jumps up.
		if (WalkFace (ent, yaws[1]))
			WalkLeap (ent, route[0], yaws[1]);
		return true;
	}
	static const float around[4] = {45, -45, 90, -90};
	for (int k = 0; k < 4; ++k)
		if (WalkTry (ent, yaws[1] + around[k], dist))
			return true;
	return false; // boxed in: the stock chase shuffles it loose
}

/*
Flow field for the crawlers: a coarse grid over the region, each open cell holding its walking
distance (through open cells) to the nearest living player. Stepping to the neighbour with the
smallest number is the way through the cave, whatever shape digging has left it in. The open-cell
mask is rebuilt at most once a second after an edit, the distances four times a second.
*/
#define NAV_CELL 32.0f
#define NAV_FAR	 0xffff
static uint8_t	*nav_air;
static uint16_t *nav_dist;
static int		*nav_queue;
static int		 nav_dim[3];
static double	 nav_air_time, nav_dist_time;

static int NavIndex (const terrain_t *t, const float p[3])
{
	int c[3];
	for (int a = 0; a < 3; ++a)
	{
		c[a] = (int)floorf ((p[a] - (float)t->origin[a]) / NAV_CELL);
		if (c[a] < 0 || c[a] >= nav_dim[a])
			return -1;
	}
	return (c[2] * nav_dim[1] + c[1]) * nav_dim[0] + c[0];
}

static void NavUpdate (const terrain_t *t)
{
	int dim[3];
	for (int a = 0; a < 3; ++a)
		dim[a] = (int)((float)(t->size[a] * TERRAIN_CHUNK_UNITS) / NAV_CELL);
	const int count = dim[0] * dim[1] * dim[2];
	if (!nav_air || dim[0] != nav_dim[0] || dim[1] != nav_dim[1] || dim[2] != nav_dim[2])
	{
		free (nav_air);
		free (nav_dist);
		free (nav_queue);
		nav_air = (uint8_t *)malloc (count);
		nav_dist = (uint16_t *)malloc (count * sizeof (uint16_t));
		nav_queue = (int *)malloc (count * sizeof (int));
		memcpy (nav_dim, dim, sizeof (dim));
		nav_ops_seen = -1;
	}
	if (nav_ops_seen < 0 || (nav_ops_seen != sv_terrain_num_ops && qcvm->time > nav_air_time + 1.0))
	{
		WalkNavUpdate (); // for the map's own solid cells
		int i = 0;
		for (int z = 0; z < dim[2]; ++z)
			for (int y = 0; y < dim[1]; ++y)
				for (int x = 0; x < dim[0]; ++x, ++i)
				{
					const float p[3] = {
						(float)t->origin[0] + ((float)x + 0.5f) * NAV_CELL, (float)t->origin[1] + ((float)y + 0.5f) * NAV_CELL,
						(float)t->origin[2] + ((float)z + 0.5f) * NAV_CELL};
					const float d = Terrain_SampleWorld (t, p);
					const int	blocked = walk_nav.flags && (walk_nav.flags[i] & TERRAIN_NAV_BLOCKED);
					nav_air[i] = d <= 6.0f || blocked ? 0 : d < 50.0f ? 2 : 1; // 2: air a crawler's body can be in while its feet are on the surface
				}
		nav_stats[0] = 0;
		for (int c = 0; c < count; ++c)
			nav_stats[0] += nav_air[c] == 2;
		nav_ops_seen = sv_terrain_num_ops;
		nav_air_time = qcvm->time;
		nav_dist_time = -1.0;
	}
	if (nav_dist_time >= 0.0 && qcvm->time < nav_dist_time + 0.25 && qcvm->time >= nav_dist_time)
		return;
	nav_dist_time = qcvm->time;
	memset (nav_dist, 0xff, count * sizeof (uint16_t));
	const double began = Sys_DoubleTime ();
	const int	 surface = terrain_crawler_nav.value >= 2;
	int			 head = 0, tail = 0;
	nav_stats[1] = 0;
	for (int i = 1; i <= svs.maxclients; ++i)
	{
		edict_t *pl = EDICT_NUM (i);
		if (!svs.clients[i - 1].active || pl->v.health <= 0)
			continue;
		const int cell = NavIndex (t, pl->v.origin);
		if (cell < 0)
			continue;
		if (!surface)
		{
			if (nav_dist[cell] == NAV_FAR)
			{
				nav_dist[cell] = 0; // seeded even when the cell reads solid: the player is in it
				nav_queue[tail++] = cell;
			}
			continue;
		}
		// Surface field: the goal is every surface cell near the player, nearest first, so a
		// player in mid air or mid floor still pulls crawlers to the closest footing around them.
		const int px = cell % dim[0], py = (cell / dim[0]) % dim[1], pz = cell / (dim[0] * dim[1]);
		int		  found = 0;
		for (int r = 0; r <= 24 && found < 2; ++r) // two rings past the first hit, then stop
		{
			for (int z = pz - r; z <= pz + r; ++z)
				for (int y = py - r; y <= py + r; ++y)
					for (int x = px - r; x <= px + r; ++x)
					{
						if (x < 0 || y < 0 || z < 0 || x >= dim[0] || y >= dim[1] || z >= dim[2])
							continue;
						if (abs (x - px) != r && abs (y - py) != r && abs (z - pz) != r)
							continue; // only the shell of the cube at this radius
						const int c = (z * dim[1] + y) * dim[0] + x;
						if (nav_air[c] != 2 || nav_dist[c] <= r)
							continue;
						if (nav_dist[c] == NAV_FAR)
							++nav_stats[1];
						nav_dist[c] = (uint16_t)r;
						nav_queue[tail++] = c;
						found = q_max (found, 1);
					}
			if (found)
				++found;
		}
	}
	const int plane = dim[0] * dim[1];
	const int step[18] = {1,		  -1,		  dim[0],		  -dim[0],		  plane,		  -plane,		  1 + dim[0],	  1 - dim[0],	  -1 + dim[0],
						  -1 - dim[0], 1 + plane, 1 - plane,	  -1 + plane,	  -1 - plane,	  dim[0] + plane, dim[0] - plane, -dim[0] + plane, -dim[0] - plane};
	const int off[18][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0},  {0, -1, 0}, {0, 0, 1},	{0, 0, -1}, {1, 1, 0}, {1, -1, 0}, {-1, 1, 0},
							{-1, -1, 0}, {1, 0, 1}, {1, 0, -1}, {-1, 0, 1}, {-1, 0, -1}, {0, 1, 1},	 {0, 1, -1}, {0, -1, 1}, {0, -1, -1}};
	const int nbrs = surface ? 18 : 6;
	const int cap = count * 4; // the queue is a ring: a cell can be queued again when a shorter way is found
	int		  reached = 0, pushes = tail;
	while (head != tail && pushes < cap)
	{
		const int cell = nav_queue[head];
		head = (head + 1) % count;
		const int x = cell % dim[0], y = (cell / dim[0]) % dim[1], z = cell / plane;
		const int d = nav_dist[cell] + 1;
		if (d >= NAV_FAR)
			continue;
		++reached;
		for (int n = 0; n < nbrs; ++n)
		{
			const int nx = x + off[n][0], ny = y + off[n][1], nz = z + off[n][2];
			if (nx < 0 || ny < 0 || nz < 0 || nx >= dim[0] || ny >= dim[1] || nz >= dim[2])
				continue;
			const int next = cell + step[n];
			if ((surface ? nav_air[next] != 2 : !nav_air[next]) || nav_dist[next] <= d)
				continue;
			if ((tail + 1) % count == head)
				break;
			nav_dist[next] = (uint16_t)d;
			nav_queue[tail] = next;
			tail = (tail + 1) % count;
			++pushes;
		}
	}
	nav_stats[2] = reached;
	nav_ms = (float)((Sys_DoubleTime () - began) * 1000.0);
}

// Downhill direction of the field at p, along the surface whose normal is given: every reached
// neighbour cell pulls or pushes by how much nearer or farther it is, counting only the part of
// its offset that lies in the surface. False when p is cut off or the field is flat here.
static qboolean NavDirection (const terrain_t *t, const float p[3], const float normal[3], float dir[3], int *cells_away)
{
	int	  base[3], best = NAV_FAR, ds[27], n = 0, sum = 0, got = 0;
	float offs[27][3];
	for (int a = 0; a < 3; ++a)
		base[a] = (int)floorf ((p[a] - (float)t->origin[a]) / NAV_CELL);
	for (int dz = -1; dz <= 1; ++dz)
		for (int dy = -1; dy <= 1; ++dy)
			for (int dx = -1; dx <= 1; ++dx, ++n)
			{
				const int x = base[0] + dx, y = base[1] + dy, z = base[2] + dz;
				ds[n] = NAV_FAR;
				if (x < 0 || y < 0 || z < 0 || x >= nav_dim[0] || y >= nav_dim[1] || z >= nav_dim[2])
					continue;
				ds[n] = nav_dist[(z * nav_dim[1] + y) * nav_dim[0] + x];
				if (ds[n] == NAV_FAR)
					continue;
				offs[n][0] = (float)t->origin[0] + ((float)x + 0.5f) * NAV_CELL - p[0];
				offs[n][1] = (float)t->origin[1] + ((float)y + 0.5f) * NAV_CELL - p[1];
				offs[n][2] = (float)t->origin[2] + ((float)z + 0.5f) * NAV_CELL - p[2];
				best = q_min (best, ds[n]);
				sum += ds[n];
				++got;
			}
	if (!got)
		return false;
	const float here = ds[13] != NAV_FAR ? (float)ds[13] : (float)sum / (float)got;
	dir[0] = dir[1] = dir[2] = 0;
	for (n = 0; n < 27; ++n)
	{
		if (ds[n] == NAV_FAR || n == 13)
			continue;
		float tan[3];
		VectorMA (offs[n], -DotProduct (offs[n], normal), normal, tan);
		const float len = sqrtf (DotProduct (offs[n], offs[n])) + 0.01f;
		VectorMA (dir, (here - (float)ds[n]) / len, tan, dir);
	}
	*cells_away = best;
	const float len = sqrtf (DotProduct (dir, dir));
	if (len < 0.05f)
		return false;
	VectorScale (dir, 48.0f / len, dir);
	return true;
}

int SV_Terrain_AirRoute (const float p[3], float dir[3])
{
	const terrain_t *t = terrain_active;
	int				 cells = 0;
	const float		 none[3] = {0, 0, 0}; // no surface to keep to: a flyer's route is through the air
	if (!t)
		return 0;
	NavUpdate (t);
	return NavDirection (t, p, none, dir, &cells) && cells > 1;
}

static float CrawlerGradient (const terrain_t *t, const float p[3], float g[3])
{
	const float h = 8.0f;
	for (int a = 0; a < 3; ++a)
	{
		float hi[3] = {p[0], p[1], p[2]}, lo[3] = {p[0], p[1], p[2]};
		hi[a] += h;
		lo[a] -= h;
		g[a] = Terrain_SampleWorld (t, hi) - Terrain_SampleWorld (t, lo);
	}
	const float len = sqrtf (DotProduct (g, g));
	if (len > 1e-4f)
		VectorScale (g, 1.0f / len, g);
	return len;
}

// Pulls p onto the surface; false when the field is flat here (too far from any surface).
static qboolean CrawlerProject (const terrain_t *t, float p[3], float normal[3])
{
	for (int i = 0; i < 4; ++i)
	{
		float g[3];
		if (CrawlerGradient (t, p, g) < 0.05f)
			return false;
		const float d = Terrain_SampleWorld (t, p);
		VectorMA (p, -d, g, p);
	}
	return CrawlerGradient (t, p, normal) >= 0.05f;
}

static void CrawlerPose (terrain_crawler_t *c, const float feet[3])
{
	edict_t *ent = c->ent;
	float	*n = c->normal, *f = c->forward;
	// forward stays in the surface
	VectorMA (f, -DotProduct (f, n), n, f);
	if (VectorNormalize (f) < 0.01f)
	{
		const float any[3] = {n[2], n[0], n[1]};
		CrossProduct (n, any, f);
		VectorNormalize (f);
	}
	VectorMA (feet, c->feet, n, ent->v.origin);
	// model angles: positive pitch looks up; roll brings the model's up onto the surface normal
	const float yaw = atan2f (f[1], f[0]), pitch = atan2f (f[2], sqrtf (f[0] * f[0] + f[1] * f[1]));
	vec3_t		view = {-pitch * 180.0f / M_PI, yaw * 180.0f / M_PI, 0}, fw, right0, up0;
	AngleVectors (view, fw, right0, up0);
	ent->v.angles[0] = pitch * 180.0f / M_PI;
	ent->v.angles[1] = yaw * 180.0f / M_PI;
	ent->v.angles[2] = atan2f (DotProduct (n, right0), DotProduct (n, up0)) * 180.0f / M_PI;
	ent->v.ideal_yaw = ent->v.angles[1];
	// the hit box follows the body, which hangs off the surface along the normal
	for (int a = 0; c->sized && a < 3; ++a)
	{
		const float centre = (c->height * 0.5f - c->feet) * n[a];
		const float half = a == 2 ? q_max (c->height * 0.42f, c->half_width) : c->half_width;
		ent->v.mins[a] = centre - half;
		ent->v.maxs[a] = centre + half;
		ent->v.size[a] = half * 2.0f;
	}
	eval_t *scale = GetEdictFieldValue (ent, qcvm->extfields.scale);
	if (scale && c->scale != 1.0f)
		scale->_float = c->scale;
	ent->v.flags = (int)ent->v.flags | FL_ONGROUND;
	ent->v.groundentity = EDICT_TO_PROG (qcvm->edicts);
	ent->v.velocity[0] = ent->v.velocity[1] = ent->v.velocity[2] = 0;
	SV_LinkEdict (ent, true);
}

/*
Whether a crawler may move its feet from feet to next (on a surface with normal n). The body must
stay out of the map's brushes, and must not push into another monster or a player: a move that
brings two bodies closer than they are wide is refused, one that separates them is allowed, so a
pile can always untangle.
*/
static qboolean CrawlerRoom (const terrain_crawler_t *c, const float feet[3], const float next[3], const float n[3])
{
	float body[3], was[3];
	VectorMA (next, c->height * 0.5f, n, body);
	VectorMA (feet, c->height * 0.5f, c->normal, was);
	const int contents = SV_PointContents (body);
	if (contents == CONTENTS_SOLID || contents == CONTENTS_SKY)
		return false;
	for (int e = 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *other = EDICT_NUM (e);
		if (other == c->ent || other->free || other->v.solid == SOLID_NOT || other->v.health <= 0 || !((int)other->v.flags & (FL_MONSTER | FL_CLIENT)))
			continue;
		float centre[3], d_new[3], d_old[3];
		for (int a = 0; a < 3; ++a)
			centre[a] = other->v.origin[a] + (other->v.mins[a] + other->v.maxs[a]) * 0.5f;
		VectorSubtract (body, centre, d_new);
		VectorSubtract (was, centre, d_old);
		const float room = c->half_width + q_max (other->v.maxs[0] - other->v.mins[0], other->v.maxs[2] - other->v.mins[2]) * 0.35f;
		const float near2 = DotProduct (d_new, d_new);
		if (near2 < room * room && near2 < DotProduct (d_old, d_old))
			return false; // closing on a player stops at arm's length, which is within its melee reach
	}
	return true;
}

int SV_Terrain_CrawlerFrame (edict_t *ent)
{
	const terrain_t *t = terrain_active;
	if (!t || !sv_terrain_num_crawlers)
		return 0;
	terrain_crawler_t *c = CrawlerFind (ent);
	if (!c)
		return 0;
	if (ent->free || (ent->v.health <= 0 && c->sized))
	{
		// dead: let go of the wall and fall like any corpse
		ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
		ent->v.angles[0] = ent->v.angles[2] = 0;
		*c = sv_terrain_crawlers[--sv_terrain_num_crawlers];
		return 0;
	}
	if (!c->sized && ent->v.takedamage && ent->v.maxs[2] - ent->v.mins[2] > 1.0f)
	{
		// QuakeC has finished its (possibly delayed) start: take the box it chose
		c->feet = -ent->v.mins[2] * c->scale;
		c->half_width = ent->v.maxs[0] * c->scale;
		c->height = (ent->v.maxs[2] - ent->v.mins[2]) * c->scale;
		c->sized = 1;
		if (c->want_health > 0)
			ent->v.health = ent->v.max_health = c->want_health;
	}
	float feet[3];
	if (!c->attached)
	{
		const float speed2 = DotProduct (ent->v.velocity, ent->v.velocity);
		const qboolean landed = ((int)ent->v.flags & FL_ONGROUND) != 0;
		if (!landed && speed2 > 60.0f * 60.0f && qcvm->time - c->air_since < 1.0)
			return 0; // still in the air: ordinary monster physics
		VectorCopy (ent->v.origin, feet);
		float n[3];
		if (!CrawlerProject (t, feet, n))
			return 0;
		VectorCopy (n, c->normal);
		c->attached = 1;
		if (!landed)
		{
			// the leap never reached a floor, so QuakeC is still waiting for its touch
			eval_t *run = GetEdictFieldValue (ent, ED_FindFieldOffset ("th_run"));
			ent->v.touch = 0;
			if (run && run->function)
			{
				ent->v.think = run->function;
				ent->v.nextthink = qcvm->time + 0.1;
			}
		}
		CrawlerPose (c, feet);
		return 1;
	}
	if (!((int)ent->v.flags & FL_ONGROUND) && DotProduct (ent->v.velocity, ent->v.velocity) > 100.0f * 100.0f)
	{
		c->attached = 0; // QuakeC started a leap
		c->air_since = qcvm->time;
		ent->v.angles[0] = ent->v.angles[2] = 0;
		VectorCopy (ent->v.origin, feet);
		ent->v.mins[0] = ent->v.mins[1] = -c->half_width;
		ent->v.mins[2] = -c->feet;
		ent->v.maxs[0] = ent->v.maxs[1] = c->half_width;
		ent->v.maxs[2] = c->height - c->feet;
		VectorSubtract (ent->v.maxs, ent->v.mins, ent->v.size);
		return 0;
	}
	VectorMA (ent->v.origin, -c->feet, c->normal, feet);
	edict_t *enemy = PROG_TO_EDICT (ent->v.enemy);
	if (enemy == qcvm->edicts && qcvm->time > 2.0 && ent->v.takedamage)
	{
		// A swarm does not wait to see you: wake for the nearest living player in range.
		dfunction_t *found = ED_FindFunction ("FoundTarget");
		float		 best = terrain_crawler_sense.value;
		edict_t		*pick = NULL;
		for (int i = 1; i <= svs.maxclients; ++i)
		{
			edict_t *pl = EDICT_NUM (i);
			vec3_t	 d;
			if (!svs.clients[i - 1].active || pl->v.health <= 0 || ((int)pl->v.flags & FL_NOTARGET))
				continue;
			VectorSubtract (pl->v.origin, ent->v.origin, d);
			const float dist = sqrtf (DotProduct (d, d));
			if (dist < best)
			{
				best = dist;
				pick = pl;
			}
		}
		if (pick && found)
		{
			ent->v.enemy = EDICT_TO_PROG (pick);
			pr_global_struct->self = EDICT_TO_PROG (ent);
			pr_global_struct->time = qcvm->time;
			PR_ExecuteProgram (found - qcvm->functions);
			enemy = pick;
		}
	}
	if (enemy != qcvm->edicts && !enemy->free && enemy->v.health > 0)
	{
		float to[3], body[3];
		const float reach = 52.0f + c->half_width; // stop here and let QuakeC attack
		VectorMA (feet, c->height * 0.5f, c->normal, body);
		VectorSubtract (enemy->v.origin, body, to);
		const float dist = sqrtf (DotProduct (to, to));
		// Far off, follow the flow field through the cave; close by, go straight at them.
		int	  cells = 0;
		float flow[3];
		const int nav = (int)terrain_crawler_nav.value;
		float	  low[3]; // a point just off the surface, inside the band the surface field covers
		VectorMA (feet, 24.0f, c->normal, low);
		if (nav)
			NavUpdate (t);
		c->dbg = 0;
		if (nav >= 2 && dist > reach)
		{
			// Commit to a point a cell or so ahead for a moment: re-picking every frame makes it
			// dither between two equally good cells at a ridge or a corner.
			float gap[3];
			VectorSubtract (c->nav_goal, low, gap);
			if (qcvm->time >= c->nav_until || qcvm->time < c->nav_until - 1.0 || DotProduct (gap, gap) < 20.0f * 20.0f)
			{
				if (NavDirection (t, low, c->normal, flow, &cells) && cells > 0)
				{
					if (cells < c->nav_best || cells > c->nav_best + 6 || qcvm->time < c->nav_gain_at)
					{
						c->nav_best = cells;
						c->nav_gain_at = qcvm->time;
					}
					else if (cells > 3 && qcvm->time > c->nav_gain_at + 2.0)
					{
						// Walking is getting it nowhere (a spike, a lip, a seam in the surface):
						// hop off the surface the way it wants to go and take hold where it lands.
						float v[3];
						VectorCopy (flow, v);
						VectorNormalize (v);
						VectorScale (v, 260.0f, v);
						VectorMA (v, 220.0f, c->normal, ent->v.velocity);
						c->nav_gain_at = qcvm->time;
						c->nav_until = 0;
						c->attached = 0;
						c->air_since = qcvm->time;
						++nav_stats[3];
						ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
						ent->v.angles[0] = ent->v.angles[2] = 0;
						VectorMA (body, 12.0f, c->normal, ent->v.origin);
						ent->v.mins[0] = ent->v.mins[1] = -c->half_width;
						ent->v.mins[2] = -c->feet;
						ent->v.maxs[0] = ent->v.maxs[1] = c->half_width;
						ent->v.maxs[2] = c->height - c->feet;
						VectorSubtract (ent->v.maxs, ent->v.mins, ent->v.size);
						SV_LinkEdict (ent, false);
						return 0;
					}
					VectorAdd (low, flow, c->nav_goal);
					c->nav_until = qcvm->time + 0.5;
				}
				else
					c->nav_until = 0;
			}
			if (c->nav_until > 0)
			{
				VectorSubtract (c->nav_goal, low, to);
				c->dbg = 1;
			}
		}
		else if (nav == 1 && dist > 160.0f && NavDirection (t, body, c->normal, flow, &cells) && cells > 3)
			VectorCopy (flow, to);
		// Headway: when it has stopped getting closer for a while and the enemy is near and in
		// sight, the surface does not lead there (they are in the air, or across a gap): jump.
		if (dist < c->best_dist - 12.0f || dist > c->best_dist + 96.0f)
		{
			c->best_dist = dist;
			c->stall_since = qcvm->time;
		}
		if (terrain_crawler_pounce.value > 0 && dist > reach + 16.0f && dist < terrain_crawler_pounce.value && qcvm->time > c->stall_since + 0.6 &&
			qcvm->time > c->pounce_at + 2.5 && qcvm->time >= c->pounce_at)
		{
			terrain_hit_t hit;
			const float	  small_mins[3] = {-6, -6, -6}, small_maxs[3] = {6, 6, 6};
			float		  from[3], aim[3];
			VectorMA (body, 12.0f, c->normal, from);
			VectorCopy (enemy->v.origin, aim);
			c->pounce_at = qcvm->time;
			if (!Terrain_TraceBox (t, from, small_mins, small_maxs, aim, &hit) || hit.fraction > 0.9f)
			{
				float v[3];
				VectorSubtract (aim, from, v);
				const float len = VectorNormalize (v);
				const float speed = q_max (380.0f, len * 1.6f);
				VectorScale (v, speed, ent->v.velocity);
				ent->v.velocity[2] += 0.5f * 800.0f * len / speed; // cancel the drop over the flight
				c->attached = 0;
				c->air_since = qcvm->time;
				c->best_dist = 1e9f;
				++nav_stats[3];
				ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
				ent->v.angles[0] = ent->v.angles[2] = 0;
				VectorCopy (from, ent->v.origin);
				ent->v.mins[0] = ent->v.mins[1] = -c->half_width;
				ent->v.mins[2] = -c->feet;
				ent->v.maxs[0] = ent->v.maxs[1] = c->half_width;
				ent->v.maxs[2] = c->height - c->feet;
				VectorSubtract (ent->v.maxs, ent->v.mins, ent->v.size);
				SV_LinkEdict (ent, false);
				return 0;
			}
		}
		const float want = sqrtf (DotProduct (to, to));
		VectorMA (to, -DotProduct (to, c->normal), c->normal, to);
		// Straight above or below the enemy the surface offers no direction; keep going the
		// way it was heading, which carries it round the curve of a passage.
		if (sqrtf (DotProduct (to, to)) < want * 0.25f)
		{
			VectorCopy (c->forward, to);
			c->dbg |= 2;
		}
		const qboolean chase = dist > reach && VectorNormalize (to) > 0.01f;
		if (!chase)
		{
			VectorCopy (to, c->forward); // in reach: face them and let QuakeC attack
			to[0] = to[1] = to[2] = 0;
		}
		// keep a body's width from the other crawlers, moving or not
		float push[3] = {0, 0, 0};
		for (int i = 0; i < sv_terrain_num_crawlers; ++i)
		{
			const terrain_crawler_t *o = &sv_terrain_crawlers[i];
			float					 away[3], other[3];
			if (o == c || !o->attached)
				continue;
			VectorMA (o->ent->v.origin, o->height * 0.5f - o->feet, o->normal, other);
			VectorSubtract (body, other, away);
			float		gap = sqrtf (DotProduct (away, away));
			const float room = (c->half_width + o->half_width) * 1.2f;
			if (gap >= room)
				continue;
			if (gap < 1.0f)
			{
				// exactly stacked: split by slot order
				away[0] = o < c ? 1.0f : -1.0f;
				away[1] = o < c ? 0.5f : -0.5f;
				away[2] = 0;
				gap = 1.0f;
			}
			VectorMA (push, (room - gap) / room / gap, away, push);
		}
		VectorMA (push, -DotProduct (push, c->normal), c->normal, push);
		VectorMA (to, 1.5f, push, to);
		const float rate = sqrtf (DotProduct (to, to));
		if (rate > 0.05f)
		{
			float next[3], n[3];
			VectorMA (feet, terrain_crawler_speed.value * c->speed * q_min (rate, 1.0f) / rate * (float)host_frametime, to, next);
			if (!CrawlerProject (t, next, n))
				c->dbg |= 4;
			else if (CrawlerRoom (c, feet, next, n))
			{
				VectorCopy (next, feet);
				for (int a = 0; a < 3; ++a)
					c->normal[a] = c->normal[a] * 0.7f + n[a] * 0.3f;
				VectorNormalize (c->normal);
				if (chase)
					for (int a = 0; a < 3; ++a)
						c->forward[a] = c->forward[a] * 0.8f + to[a] / rate * 0.2f;
			}
		}
	}
	CrawlerPose (c, feet);
	return 1;
}

static qboolean PlaceFindFloor (uint32_t *rng, const float mins[3], const float maxs[3], const float near[3], float min_dist, float max_dist, float out[3]);

static void CrawlerRegister (edict_t *ed, float scale, float health, float speed)
{
	if (sv_terrain_num_crawlers >= MAX_CRAWLERS)
		return;
	terrain_crawler_t *c = &sv_terrain_crawlers[sv_terrain_num_crawlers++];
	memset (c, 0, sizeof (*c));
	c->ent = ed;
	c->normal[2] = 1.0f;
	c->forward[0] = 1.0f;
	c->attached = 1;
	c->scale = scale;
	c->speed = speed > 0 ? speed : 1.0f;
	c->want_health = health;
	c->feet = 24.0f * scale;
	c->half_width = 30.0f * scale;
	c->height = 72.0f * scale;
}

/*
The cave's own enemies: saucers (the progs' scrag, made over) hovering above the floor, yetis (the
progs' shambler) and Santa's robots (the progs' enforcer) on it, well away from the start.
*/
static void EnemiesSpawnAll (uint32_t *rng, const float start[3])
{
	static const char *const spawn[3] = {"monster_wizard", "monster_shambler", "monster_enforcer"};
	int						 made[3] = {0, 0, 0};
	for (int kind = 0; kind < 3; ++kind)
	{
		const int want = q_min (kind == 2 ? SV_Enemies_WantRobots () : kind ? SV_Enemies_WantYetis () : SV_Enemies_WantSaucers (), 8);
		dfunction_t *func = want > 0 ? ED_FindFunction (spawn[kind]) : NULL;
		const float	 mins[3] = {-32, -32, -24}, maxs[3] = {32, 32, 64};
		for (int i = 0; i < want && func; ++i)
		{
			float spot[3];
			if (!PlaceFindFloor (rng, mins, maxs, start, 900.0f, 4096.0f, spot))
				break;
			if (!kind)
				spot[2] += 96.0f; // saucers start in the air
			edict_t *ed = ED_Alloc ();
			ed->v.classname = PR_SetEngineString (func->s_name ? PR_GetString (func->s_name) : "monster");
			VectorCopy (spot, ed->v.origin);
			pr_global_struct->self = EDICT_TO_PROG (ed);
			PR_ExecuteProgram (func - qcvm->functions);
			if (ed->free)
				continue;
			// which of Santa's robots: the seed picks
			const int adopt = kind == 2 ? SV_Enemies_RobotKind ((int)(PlaceRandom (rng) % (uint32_t)SV_Enemies_NumRobots ())) : kind;
			made[kind] += SV_Enemies_Adopt (ed, adopt);
		}
	}
	if (made[0] || made[1] || made[2])
		Con_Printf ("terrain: %d saucers, %d yetis, %d robots\n", made[0], made[1], made[2]);
}

static void CrawlerSpawnAll (uint32_t *rng, const float start[3])
{
	const int want = q_min ((int)terrain_crawlers.value, MAX_CRAWLERS);
	char	  types[512];
	q_strlcpy (types, terrain_crawler_types.string, sizeof (types));
	const char *spec[16];
	int			num_specs = 0;
	for (char *tok = strtok (types, ", "); tok && num_specs < 16; tok = strtok (NULL, ", "))
		spec[num_specs++] = tok;
	for (int i = 0; i < want && num_specs; ++i)
	{
		char  name[64] = "";
		float scale = 1.0f, health = 0.0f, speed = 1.0f;
		int	  spawnflags = 0;
		sscanf (spec[i % num_specs], "%63[^:]:%f:%f:%f:%d", name, &scale, &health, &speed, &spawnflags);
		dfunction_t *func = ED_FindFunction (name);
		if (!func)
		{
			Con_Printf ("terrain: this progs.dat has no %s to crawl\n", name);
			continue;
		}
		scale = q_max (0.2f, q_min (scale, 4.0f));
		// big ones only need a spot a mid-sized box fits: they cling to the surface, they don't stand in a room
		const float hw = q_min (32.0f * scale, 56.0f), up = q_min (64.0f * scale, 112.0f);
		const float mins[3] = {-hw, -hw, -24 * scale}, maxs[3] = {hw, hw, up};
		float		spot[3];
		qboolean	clear = false;
		// not on top of another monster: mods telefrag whatever spawns inside something
		for (int attempt = 0; attempt < 12 && !clear; ++attempt)
		{
			if (!PlaceFindFloor (rng, mins, maxs, start, 1100.0f, 4096.0f, spot))
				break;
			clear = true;
			for (int e = svs.maxclients + 1; clear && e < qcvm->num_edicts; ++e)
			{
				edict_t *other = EDICT_NUM (e);
				vec3_t	 d;
				if (other->free || !((int)other->v.flags & FL_MONSTER))
					continue;
				VectorSubtract (other->v.origin, spot, d);
				clear = sqrtf (DotProduct (d, d)) > 64.0f * scale + 80.0f;
			}
		}
		if (!clear)
			continue;
		edict_t *ed = ED_Alloc ();
		ed->v.classname = PR_SetEngineString (func->s_name ? PR_GetString (func->s_name) : name);
		ed->v.spawnflags = spawnflags;
		if (health > 0)
			ed->v.health = health; // some mods keep a preset health
		VectorCopy (spot, ed->v.origin);
		pr_global_struct->self = EDICT_TO_PROG (ed);
		PR_ExecuteProgram (func - qcvm->functions);
		if (ed->free)
			continue;
		CrawlerRegister (ed, scale, health, speed);
	}
	Con_Printf ("terrain: %d crawlers\n", sv_terrain_num_crawlers);
}

typedef struct
{
	terrain_karst_anchor_t anchor;
	int					   x, y;
	const char			  *classname;
	const char			  *target;
	int					   flags, angle;
} karst_spawn_t;

static const karst_spawn_t karst_roster[] = {
	{KARST_START, 0, 0, "info_player_start", NULL, 0, 0},		{KARST_START, 0, 48, "info_player_coop", NULL, 0, 0},
	{KARST_START, 0, -48, "info_player_coop", NULL, 0, 0},		{KARST_START, -48, 0, "info_player_coop", NULL, 0, 0},
	{KARST_START, 64, 0, "weapon_supershotgun", NULL, 0, 0},	{KARST_START, 120, 42, "item_shells", NULL, 0, 0},
	{KARST_START, 120, -42, "item_shells", NULL, 0, 0},			{KARST_LOWER, 304, 0, "monster_ogre", "karst_lower_target", 0, 180},
	{KARST_LOWER, -10, -124, "monster_knight", NULL, 0, 135},	{KARST_LOWER, 192, -105, "monster_knight", NULL, 0, 200},
	{KARST_LOWER, 340, -96, "monster_army", NULL, 256, 180},	{KARST_LOWER, 140, -30, "item_health", NULL, 0, 0},
	{KARST_LOWER, 328, 125, "item_shells", NULL, 0, 0},			{KARST_UPPER, 336, 48, "monster_hell_knight", "karst_upper_target", 0, 180},
	{KARST_UPPER, 108, -112, "monster_army", NULL, 0, 155},		{KARST_UPPER, 216, 126, "monster_ogre", NULL, 0, 195},
	{KARST_UPPER, 360, -116, "monster_knight", NULL, 256, 180}, {KARST_UPPER, 118, 50, "item_shells", NULL, 0, 0},
	{KARST_UPPER, 272, -77, "item_health", NULL, 0, 0},			{KARST_SUPPLY, 0, 0, "item_armor1", NULL, 0, 0},
	{KARST_SUPPLY, -32, 30, "item_shells", NULL, 0, 0},			{KARST_SUPPLY, 32, 30, "item_health", NULL, 0, 0}};

static const karst_spawn_t karst_campaign_roster[] = {
	{KARST_START, 0, 0, "info_player_start", NULL, 0, 0},
	{KARST_START, 0, 48, "info_player_coop", NULL, 0, 0},
	{KARST_START, 0, -48, "info_player_coop", NULL, 0, 0},
	{KARST_START, -48, 0, "info_player_coop", NULL, 0, 0},
	{KARST_START, 62, -20, "weapon_supershotgun", NULL, 0, 0},
	{KARST_START, 79, 42, "item_shells", NULL, 0, 0},
	{KARST_START, -60, -50, "item_shells", NULL, 0, 0},
	{KARST_APPROACH, -80, 85, "monster_army", NULL, 0, 210},
	{KARST_APPROACH, 87, -97, "monster_dog", NULL, 0, 180},
	{KARST_APPROACH, 100, 100, "monster_knight", NULL, 0, 200},
	{KARST_APPROACH, 181, -46, "monster_army", NULL, 0, 180},
	{KARST_APPROACH, 22, 140, "monster_dog", NULL, 0, 220},
	{KARST_APPROACH, -105, -127, "item_shells", NULL, 0, 0},
	{KARST_APPROACH, 133, -42, "item_health", NULL, 0, 0},
	{KARST_LOWER, -298, 58, "monster_knight", NULL, 0, 180},
	{KARST_LOWER, -69, 167, "monster_army", NULL, 0, 170},
	{KARST_LOWER, 73, 101, "monster_ogre", NULL, 0, 120},
	{KARST_LOWER, 110, -131, "monster_knight", NULL, 0, 170},
	{KARST_LOWER, 210, 98, "monster_dog", NULL, 0, 130},
	{KARST_LOWER, 287, 40, "monster_ogre", "karst_lower_target", 0, 180},
	{KARST_LOWER, 462, -116, "monster_knight", NULL, 0, 180},
	{KARST_LOWER, 390, 23, "monster_knight", NULL, 0, 190},
	{KARST_LOWER, -159, -134, "item_health", NULL, 0, 0},
	{KARST_LOWER, 49, -171, "item_shells", NULL, 0, 0},
	{KARST_LOWER, 269, 85, "weapon_nailgun", NULL, 0, 0},
	{KARST_LOWER, 352, 118, "item_spikes", NULL, 0, 0},
	{KARST_UPPER, -226, 10, "monster_knight", NULL, 0, 180},
	{KARST_UPPER, -233, -119, "monster_army", NULL, 0, 190},
	{KARST_UPPER, -17, 11, "monster_knight", NULL, 0, 170},
	{KARST_UPPER, 70, 68, "monster_wizard", NULL, 0, 170},
	{KARST_UPPER, 184, -31, "monster_ogre", NULL, 0, 160},
	{KARST_UPPER, 213, -130, "monster_knight", NULL, 0, 240},
	{KARST_UPPER, 278, -47, "monster_hell_knight", "karst_upper_target", 0, 180},
	{KARST_UPPER, 456, -17, "monster_knight", NULL, 0, 180},
	{KARST_UPPER, -218, -163, "item_health", NULL, 0, 0},
	{KARST_UPPER, 13, -145, "item_shells", NULL, 0, 0},
	{KARST_UPPER, 390, -72, "item_spikes", NULL, 0, 0},
	{KARST_RIM, 93, 5, "monster_army", NULL, 0, 270},
	{KARST_RIM, -86, 0, "item_armor1", NULL, 0, 0},
	{KARST_RIM, 158, -29, "item_shells", NULL, 0, 0},
	{KARST_SUPPLY, 0, 0, "item_armor2", NULL, 0, 0},
	{KARST_SUPPLY, -46, 49, "item_health", NULL, 0, 0},
	{KARST_SUPPLY, 35, 40, "item_shells", NULL, 0, 0},
	{KARST_SUPPLY, -60, -44, "item_spikes", NULL, 0, 0},
	{KARST_SUPPLY, 84, 6, "weapon_grenadelauncher", NULL, 0, 0},
	{KARST_SUPPLY, -85, 13, "item_rockets", NULL, 0, 0},
	{KARST_JUNCTION, -107, -98, "monster_knight", NULL, 0, 190},
	{KARST_JUNCTION, 118, -175, "monster_ogre", NULL, 0, 180},
	{KARST_JUNCTION, -63, 73, "monster_knight", NULL, 0, 150},
	{KARST_JUNCTION, 68, 148, "monster_wizard", NULL, 0, 150},
	{KARST_JUNCTION, 183, -93, "monster_army", NULL, 0, 180},
	{KARST_JUNCTION, 266, 37, "monster_knight", NULL, 0, 180},
	{KARST_JUNCTION, 131, -5, "monster_dog", NULL, 0, 180},
	{KARST_JUNCTION, -75, 124, "item_health", NULL, 0, 0},
	{KARST_JUNCTION, 172, -12, "item_shells", NULL, 0, 0},
	{KARST_JUNCTION, 12, 179, "item_rockets", NULL, 0, 0},
	{KARST_EXIT, 80, 34, "monster_knight", NULL, 0, 225},
	{KARST_EXIT, 67, -70, "monster_army", NULL, 0, 200},
	{KARST_EXIT, -8, 90, "monster_knight", NULL, 0, 260},
	{KARST_EXIT, -20, -99, "item_shells", NULL, 0, 0},
	{KARST_EXIT, 83, -26, "item_health", NULL, 0, 0}
};

// Seed-independent encounter slots are rotated with the authored geometry.
static const karst_spawn_t karst_slices_roster[] = {
	{KARST_START, 0, 0, "info_player_start", NULL, 0, 0},
	{KARST_START, -48, 0, "info_player_coop", NULL, 0, 0},
	{KARST_START, 0, 48, "info_player_coop", NULL, 0, 0},
	{KARST_START, 0, -48, "info_player_coop", NULL, 0, 0},
	{KARST_START, 69, 10, "weapon_supershotgun", NULL, 0, 0},
	{KARST_START, -41, 66, "item_shells", NULL, 0, 0},
	{KARST_START, 93, -51, "item_shells", NULL, 0, 0},
	{KARST_APPROACH, 45, -62, "monster_army", NULL, 1, 180},
	{KARST_APPROACH, -42, -66, "monster_dog", NULL, 0, 70},
	{KARST_APPROACH, 67, 52, "monster_knight", NULL, 1, 170},
	{KARST_APPROACH, -42, 60, "monster_army", NULL, 1, 90},
	{KARST_APPROACH, 77, 2, "item_shells", NULL, 0, 0},
	{KARST_APPROACH, -64, 13, "item_health", NULL, 0, 0},
	{KARST_LOWER, 38, -360, "monster_dog", NULL, 0, 280},
	{KARST_LOWER, 44, -208, "monster_army", NULL, 1, 270},
	{KARST_LOWER, 8, -64, "monster_knight", NULL, 1, 270},
	{KARST_LOWER, 66, 90, "monster_army", NULL, 1, 270},
	{KARST_LOWER, -3, 262, "monster_ogre", NULL, 1, 270},
	{KARST_LOWER, -80, 485, "monster_ogre", "karst_lower_target", 1, 270},
	{KARST_LOWER, 110, -384, "monster_knight", NULL, 1, 180},
	{KARST_LOWER, 336, -3, "monster_army", NULL, 1, 200},
	{KARST_LOWER, 360, 117, "monster_knight", NULL, 1, 180},
	{KARST_LOWER, 351, 377, "monster_dog", NULL, 0, 180},
	{KARST_LOWER, -28, -126, "item_health", NULL, 0, 0},
	{KARST_LOWER, -88, 401, "weapon_nailgun", NULL, 0, 0},
	{KARST_LOWER, 362, 275, "item_spikes", NULL, 0, 0},
	{KARST_LOWER, 68, -246, "item_shells", NULL, 0, 0},
	{KARST_UPPER, -201, -268, "monster_knight", NULL, 1, 270},
	{KARST_UPPER, 22, -216, "monster_dog", NULL, 0, 270},
	{KARST_UPPER, 211, -193, "monster_army", NULL, 1, 270},
	{KARST_UPPER, -228, -45, "monster_knight", NULL, 1, 270},
	{KARST_UPPER, -10, 13, "monster_ogre", NULL, 1, 240},
	{KARST_UPPER, 170, -59, "monster_knight", NULL, 1, 230},
	{KARST_UPPER, -123, 190, "monster_army", NULL, 1, 270},
	{KARST_UPPER, 60, 302, "monster_knight", NULL, 1, 250},
	{KARST_UPPER, -131, -184, "item_shells", NULL, 0, 0},
	{KARST_UPPER, 81, 110, "item_health", NULL, 0, 0},
	{KARST_UPPER, -118, 136, "item_spikes", NULL, 0, 0},
	{KARST_RIM, -103, 12, "monster_army", NULL, 1, 270},
	{KARST_RIM, -7, 0, "monster_hell_knight", "karst_upper_target", 1, 240},
	{KARST_RIM, 56, 166, "monster_ogre", NULL, 1, 200},
	{KARST_RIM, 28, -246, "monster_army", NULL, 1, 240},
	{KARST_RIM, -174, -125, "monster_knight", NULL, 1, 240},
	{KARST_RIM, -126, 194, "item_armor1", NULL, 0, 0},
	{KARST_RIM, 30, 100, "item_shells", NULL, 0, 0},
	{KARST_JUNCTION, -240, 20, "monster_army", NULL, 1, 180},
	{KARST_JUNCTION, -115, -6, "monster_dog", NULL, 0, 160},
	{KARST_JUNCTION, 13, 48, "monster_knight", NULL, 1, 210},
	{KARST_JUNCTION, 144, 10, "monster_army", NULL, 1, 140},
	{KARST_JUNCTION, 258, -4, "monster_knight", NULL, 1, 180},
	{KARST_JUNCTION, 381, 15, "monster_ogre", NULL, 1, 180},
	{KARST_JUNCTION, -339, 12, "monster_army", NULL, 1, 230},
	{KARST_JUNCTION, 234, 594, "monster_ogre", NULL, 1, 70},
	{KARST_JUNCTION, 194, 658, "monster_army", NULL, 1, 70},
	{KARST_JUNCTION, 329, 552, "monster_knight", NULL, 1, 90},
	{KARST_JUNCTION, -163, 42, "item_spikes", NULL, 0, 0},
	{KARST_JUNCTION, 167, -80, "item_health", NULL, 0, 0},
	{KARST_JUNCTION, 198, 560, "item_rockets", NULL, 0, 0},
	{KARST_SUPPLY, -38, -50, "item_health", NULL, 0, 0},
	{KARST_SUPPLY, 0, 43, "item_armor2", NULL, 0, 0},
	{KARST_SUPPLY, 60, 42, "weapon_grenadelauncher", NULL, 0, 0},
	{KARST_SUPPLY, 90, -35, "item_rockets", NULL, 0, 0},
	{KARST_SUPPLY, -62, 16, "item_shells", NULL, 0, 0},
	{KARST_SUPPLY, 6, -72, "item_spikes", NULL, 0, 0},
	{KARST_EXIT, 157, 85, "monster_army", NULL, 1, 40},
	{KARST_EXIT, 57, -64, "monster_knight", NULL, 1, 10},
	{KARST_EXIT, -86, -22, "monster_dog", NULL, 0, 0},
	{KARST_EXIT, -180, -122, "monster_knight", NULL, 1, 40},
	{KARST_EXIT, 90, -107, "item_health", NULL, 0, 0},
	{KARST_EXIT, 18, 85, "item_shells", NULL, 0, 0},
};

// The generated Works has different usable floor from the sliced gallery.
static void KarstReliefSpawnOffset (int x, int y, int offset[3])
{
	const int relocated[][5] = {
		{44,-208,-463,-957,-256}, {8,-64,-635,-854,-256}, {66,90,-317,-575,-256},
		{336,-3,-182,-780,-192}, {360,117,-149,-660,-192}, {68,-246,-291,-1052,-248},
	};
	for (size_t i = 0; i < sizeof (relocated) / sizeof (*relocated); ++i)
		if (x == relocated[i][0] && y == relocated[i][1])
		{
			memcpy (offset, relocated[i] + 2, sizeof (int) * 3);
			break;
		}
}

// Recipe 7 lays out its own rooms; recipes 5 and 6 share one layout.
static void KarstLayout (terrain_karst_layout_t *layout)
{
	if (sv_karst_version == TERRAIN_KARST_GLACIER_VERSION)
		Terrain_KarstGlacierLayout (terrain_active, sv_karst_features, layout);
	else
		Terrain_KarstFullLayout (terrain_active, sv_karst_features, layout);
}

static void KarstSpawnPoint (terrain_karst_anchor_t anchor, int x, int y, const int anchors[KARST_CAMPAIGN_ANCHORS][3], int point[3])
{
	if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
	{
		terrain_karst_layout_t layout;
		KarstLayout (&layout);
		Terrain_KarstSlicesPoint (terrain_active, layout.point[anchor], point);
	}
	else if (sv_karst_version >= TERRAIN_KARST_SLICES_VERSION)
	{
		int offset[3];
		Terrain_KarstSlicesAnchor (anchor, offset);
		offset[0] += x;
		offset[1] += y;
		if (sv_karst_version == TERRAIN_KARST_RELIEF_VERSION && anchor == KARST_LOWER)
			KarstReliefSpawnOffset (x, y, offset);
		Terrain_KarstSlicesPoint (terrain_active, offset, point);
	}
	else
	{
		point[0] = anchors[anchor][0] + x;
		point[1] = anchors[anchor][1] + y;
		point[2] = anchors[anchor][2];
	}
}

static qboolean KarstFloor (const int point[3], qboolean actor, vec3_t out)
{
	// Terrain coordinates are local to the terrain lattice. Trace the collision
	// used by the game, allowing for the slightly sloped approach floors.
	const terrain_t *t = terrain_active;
	const vec3_t	 mins = {actor ? -32 : -16, actor ? -32 : -16, -24};
	const vec3_t	 maxs = {actor ? 32 : 16, actor ? 32 : 16, 64};
	vec3_t			 from = {t->origin[0] + point[0], t->origin[1] + point[1], t->origin[2] + point[2] + 58};
	vec3_t			 end = {from[0], from[1], from[2] - 96};
	terrain_hit_t	 hit;
	if (!Terrain_TraceBox (t, from, mins, maxs, end, &hit) || hit.startsolid || hit.normal[2] < 0.75f)
		return false;
	VectorCopy (from, out);
	out[2] -= 96 * hit.fraction - 2;
	return !Terrain_BoxOverlaps (t, out, mins, maxs);
}

static qboolean KarstNearbyFloor (const int preferred[3], qboolean actor, const vec3_t *occupied, size_t count, vec3_t out)
{
	// Rough variants can take away a preferred foothold. Try nearby ground
	// on the same level and leave space around already placed actors.
	for (int radius = 16; radius <= (actor ? 64 : 96); radius += 16)
		for (int y = -radius; y <= radius; y += 16)
			for (int x = -radius; x <= radius; x += 16)
			{
				if (abs (x) != radius && abs (y) != radius)
					continue;
				const int point[] = {preferred[0] + x, preferred[1] + y, preferred[2]};
				if (!KarstFloor (point, actor, out))
					continue;
				size_t i = 0;
				while (i < count)
				{
					vec3_t delta;
					VectorSubtract (out, occupied[i], delta);
					const float gap = actor ? 58 : 30;
					if (fabsf (delta[0]) < gap && fabsf (delta[1]) < gap && fabsf (delta[2]) < 72)
						break;
					++i;
				}
				if (i == count)
					return true;
			}
	return false;
}

static qboolean KarstAppendEntity (char *lump, size_t size, const char *classname, const vec3_t spot, int yaw, int flags, const char *target)
{
	char text[256];
	q_snprintf (text, sizeof (text), "{\"classname\" \"%s\" \"origin\" \"%.2f %.2f %.2f\" \"angle\" \"%d\" \"spawnflags\" \"%d\" \"targetname\" \"%s\"}\n",
		classname, spot[0], spot[1], spot[2], yaw, flags, target ? target : "");
	return q_strlcat (lump, text, size) < size;
}

static qboolean KarstFullGround (const int center[3], int dx, int dy, qboolean actor, vec3_t out)
{
	const int local[] = {center[0] + dx, center[1] + dy, center[2]};
	int point[3];
	Terrain_KarstSlicesPoint (terrain_active, local, point);
	return KarstFloor (point, actor, out);
}

static qboolean KarstFullEncounterSpot (const int center[3], vec3_t occupied[], int count, unsigned salt, vec3_t out)
{
	int best = -1;
	for (int y = -288; y <= 288; y += 48)
		for (int x = -288; x <= 288; x += 48)
		{
			if (x * x + y * y > 300 * 300)
				continue;
			vec3_t spot;
			if (!KarstFullGround (center, x, y, true, spot))
				continue;
			int spacing = 320 * 320;
			for (int i = 0; i < count; ++i)
			{
				vec3_t d;
				VectorSubtract (spot, occupied[i], d);
				spacing = q_min (spacing, (int)DotProduct (d, d));
			}
			if (spacing < 72 * 72)
				continue;
			const unsigned tie = ((unsigned)(x + 320) * 2654435761u ^ (unsigned)(y + 320) * 40503u ^ salt);
			const int score = spacing + (int)((tie ^ (tie >> 13)) & 2047);
			if (score > best)
			{
				VectorCopy (spot, out);
				best = score;
			}
		}
	return best >= 0;
}

typedef struct
{
	vec3_t origin;
	qboolean ground_route;
	unsigned tie;
} karst_vault_spot_t;

#define KARST_VAULT_SPOTS 1024

static int KarstVaultSpawnSites (const int center[3], const vec3_t start, const terrain_nav_t *nav, int cls, const uint16_t *dist,
	karst_vault_spot_t sites[KARST_VAULT_SPOTS])
{
	static const int heights[] = {-20, 0, 72, 128, 176, 216};
	int count = 0;
	for (int y = -384; y <= 384; y += 48)
		for (int x = -384; x <= 384; x += 48)
		{
			if (x * x + y * y > 384 * 384)
				continue;
			float last_z = -65536.0f;
			for (size_t k = 0; k < sizeof (heights) / sizeof (*heights); ++k)
			{
				const int local[] = {center[0], center[1], center[2] + heights[k]};
				vec3_t spot;
				if (!KarstFullGround (local, x, y, true, spot) || fabsf (spot[2] - last_z) < 32.0f)
					continue;
				last_z = spot[2];
				const float dx = spot[0] - start[0], dy = spot[1] - start[1];
				if (dx * dx + dy * dy < 640.0f * 640.0f)
					continue;
				const vec3_t feet = {spot[0], spot[1], spot[2] - 16.0f};
				const int cell = Terrain_NavFindStand (nav, cls, feet, 1, 2);
				karst_vault_spot_t *site = &sites[count++];
				VectorCopy (spot, site->origin);
				site->ground_route = cell >= 0 && dist[cell] != TERRAIN_NAV_FAR;
				site->tie = (unsigned)(x + 400) * 2654435761u ^ (unsigned)(y + 400) * 40503u ^ (unsigned)k * 65599u;
				if (count == KARST_VAULT_SPOTS)
					return count;
			}
		}
	return count;
}

static qboolean KarstVaultEncounterSpot (const karst_vault_spot_t *sites, int site_count, vec3_t occupied[], int occupied_count,
	unsigned salt, qboolean crawler, vec3_t out)
{
	int best = -1;
	for (int i = 0; i < site_count; ++i)
	{
		const karst_vault_spot_t *site = &sites[i];
		if (!crawler && !site->ground_route)
			continue;
		int spacing = 320 * 320;
		for (int j = 0; j < occupied_count; ++j)
		{
			vec3_t d;
			VectorSubtract (site->origin, occupied[j], d);
			spacing = q_min (spacing, (int)DotProduct (d, d));
		}
		if (spacing < 72 * 72)
			continue;
		const unsigned tie = site->tie ^ salt;
		const int score = spacing + (int)((tie ^ (tie >> 13)) & 2047);
		if (score > best)
		{
			VectorCopy (site->origin, out);
			best = score;
		}
	}
	return best >= 0;
}

static qboolean KarstVaultPickups (const int center[3], int dx, int dy, vec3_t out)
{
	static const int heights[] = {-20, 0, 72, 128, 176};
	for (size_t i = 0; i < sizeof (heights) / sizeof (*heights); ++i)
	{
		const int local[] = {center[0], center[1], center[2] + heights[i]};
		if (KarstFullGround (local, dx, dy, false, out))
			return true;
	}
	return false;
}

static qboolean KarstFullEntities (char *lump, size_t size)
{
	terrain_karst_layout_t layout;
	KarstLayout (&layout);
	const int turn = (int)((terrain_active->seed - 1u) & 3) * 90;
	static const struct { int where, x, y; const char *name; } supplies[] = {
		{KARST_START,0,0,"info_player_start"}, {KARST_START,-48,0,"info_player_coop"},
		{KARST_START,0,48,"info_player_coop"}, {KARST_START,0,-48,"info_player_coop"},
		{KARST_START,50,0,"weapon_supershotgun"}, {KARST_START,60,-55,"item_shells"},
		{KARST_APPROACH,0,0,"item_health"}, {KARST_APPROACH,-50,20,"item_shells"},
		{KARST_SUPPLY,0,0,"weapon_grenadelauncher"}, {KARST_SUPPLY,60,0,"item_rockets"},
		{KARST_SUPPLY,-60,0,"item_armor2"}, {KARST_SUPPLY,0,60,"item_health"},
		{KARST_UPPER,0,0,"weapon_nailgun"}, {KARST_UPPER,60,0,"item_spikes"},
		{KARST_UPPER,-60,0,"item_health"}, {KARST_UPPER,0,60,"item_shells"},
		{KARST_LOWER,0,0,"item_armor1"}, {KARST_LOWER,60,0,"item_shells"},
		{KARST_LOWER,-60,0,"item_health"}, {KARST_LOWER,0,60,"item_shells"},
		{KARST_JUNCTION,0,0,"item_health"}, {KARST_JUNCTION,60,0,"item_shells"},
		{KARST_JUNCTION,-60,0,"item_spikes"}, {KARST_JUNCTION,0,60,"item_health"},
	};
	for (size_t i = 0; i < sizeof (supplies) / sizeof (*supplies); ++i)
	{
		const int *center = layout.point[supplies[i].where];
		vec3_t spot = {0};
		const qboolean found = sv_karst_version >= TERRAIN_KARST_VAULT_VERSION ?
			KarstVaultPickups (center, supplies[i].x, supplies[i].y, spot) :
			KarstFullGround (center, supplies[i].x, supplies[i].y, false, spot);
		if (!found)
		{
			int point[3], local[] = {center[0] + supplies[i].x, center[1] + supplies[i].y, center[2]};
			Terrain_KarstSlicesPoint (terrain_active, local, point);
			if (!KarstNearbyFloor (point, false, NULL, 0, spot))
				return false;
		}
		if (!KarstAppendEntity (lump, size, supplies[i].name, spot, turn, 0, NULL))
			return false;
	}
	static const char *regular[] = {"monster_knight", "monster_army", "monster_dog", "monster_ogre", "monster_army", "monster_knight"};
	static const int galleries[] = {KARST_LOWER, KARST_UPPER, KARST_JUNCTION};
	karst_vault_spot_t sites[3][KARST_VAULT_SPOTS];
	int site_counts[3] = {0};
	if (sv_karst_version >= TERRAIN_KARST_VAULT_VERSION)
	{
		// The glacier only promises routes a player-sized body can walk (its own generator check), so
		// its encounters are placed on those; recipe 6 keeps routes a shambler fits through.
		const int route_cls = sv_karst_version == TERRAIN_KARST_GLACIER_VERSION ? 0 : 1;
		terrain_nav_t nav;
		Terrain_NavInit (&nav, terrain_active);
		Terrain_NavRefreshAll (&nav, terrain_active);
		uint16_t *dist = (uint16_t *)malloc ((size_t)nav.count * sizeof (*dist));
		int p[3], entry[3];
		Terrain_KarstSlicesPoint (terrain_active, layout.point[KARST_APPROACH], p);
		Terrain_KarstSlicesPoint (terrain_active, layout.point[KARST_START], entry);
		const vec3_t hub = {terrain_active->origin[0] + p[0], terrain_active->origin[1] + p[1], terrain_active->origin[2] + p[2] + 8};
		const vec3_t start = {terrain_active->origin[0] + entry[0], terrain_active->origin[1] + entry[1], terrain_active->origin[2] + entry[2]};
		const int hub_cell = Terrain_NavFindStand (&nav, route_cls, hub, 1, 1);
		if (!dist || hub_cell < 0)
		{
			free (dist);
			Terrain_NavFree (&nav);
			return false;
		}
		Terrain_NavFlood (&nav, route_cls, &hub_cell, 1, dist);
		for (int room = 0; room < 3; ++room)
			site_counts[room] = KarstVaultSpawnSites (layout.point[galleries[room]], start, &nav, route_cls, dist, sites[room]);
		free (dist);
		Terrain_NavFree (&nav);
	}
	vec3_t occupied[41];
	int ordinary = 0, emitted = 0;
	const int fiends = isfinite (karst_fiends.value) ? (int)CLAMP (0.0f, karst_fiends.value, 24.0f) : 12;
	for (int i = 0; i < 41; ++i)
	{
		const int room = i % 3;
		const int *center = layout.point[galleries[room]];
		const unsigned salt = terrain_active->seed * 1812433253u + (unsigned)i * 2246822519u;
		const char *target = i == 0 ? "karst_lower_target" : i == 1 ? "karst_upper_target" : NULL;
		const char *kind = i == 0 ? "monster_ogre" : i == 1 ? "monster_hell_knight" : regular[(salt >> 16) % (sizeof (regular) / sizeof (*regular))];
		const qboolean crawler = !target && (ordinary + 1) * fiends / 39 != ordinary * fiends / 39;
		if (crawler)
			kind = "monster_demon1";
		if (!target)
			++ordinary;
		vec3_t spot = {0};
		qboolean found = false;
		if (sv_karst_version >= TERRAIN_KARST_VAULT_VERSION)
		{
			// Keep the marked targets in their own galleries. An ordinary
			// enemy can join another encounter if its gallery has no room.
			for (int attempt = 0; attempt < (target ? 1 : 3) && !found; ++attempt)
			{
				const int gallery = (room + attempt) % 3;
				found = KarstVaultEncounterSpot (sites[gallery], site_counts[gallery], occupied, emitted, salt, crawler, spot);
			}
		}
		else
			found = KarstFullEncounterSpot (center, occupied, emitted, salt, spot);
		if (!found)
			return false;
		if (!KarstAppendEntity (lump, size, kind, spot, ((int)(salt % 4) * 90 + turn) % 360, 1, target))
			return false;
		VectorCopy (spot, occupied[emitted]);
		++emitted;
	}
	Con_Printf ("Karst galleries: graph %d, feature mask %u, %d monsters (%d crawling fiends)\n", layout.graph, sv_karst_features, emitted, fiends);
	return true;
}

const char *SV_Terrain_MapEntities (const char *original)
{
	if (!sv_karst_version)
		return original;

	static char lump[16384];
	q_strlcpy (lump, "{\"classname\" \"worldspawn\" \"message\" \"Under the Workshop: Karst Survey\"}\n", sizeof (lump));
	if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
	{
		if (!KarstFullEntities (lump, sizeof (lump)))
			Host_Error ("Karst galleries: failed to fit the encounter roster");
		return lump;
	}
	const karst_spawn_t *roster = karst_roster;
	size_t count = sizeof (karst_roster) / sizeof (*karst_roster);
	int anchors[KARST_CAMPAIGN_ANCHORS][3];
	if (sv_karst_version >= TERRAIN_KARST_SLICES_VERSION)
	{
		roster = karst_slices_roster;
		count = sizeof (karst_slices_roster) / sizeof (*karst_slices_roster);
	}
	else if (sv_karst_version == TERRAIN_KARST_CAMPAIGN_VERSION)
	{
		roster = karst_campaign_roster;
		count = sizeof (karst_campaign_roster) / sizeof (*karst_campaign_roster);
		Terrain_KarstCampaignAnchors (terrain_active, anchors);
	}
	else
		Terrain_KarstAnchors (terrain_active, anchors);
	vec3_t occupied[sizeof (karst_slices_roster) / sizeof (*karst_slices_roster)];
	size_t occupied_count = 0;
	for (size_t i = 0; i < count; ++i)
	{
		const karst_spawn_t *entry = &roster[i];
		const qboolean actor = !strncmp (entry->classname, "monster_", 8);
		int point[3];
		vec3_t spot;
		int angle = entry->angle;
		if (sv_karst_version >= TERRAIN_KARST_SLICES_VERSION)
			angle = (angle + 90 * ((terrain_active->seed - 1u) & 3)) % 360;
		KarstSpawnPoint (entry->anchor, entry->x, entry->y, anchors, point);
		if (!KarstFloor (point, actor, spot) &&
			(sv_karst_version != TERRAIN_KARST_RELIEF_VERSION || entry->anchor != KARST_LOWER ||
			 !KarstNearbyFloor (point, actor, occupied, occupied_count, spot)))
		{
			Host_Error ("Karst placement failed: %s at anchor %d offset %d %d", entry->classname, entry->anchor, entry->x, entry->y);
			return original;
		}
		if (actor && occupied_count < sizeof (occupied) / sizeof (*occupied))
		{
			VectorCopy (spot, occupied[occupied_count]);
			++occupied_count;
		}
		char text[256];
		q_snprintf (
			text, sizeof (text), "{\"classname\" \"%s\" \"origin\" \"%.2f %.2f %.2f\" \"angle\" \"%d\" \"spawnflags\" \"%d\" \"targetname\" \"%s\"}\n",
			entry->classname, spot[0], spot[1], spot[2], angle, entry->flags, entry->target ? entry->target : "");
		if (q_strlcat (lump, text, sizeof (lump)) >= sizeof (lump))
		{
			Host_Error ("Karst entity list overflow");
			return original;
		}
	}
	return lump;
}

static void KarstActivate (void)
{
	for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ed = EDICT_NUM (i);
		if (!ed->free && sv_karst_version >= TERRAIN_KARST_FULL_VERSION &&
			!strcmp (PR_GetString (ed->v.classname), "monster_demon1"))
			CrawlerRegister (ed, 1.0f, CLAMP (1.0f, karst_fiend_health.value, 300.0f), CLAMP (0.1f, karst_fiend_speed.value, 2.0f));
		if (ed->free || !ed->v.targetname)
			continue;
		const char *name = PR_GetString (ed->v.targetname);
		for (int target = 0; target < 2; ++target)
			if (!strcmp (name, target ? "karst_upper_target" : "karst_lower_target"))
			{
				karst_targets[target] = i;
				ed->v.effects = (int)ed->v.effects | EF_BRIGHTFIELD | EF_DIMLIGHT;
			}
	}
	if (!karst_targets[0] || !karst_targets[1])
		Host_Error ("Karst Survey requires the stock ogre and death knight");

	int anchors[KARST_CAMPAIGN_ANCHORS][3];
	if (sv_karst_version == TERRAIN_KARST_CAMPAIGN_VERSION)
		Terrain_KarstCampaignAnchors (terrain_active, anchors);
	else if (sv_karst_version == TERRAIN_KARST_VERSION)
		Terrain_KarstAnchors (terrain_active, anchors);
	vec3_t spot;
	int point[3];
	KarstSpawnPoint (KARST_EXIT, 0, 0, anchors, point);
	if (!KarstFloor (point, false, spot))
		Host_Error ("Karst extraction has no floor");
	const char *model = "progs/suit.mdl";
	SV_Precache_Model (model);
	edict_t *beacon = ED_Alloc ();
	beacon->v.classname = PR_SetEngineString ("karst_extraction");
	beacon->v.model = PR_SetEngineString (model);
	beacon->v.modelindex = SV_ModelIndex (model);
	beacon->v.effects = EF_DIMLIGHT;
	spot[2] += 20;
	VectorCopy (spot, beacon->v.origin);
	SV_LinkEdict (beacon, false);
	karst_beacon = NUM_FOR_EDICT (beacon);
	Con_Printf (
		"Karst Survey: targets %d and %d, extraction %d at %.0f %.0f %.0f\n", karst_targets[0], karst_targets[1], karst_beacon, spot[0], spot[1], spot[2]);
}

int SV_Terrain_KarstComplete (void)
{
	return sv_karst_version && karst_finished;
}

static void KarstPlayerFrame (edict_t *player, int clientNumber)
{
	if (!karst_beacon || karst_finished || !svs.clients[clientNumber - 1].spawned)
		return;
	if (!karst_started)
		karst_started = qcvm->time;
	for (int i = 0; i < 2; ++i)
	{
		edict_t *target = EDICT_NUM (karst_targets[i]);
		if (!target->free && target->v.health <= 0)
		{
			karst_dead |= 1u << i;
			target->v.effects = (int)target->v.effects & ~(EF_BRIGHTFIELD | EF_DIMLIGHT);
		}
	}

	edict_t *beacon = EDICT_NUM (karst_beacon);
	vec3_t	 delta;
	VectorSubtract (player->v.origin, beacon->v.origin, delta);
	terrain_hit_t  sight;
	const qboolean near =
		DotProduct (delta, delta) < 72 * 72 && !Terrain_TraceBox (terrain_active, player->v.origin, vec3_origin, vec3_origin, beacon->v.origin, &sight);
	if (karst_dead == 3)
	{
		beacon->v.effects = EF_BRIGHTFIELD;
		if (near && !karst_finished)
		{
			karst_result_seconds = (int)CLAMP (0.0, qcvm->time - karst_started, 86400.0);
			karst_result_total = (int)pr_global_struct->total_monsters;
			karst_result_kills = (int)pr_global_struct->killed_monsters;
			karst_finished = KARST_COMPLETE;
			if (sv_karst_version == TERRAIN_KARST_GLACIER_VERSION && SV_Giant_FinaleAvailable ())
			{
				karst_finished = KARST_ENTERING_FINALE;
				Con_Printf ("Glacier extraction opens the Titan arena\n");
				Cbuf_AddText ("changelevel giant_glacier\n");
				return;
			}
			Con_Printf ("Karst Survey complete in %d:%02d, %d/%d enemies defeated\n",
				karst_result_seconds / 60, karst_result_seconds % 60, karst_result_kills, karst_result_total);
			return;
		}
	}
	const int state = 1 + (int)karst_dead + 4 * !!near;
	int		 *reported = &karst_reported[clientNumber - 1];
	if (*reported == state)
		return;
	client_t   *client = &svs.clients[clientNumber - 1];
	const char *message;
	if (karst_dead == 3 && sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
		message = "Both targets defeated\nFind the beacon beyond the third gallery.";
	else if (karst_dead == 3)
		message = sv_karst_version >= TERRAIN_KARST_SLICES_VERSION ?
			"Both targets defeated\nFollow the ring gallery to extraction." :
			sv_karst_version == TERRAIN_KARST_CAMPAIGN_VERSION ?
			"Both targets defeated\nFind the extraction beacon beyond the east junction." :
			"Both targets defeated\nReach the beacon beyond the lower gallery.";
	else if (near)
		message = "Extraction locked\nDefeat the two glowing targets first.";
	else if (karst_dead)
		message = karst_dead == 1 ? "Lower target defeated\nFind the glowing death knight in the upper gallery."
								  : "Upper target defeated\nFind the glowing ogre in the lower gallery.";
	else if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
		message = "Karst Survey\nTake the shotgun and follow the tunnel.\nDefeat both glowing targets, then reach extraction.";
	else
		message = sv_karst_version >= TERRAIN_KARST_CAMPAIGN_VERSION ?
			"Karst Survey\nDefeat both glowing targets, then reach extraction.\nTake the shotgun. The route splits after the first cavern." :
			"Karst Survey\nDefeat both glowing targets, then reach extraction.\nTake the shotgun. Left climbs, right descends.";
	if (client->message.cursize + strlen (message) + 2 <= client->message.maxsize)
	{
		MSG_WriteByte (&client->message, svc_centerprint);
		MSG_WriteString (&client->message, message);
		*reported = state;
	}
}

/*
Called right after the map's entities spawn and before any of them think. A drg* map lists its
monsters and items at arbitrary spots; this moves them onto the generated cave floor: the player
start under the centre, items near it, monsters further out. The choice depends only on the seed.
*/
void SV_Terrain_PlaceEntities (void)
{
	if (!terrain_active || strncmp (sv.name, "drg", 3))
		return;
	const terrain_t *t = terrain_active;
	SV_Precache_Model (FLARE_MODEL); // while the map loads, so every client has it
	if (COM_FileExists (WORKSHOP_FLARE_MODEL, NULL))
		SV_Precache_Model (WORKSHOP_FLARE_MODEL);
	SV_Workshop_Precache ();
	SV_Enemies_Precache ();
	SV_Ruins_Precache ();
	SV_Festive_Precache ();
	if (sv_terrain_arena_floor != INT_MIN)
	{
		WalkNavUpdate ();
		Con_Printf ("terrain: arena, flat floor at height 0\n");
		return;
	}
	if (sv_karst_version)
	{
		KarstActivate ();
		if (SV_Ruins_Place (NULL))
			WalkReset (); // the walking grid closes the buildings' cells when it is next built
		WalkNavUpdate ();
		return;
	}
	uint32_t		 rng = t->seed * 747796405u + 2891336453u;
	if (!rng)
		rng = 1;
	float		start[3];
	const float player_mins[3] = {-16, -16, -24}, player_maxs[3] = {16, 16, 32};
	for (int a = 0; a < 3; ++a)
		start[a] = (float)t->origin[a] + (float)(t->size[a] * TERRAIN_CHUNK_UNITS) * 0.5f;
	terrain_hit_t hit;
	float		  below[3] = {start[0], start[1], start[2] - 768.0f};
	if (Terrain_TraceBox (t, start, player_mins, player_maxs, below, &hit) && !hit.startsolid)
		start[2] -= 768.0f * hit.fraction - 1.0f;

	int monsters = 0, items = 0, failed = 0;
	for (int i = 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ed = EDICT_NUM (i);
		if (ed->free)
			continue;
		const char *name = PR_GetString (ed->v.classname);
		float		spot[3];
		if (!strncmp (name, "info_player_", 12))
		{
			VectorCopy (start, spot); // the start entity's origin is the player's origin
		}
		else if (!strncmp (name, "monster_", 8) || !strncmp (name, "item_", 5) || !strncmp (name, "weapon_", 7))
		{
			const qboolean monster = name[0] == 'm';
			float		   mins[3], maxs[3];
			VectorCopy (ed->v.mins, mins);
			VectorCopy (ed->v.maxs, maxs);
			if (maxs[0] - mins[0] < 8.0f || maxs[2] - mins[2] < 8.0f)
			{
				mins[0] = mins[1] = -16.0f;
				maxs[0] = maxs[1] = 16.0f;
				mins[2] = 0.0f;
				maxs[2] = 56.0f;
			}
			if (!PlaceFindFloor (&rng, mins, maxs, start, monster ? 450.0f : 60.0f, monster ? 4096.0f : 320.0f, spot))
			{
				++failed;
				continue;
			}
			if (monster)
				++monsters;
			else
				++items;
		}
		else
			continue;
		VectorCopy (spot, ed->v.origin);
		VectorCopy (spot, ed->v.oldorigin);
		SV_LinkEdict (ed, false);
	}
	Con_Printf ("terrain: placed %d monsters and %d items on the cave floor (%d found no spot)\n", monsters, items, failed);
	if (SV_Ruins_Place (start))
		WalkReset ();
	WalkNavUpdate (); // while the map loads rather than at the first chase
	CrawlerSpawnAll (&rng, start);
	EnemiesSpawnAll (&rng, start);
	SV_Terrain_WormMapLoad (start);
}

#define AXE_CHIP_COLOR 8 // palette 8..15: greys to white, reads as dust in any look
#define AXE_CHIP_COUNT 24
#define AXE_HIT_SOUND  "player/axhit2.wav"

/*
The bite took material: play the axe-hits-wall sound and throw chips out of the hole. The QuakeC
swing traces later, finds the hole and stays silent.
*/
static void SV_Terrain_AxeFeedback (edict_t *ent, const terrain_hit_t *hit, const vec3_t eye, const vec3_t forward, float reach, const vec3_t center)
{
	vec3_t org, dir;
	int	   i;
	if (hit && !hit->startsolid)
		VectorMA (eye, hit->fraction * reach, forward, org);
	else
		VectorCopy (center, org);
	VectorMA (org, -6.0f, forward, org); // start in open air

	// Skip quietly when the progs did not precache the sound
	for (i = 1; i < MAX_SOUNDS && sv.sound_precache[i]; i++)
		if (!strcmp (sv.sound_precache[i], AXE_HIT_SOUND))
		{
			SV_StartSound (ent, org, 0, AXE_HIT_SOUND, 255, 1.0f);
			break;
		}

	VectorScale (forward, -5.0f, dir); // chips come out toward the player
	SV_StartParticle (org, dir, AXE_CHIP_COLOR, AXE_CHIP_COUNT);
	VectorScale (forward, -2.0f, dir);
	SV_StartParticle (org, dir, AXE_CHIP_COLOR, AXE_CHIP_COUNT / 2);
}

/*
Per-player terrain abilities, run once per server frame before the player moves.
Both work from fields every progs.dat has, so they need no QuakeC support.
*/
void SV_Terrain_PlayerFrame (edict_t *ent, int num)
{
	SV_Workshop_PlayerFrame (ent, num);
	const terrain_t *t = terrain_active;
	if (!t || ent->free || ent->v.health <= 0 || num < 1 || num > MAX_SCOREBOARD)
		return;

	if (sv_karst_version)
		KarstPlayerFrame (ent, num);

	// The edict's button fields are only valid while a queued move is being run, so read the
	// client's latest command instead.
	const int buttons = svs.clients[num - 1].cmd.buttons | (ent->v.button0 ? 1 : 0) | (ent->v.button2 ? 2 : 0);

	// Ledge vault: hold jump against a ledge no higher than terrain_vault_height above the feet
	// and the player is lifted over its lip. Detection: blocked ahead, a walkable top a little
	// further on, and room for the body above where it stands now.
	qboolean vaulting = false;
	if (terrain_vault.value && ent->v.movetype == MOVETYPE_WALK)
	{
		__typeof__ (sv_terrain_vaults[0]) *vs = &sv_terrain_vaults[num];
		if (vs->until > qcvm->time && (buttons & 2))
		{
			vaulting = true;
			ent->v.flags = (int)ent->v.flags & ~FL_ONGROUND;
			if (ent->v.origin[2] < vs->top_z)
			{
				ent->v.velocity[0] = vs->dir[0] * 40.0f;
				ent->v.velocity[1] = vs->dir[1] * 40.0f;
				ent->v.velocity[2] = 260.0f;
			}
			else
			{
				ent->v.velocity[0] = vs->dir[0] * 190.0f;
				ent->v.velocity[1] = vs->dir[1] * 190.0f;
				ent->v.velocity[2] = 40.0f;
				vs->until = 0;
				vs->next = qcvm->time + 0.3;
			}
		}
		else if ((buttons & 2) && qcvm->time >= vs->next)
		{
			vs->until = 0;
			const float yaw = ent->v.v_angle[1] * M_PI / 180.0f;
			vec3_t		dir = {cosf (yaw), sinf (yaw), 0}, ahead;
			VectorMA (ent->v.origin, 16.0f, dir, ahead);
			trace_t wall = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, ahead, MOVE_NOMONSTERS, ent);
			for (float reach = 24.0f; wall.fraction < 1.0f && !vs->until && reach <= 40.0f; reach += 8.0f)
			{
				vec3_t top, bottom, above;
				VectorMA (ent->v.origin, reach, dir, top);
				VectorCopy (top, bottom);
				top[2] += terrain_vault_height.value;
				bottom[2] += 19.0f; // anything lower is an ordinary step
				trace_t ledge = SV_Move (top, ent->v.mins, ent->v.maxs, bottom, MOVE_NOMONSTERS, ent);
				if (ledge.startsolid || ledge.allsolid || ledge.fraction == 1.0f || ledge.plane.normal[2] < SV_Terrain_WalkNormal ())
					continue;
				VectorCopy (ent->v.origin, above);
				above[2] = ledge.endpos[2] + 2.0f;
				trace_t rise = SV_Move (ent->v.origin, ent->v.mins, ent->v.maxs, above, MOVE_NOMONSTERS, ent);
				if (rise.fraction < 1.0f || rise.startsolid)
					continue;
				vs->top_z = above[2];
				vs->dir[0] = dir[0];
				vs->dir[1] = dir[1];
				vs->until = qcvm->time + 0.25 + (above[2] - ent->v.origin[2]) / 200.0;
				Con_DPrintf ("terrain: vault %.0f up\n", above[2] - ent->v.origin[2]);
			}
		}
	}

	if (!vaulting && terrain_jetpack.value && (buttons & 2) && !((int)ent->v.flags & FL_ONGROUND) && ent->v.movetype == MOVETYPE_WALK)
	{
		const float top = terrain_jetpack_speed.value;
		if (ent->v.velocity[2] < top)
			ent->v.velocity[2] = q_min (top, ent->v.velocity[2] + terrain_jetpack_thrust.value * (float)host_frametime);
	}

	if (terrain_axedig.value && (buttons & 1) && (int)ent->v.weapon == IT_AXE && qcvm->time >= sv_terrain_next_dig[num])
	{
		const float reach = 96.0f, zero[3] = {0, 0, 0};
		vec3_t		forward, right, up, eye, end;
		AngleVectors (ent->v.v_angle, forward, right, up);
		VectorAdd (ent->v.origin, ent->v.view_ofs, eye);
		VectorMA (eye, reach, forward, end);
		// Bite where the view ray meets the terrain; when it meets nothing (a ledge below eye level
		// is what blocks the player), bite the space straight ahead anyway.
		terrain_hit_t hit;
		vec3_t		  center;
		float		  ahead = 40.0f;
		const qboolean hit_valid = Terrain_TraceBox (t, eye, zero, zero, end, &hit) ? true : false;
		if (hit_valid)
			ahead = (hit.startsolid ? 0.0f : hit.fraction * reach) + 20.0f;
		VectorMA (eye, ahead, forward, center);
		center[2] -= 6.0f; // keeps the floor of a dug passage near foot level
		const int changed = SV_Terrain_Edit (TERRAIN_OP_DIG, center, 52.0f);
		Con_DPrintf ("terrain: axe bite at %.0f %.0f %.0f changed %d samples\n", center[0], center[1], center[2], changed);
		if (changed > 0 && terrain_axefx.value)
			SV_Terrain_AxeFeedback (ent, hit_valid ? &hit : NULL, eye, forward, reach, center);
		sv_terrain_next_dig[num] = qcvm->time + 0.5; // one bite per axe swing
	}
}

/*
Explosions dig. QuakeC announces one by broadcasting svc_temp_entity, an explosion type and three
coordinates, whoever caused it; the Write builtins pass each broadcast value through here.
kind: 0 byte, 1 coord, anything else resets.
*/
void SV_Terrain_SniffWrite (int dest, int kind, float value)
{
	if (!terrain_active || dest != MSG_BROADCAST)
		return;
	if (kind == 0 && sv_terrain_sniff_state == 0 && (int)value == svc_temp_entity)
		sv_terrain_sniff_state = 1;
	else if (kind == 0 && sv_terrain_sniff_state == 1 && ((int)value == TE_EXPLOSION || (int)value == TE_TAREXPLOSION || (int)value == TE_EXPLOSION2))
	{
		sv_terrain_sniff_state = 2;
		sv_terrain_sniff_count = 0;
	}
	else if (kind == 1 && sv_terrain_sniff_state == 2)
	{
		sv_terrain_sniff_pos[sv_terrain_sniff_count++] = value;
		if (sv_terrain_sniff_count == 3)
		{
			sv_terrain_sniff_state = 0;
			if (terrain_blast.value > 0.0f)
				SV_Terrain_Edit (TERRAIN_OP_DIG, sv_terrain_sniff_pos, terrain_blast.value);
		}
	}
	else
		sv_terrain_sniff_state = 0;
}

// The burn fraction and settled origin travel in ordinary entity snapshots, so
// late observers and demo playback see the same state as the original thrower.
void SV_Terrain_UpdateFlare (edict_t *flare)
{
	if (flare->v.frame <= 0 || strcmp (PR_GetString (flare->v.classname), "terrain_flare"))
		return;
	const double duration = CLAMP (0.0, terrain_flare_burn.value, 3600.0);
	const double age = q_max (0.0, qcvm->time - flare->v.ltime);
	flare->v.frame = duration > 0 && age < duration ? ceil (255.0 * (1.0 - age / duration)) : 0;
}

static void SV_Terrain_MakeFlareRoom (void)
{
	edict_t *oldest = NULL, *oldest_lit = NULL;
	int count = 0, lit = 0;
	for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *e = EDICT_NUM (i);
		if (e->free || !((int)e->v.effects & EF_TERRAIN_FLARE) || strcmp (PR_GetString (e->v.classname), "terrain_flare"))
			continue;
		++count;
		if (!oldest || e->v.ltime < oldest->v.ltime)
			oldest = e;
		if (e->v.frame > 0)
		{
			++lit;
			if (!oldest_lit || e->v.ltime < oldest_lit->v.ltime)
				oldest_lit = e;
		}
	}
	if (lit >= MAX_FLARE_LIGHTS)
		oldest_lit->v.frame = 0;
	if (count >= MAX_FLARE_ENTITIES)
		ED_Free (oldest);
}

static qboolean SV_Terrain_Precached (const char *model)
{
	for (int i = 1; i < MAX_MODELS && sv.model_precache[i]; ++i)
		if (!strcmp (sv.model_precache[i], model))
			return true;
	return false;
}

int SV_Terrain_ThrowFlare (edict_t *player, const float origin[3], const float velocity[3])
{
	const char *model = COM_FileExists (WORKSHOP_FLARE_MODEL, NULL) && SV_Terrain_Precached (WORKSHOP_FLARE_MODEL) ? WORKSHOP_FLARE_MODEL : FLARE_MODEL;
	if (!SV_Terrain_Precached (model))
	{
		Con_Printf ("terrain_flare: the flare model is not precached on this map\n");
		return 0;
	}
	SV_Terrain_MakeFlareRoom ();
	edict_t *flare = ED_Alloc ();
	flare->v.classname = PR_SetEngineString ("terrain_flare");
	flare->v.movetype = MOVETYPE_BOUNCE;
	flare->v.solid = SOLID_NOT;
	flare->v.model = PR_SetEngineString (model);
	flare->v.modelindex = SV_ModelIndex (model);
	flare->v.effects = EF_TERRAIN_FLARE;
	flare->v.ltime = qcvm->time;
	flare->v.frame = terrain_flare_burn.value > 0 ? 255 : 0;
	flare->v.owner = EDICT_TO_PROG (player);
	VectorCopy (origin, flare->v.origin);
	VectorCopy (velocity, flare->v.velocity);
	flare->v.avelocity[0] = 300.0f; // tumbles end over end
	flare->v.avelocity[1] = 120.0f;
	SV_LinkEdict (flare, false);
	return 1;
}

static void SV_Terrain_Flare_f (void)
{
	if (!terrain_active || !sv.active || !sv_player)
	{
		Con_Printf ("terrain_flare: needs a terrain and a local server\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	edict_t *player = sv_player;
	vec3_t	 forward, right, up, origin, velocity;
	AngleVectors (player->v.v_angle, forward, right, up);
	for (int i = 0; i < 3; ++i)
	{
		origin[i] = player->v.origin[i] + player->v.view_ofs[i] + forward[i] * 12.0f;
		velocity[i] = forward[i] * 650.0f + up[i] * 120.0f + player->v.velocity[i] * 0.5f;
	}
	SV_Terrain_ThrowFlare (player, origin, velocity);
	PR_SwitchQCVM (NULL);
}

/*
terrain_ents
Lists the monsters with where they stand relative to the terrain; the scripted check reads it.
*/
// Debug: every monster hunts the first player now, seen or not, so footing can be measured.
static void SV_Terrain_Wake_f (void)
{
	if (!terrain_active || !sv.active)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	dfunction_t *found = ED_FindFunction ("FoundTarget");
	int			 woke = 0;
	for (int i = svs.maxclients + 1; found && i < qcvm->num_edicts; ++i)
	{
		edict_t *ed = EDICT_NUM (i);
		if (ed->free || ed->v.health <= 0 || !((int)ed->v.flags & FL_MONSTER) || ed->v.enemy)
			continue;
		ed->v.enemy = EDICT_TO_PROG (EDICT_NUM (1));
		pr_global_struct->self = EDICT_TO_PROG (ed);
		pr_global_struct->time = qcvm->time;
		PR_ExecuteProgram (found - qcvm->functions);
		++woke;
	}
	Con_Printf ("terrain_wake: %d monsters\n", woke);
	PR_SwitchQCVM (NULL);
}

static void SV_Terrain_Ents_f (void)
{
	if (!terrain_active || !sv.active)
	{
		Con_Printf ("terrain_ents: needs a terrain and a local server\n");
		return;
	}
	PR_SwitchQCVM (&sv.qcvm);
	const float *player = EDICT_NUM (1)->v.origin;
	for (int i = 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ed = EDICT_NUM (i);
		if (ed->free || (strncmp (PR_GetString (ed->v.classname), "monster_", 8) && strcmp (PR_GetString (ed->v.classname), "terrain_flare")))
			continue;
		const float *o = ed->v.origin;
		const float	 d[3] = {o[0] - player[0], o[1] - player[1], o[2] - player[2]};
		terrain_crawler_t *cr = CrawlerFind (ed);
		if (cr)
		{
			float low[3];
			VectorMA (o, 24.0f - cr->feet, cr->normal, low);
			const int cell = nav_dist ? NavIndex (terrain_active, low) : -1;
			Con_Printf (
				"terrain_crawler: %d attached %d cell %d mask %d normal %.1f %.1f %.1f stall %.1f dbg %d\n", i, cr->attached, cell < 0 ? -1 : nav_dist[cell],
				cell < 0 ? -1 : nav_air[cell], cr->normal[0], cr->normal[1], cr->normal[2], qcvm->time - cr->stall_since, cr->dbg);
		}
		Con_Printf (
			"terrain_ent: %d %s origin %.0f %.0f %.0f health %.0f onground %d overlap %d dist %.0f route %d\n", i, PR_GetString (ed->v.classname), o[0], o[1],
			o[2], ed->v.health, ((int)ed->v.flags & FL_ONGROUND) != 0, Terrain_BoxOverlaps (terrain_active, o, ed->v.mins, ed->v.maxs),
			sqrtf (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), ed->v.health > 0 && ((int)ed->v.flags & FL_MONSTER) ? WalkSteps (ed, EDICT_NUM (1)) : -1);
	}
	Con_Printf ("terrain_nav: mode %d shell %d seeds %d reached %d field %.2f ms pounces %d\n", (int)terrain_crawler_nav.value, nav_stats[0], nav_stats[1], nav_stats[2], nav_ms, nav_stats[3]);
	Con_Printf (
		"terrain_steps: ok %d blocked %d edge %d footing %d (mid %d corners %d) crawlers %d\n", sv_terrain_step_stats[0], sv_terrain_step_stats[1],
		sv_terrain_step_stats[2], sv_terrain_step_stats[3], sv_terrain_step_stats[4], sv_terrain_step_stats[5], sv_terrain_num_crawlers);
	SV_Enemies_Report ();
	SV_Ruins_Report ();
	PR_SwitchQCVM (NULL);
}

/*
==============================================================================

NETSYNC

A client's copy of the cave is the seed's cave plus the op log replayed in order. Each spawned
client of this engine (the pinned QSVR protocol) gets the region's parameters once, then every op
it has not had yet, as hidden stuffed commands on its reliable channel: ordered, never lost, and a
plain Quake client simply never receives them. The op stream carries the index of its first op,
so a client can tell when it has missed or repeated one.

==============================================================================
*/
// as many ops as fit a stuffed command (the client takes up to 2047 characters) with room for the header
#define TERRAIN_OPS_PER_COMMAND ((2047 - 64) / (2 * TERRAIN_OP_BYTES))
static struct
{
	qboolean live, need_init, result_sent;
	unsigned epoch;
	int		 ops;
} sv_terrain_sent[MAX_SCOREBOARD];

static qboolean SV_Terrain_Stuff (client_t *client, const char *command)
{
	sizebuf_t *msg = &client->message;
	const int  need = (int)strlen (command) + 2;					  // svc_stufftext and the terminator
	if (msg->overflowed || msg->cursize + need > msg->maxsize / 2)	  // leave half for everything else
		return false;
	MSG_WriteByte (msg, svc_stufftext);
	MSG_WriteString (msg, command);
	return !msg->overflowed;
}

void SV_Terrain_SendToClient (client_t *client)
{
	const int slot = (int)(client - svs.clients);
	if (slot < 0 || slot >= MAX_SCOREBOARD)
		return;
	__typeof__ (sv_terrain_sent[0]) *sent = &sv_terrain_sent[slot];
	if (!client->active || !client->spawned || !client->netconnection || client->protocol_qsvr != QSVR_PROTOCOL_PINNED)
	{
		sent->live = false;
		return;
	}
	if (!sent->live)
	{
		sent->live = true;
		sent->need_init = true;
		karst_reported[slot] = 0;
	}
	char command[2048];
	if (sent->need_init || sent->epoch != terrain_epoch)
	{
		const terrain_t *t = terrain_active;
		if (t)
		{
			char recipe[104] = "";
			if (sv_karst_version == TERRAIN_KARST_VAULT_VERSION)
				q_snprintf (recipe, sizeof (recipe), " %d %016llx %d %d %d %d %d %u %d %d %d %d", sv_karst_version, (unsigned long long)sv_terrain_base_hash,
					sv_relief[RELIEF_WARP], sv_relief[RELIEF_ROUGHNESS], sv_relief[RELIEF_FIT], sv_relief[RELIEF_FRACTURES], sv_relief[RELIEF_ICE], sv_karst_features,
					sv_vault[VAULT_HEIGHT], sv_vault[VAULT_ARCHES], sv_vault[VAULT_BRIDGES], sv_vault[VAULT_FRACTURE]);
			else if (sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
				q_snprintf (recipe, sizeof (recipe), " %d %016llx %d %d %d %d %d %u", sv_karst_version, (unsigned long long)sv_terrain_base_hash,
					sv_relief[RELIEF_WARP], sv_relief[RELIEF_ROUGHNESS], sv_relief[RELIEF_FIT], sv_relief[RELIEF_FRACTURES], sv_relief[RELIEF_ICE], sv_karst_features);
			else if (sv_karst_version == TERRAIN_KARST_RELIEF_VERSION)
				q_snprintf (recipe, sizeof (recipe), " %d %016llx %d %d %d %d %d", sv_karst_version, (unsigned long long)sv_terrain_base_hash,
					sv_relief[RELIEF_WARP], sv_relief[RELIEF_ROUGHNESS], sv_relief[RELIEF_FIT], sv_relief[RELIEF_FRACTURES], sv_relief[RELIEF_ICE]);
			else if (sv_karst_version)
				q_snprintf (recipe, sizeof (recipe), " %d %016llx", sv_karst_version, (unsigned long long)sv_terrain_base_hash);
			q_snprintf (
				command, sizeof (command), "//terrain_init %u %d %d %d %d %d %d %d %.4f%s", t->seed, t->origin[0], t->origin[1], t->origin[2], t->size[0],
				t->size[1], t->size[2], sv_terrain_ice_used ? 1 : 0, t->walk_normal, recipe);
			// the arena's floor only for an arena, so clients from before it still get every cave
			if (sv_terrain_arena_floor != INT_MIN)
				q_strlcat (command, va (" %d", sv_terrain_arena_floor), sizeof (command));
			q_strlcat (command, "\n", sizeof (command));
		}
		else
			q_strlcpy (command, "//terrain_init none\n", sizeof (command));
		if (!SV_Terrain_Stuff (client, command))
			return;
		sent->need_init = false;
		sent->epoch = terrain_epoch;
		sent->ops = 0;
		sent->result_sent = false;
	}
	while (terrain_active && sent->ops < sv_terrain_num_ops)
	{
		const int count = q_min (TERRAIN_OPS_PER_COMMAND, sv_terrain_num_ops - sent->ops);
		int		  len = q_snprintf (command, sizeof (command), "//terrain_ops %d %d ", sent->ops, TERRAIN_OP_BYTES);
		for (int i = 0; i < count; ++i)
		{
			uint8_t packed[TERRAIN_OP_BYTES];
			Terrain_OpPack (&sv_terrain_ops[sent->ops + i], packed);
			for (int b = 0; b < TERRAIN_OP_BYTES && len + 3 < (int)sizeof (command); ++b)
				len += q_snprintf (command + len, sizeof (command) - len, "%02x", packed[b]);
		}
		q_strlcpy (command + len, "\n", sizeof (command) - len);
		if (!SV_Terrain_Stuff (client, command))
			return; // the rest goes in a later frame
		sent->ops += count;
	}
	if (sv_karst_version && karst_finished == KARST_COMPLETE && !sent->result_sent)
	{
		q_snprintf (command, sizeof (command), "//karst_result %d %d %d\n", karst_result_seconds, karst_result_kills, karst_result_total);
		if (client->message.cursize + strlen (command) + 3 > client->message.maxsize / 2)
			return;
		MSG_WriteByte (&client->message, svc_intermission);
		if (SV_Terrain_Stuff (client, command))
			sent->result_sent = true;
	}
}

static void SV_Karst_Features_f (void)
{
	static const struct { const char *name; unsigned bit; } options[] = {
		{"graph", KARST_FULL_GRAPH}, {"galleries", KARST_FULL_GALLERIES}, {"bends", KARST_FULL_BENDS},
		{"pockets", KARST_FULL_POCKETS}, {"cover", KARST_FULL_COVER}, {"bypasses", KARST_FULL_BYPASSES},
	};
	unsigned mask = KarstFeatureMask ();
	for (int i = 1; i < Cmd_Argc (); ++i)
	{
		const char *arg = Cmd_Argv (i);
		if (!strcmp (arg, "all") || !strcmp (arg, "none"))
		{
			mask = !strcmp (arg, "all") ? KARST_FULL_ALL : 0;
			continue;
		}
		size_t j = 0;
		if (*arg == '+' || *arg == '-')
		{
			for (; j < sizeof (options) / sizeof (*options); ++j)
				if (!strcmp (arg + 1, options[j].name))
					break;
		}
		else
			j = sizeof (options) / sizeof (*options);
		if (j == sizeof (options) / sizeof (*options))
		{
			Con_Printf ("karst_features: use all, none, or +/- graph galleries bends pockets cover bypasses\n");
			return;
		}
		mask = *arg == '+' ? mask | options[j].bit : mask & ~options[j].bit;
	}
	Cvar_SetValueQuick (&karst_features, (float)mask);
	Con_Printf ("Karst features for next map (%u):", mask);
	for (size_t i = 0; i < sizeof (options) / sizeof (*options); ++i)
		Con_Printf (" %c%s", mask & options[i].bit ? '+' : '-', options[i].name);
	Con_Printf ("\n");
}

static void SV_Karst_Rebuild_f (void)
{
	if (sv.active && terrain_active && sv_karst_version >= TERRAIN_KARST_FULL_VERSION)
		Cbuf_AddText ("restart noload\n");
}

static void SV_Karst_Next_f (void)
{
	if (!sv.active || !terrain_active || sv_karst_version < TERRAIN_KARST_FULL_VERSION)
		return;
	const unsigned seed = terrain_active->seed;
	Cvar_SetValueQuick (&terrain_seed, seed >= 80 ? 1 : seed + 1);
	SV_Karst_Rebuild_f ();
}

/*
terrain_spawnenemy <saucer|yeti|robotN> [distance] | <saucer|yeti|robotN> x y z [yaw]
(robot0 Floyd, robot1 the walker, robot2 the elf on the hover disc), or any monster_* of the progs
Debug: puts one of the cave's enemies (or a plain progs monster) in front of the local player, on the
floor (a saucer above it), or exactly at x y z.
*/
static void SV_Terrain_SpawnEnemy_f (void)
{
	if (!terrain_active || !sv.active || !sv_player || Cmd_Argc () < 2)
	{
		Con_Printf ("terrain_spawnenemy <saucer|yeti|robot0-2> [distance]: needs a terrain and a local server\n");
		return;
	}
	static const char *const names[3] = {"saucer", "yeti", "robot"}, *const hosts[3] = {"scrag", "shambler", "enforcer"};
	static const char *const spawn[3] = {"monster_wizard", "monster_shambler", "monster_enforcer"};
	const int	plain = !strncmp (Cmd_Argv (1), "monster_", 8); // the progs' own, as it is
	const int	kind = plain ? 1 : !strcmp (Cmd_Argv (1), "yeti") ? 1 : !strncmp (Cmd_Argv (1), "robot", 5) ? 2 : 0;
	const int	robot = kind == 2 ? CLAMP (0, atoi (Cmd_Argv (1) + 5), 2) : 0; // robot0, robot1, robot2 (no look: it stays an enforcer)
	const float distance = Cmd_Argc () == 3 ? (float)atof (Cmd_Argv (2)) : 200.0f;
	const int	absolute = Cmd_Argc () >= 5; // terrain_spawnenemy <kind> x y z [yaw]: exactly there
	PR_SwitchQCVM (&sv.qcvm);
	const char	*classname = plain ? Cmd_Argv (1) : spawn[kind];
	dfunction_t *func = ED_FindFunction (classname);
	if (func)
	{
		vec3_t forward, right, up, spot, below;
		vec3_t flat = {0, sv_player->v.v_angle[1], 0};
		AngleVectors (flat, forward, right, up);
		VectorMA (sv_player->v.origin, distance, forward, spot);
		VectorCopy (spot, below);
		below[2] -= 512.0f;
		const vec3_t  mins = {-32, -32, -24}, maxs = {32, 32, 64};
		const trace_t tr = SV_Move (spot, (float *)mins, (float *)maxs, below, MOVE_NOMONSTERS, sv_player);
		if (!tr.startsolid)
			VectorCopy (tr.endpos, spot);
		if (!kind)
			spot[2] += 64.0f;
		if (absolute)
			for (int a = 0; a < 3; ++a)
				spot[a] = (float)atof (Cmd_Argv (2 + a));
		edict_t *ed = ED_Alloc ();
		ed->v.classname = PR_SetEngineString (plain ? (func->s_name ? PR_GetString (func->s_name) : "monster") : spawn[kind]);
		VectorCopy (spot, ed->v.origin);
		ed->v.angles[1] = Cmd_Argc () >= 6 ? (float)atof (Cmd_Argv (5)) : anglemod (sv_player->v.v_angle[1] + 180.0f); // facing the player
		pr_global_struct->self = EDICT_TO_PROG (ed);
		PR_ExecuteProgram (func - qcvm->functions);
		if (!ed->free && !plain && !SV_Enemies_Adopt (ed, kind + robot))
			Con_Printf ("terrain_spawnenemy: no %s look here, it stays a %s\n", names[kind], hosts[kind]);
	}
	PR_SwitchQCVM (NULL);
}

/*
terrain_clearmonsters [all]
Debug: removes the map's monsters (with "all", the cave's own saucers and yetis too), for tests
and pictures.
*/
static void SV_Terrain_ClearMonsters_f (void)
{
	if (!sv.active)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	int removed = 0;
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t		  *ed = EDICT_NUM (e);
		const qboolean all = !strcmp (Cmd_Argv (1), "all");
		if (ed->free || !((int)ed->v.flags & FL_MONSTER) ||
			(!all && (SV_Enemies_IsSaucer (ed) || !strcmp (PR_GetString (ed->v.model), "progs/workshop/yeti.mdl"))))
			continue;
		ED_Free (ed);
		++removed;
	}
	sv_terrain_num_crawlers = 0;
	Con_Printf ("terrain_clearmonsters: %d removed\n", removed);
	PR_SwitchQCVM (NULL);
}

void SV_Terrain_Init (void)
{
	Cvar_RegisterVariable (&terrain_seed);
	Cvar_RegisterVariable (&terrain_karst);
	Cvar_RegisterVariable (&karst_features);
	Cvar_RegisterVariable (&karst_fiends);
	Cvar_RegisterVariable (&karst_fiend_health);
	Cvar_RegisterVariable (&karst_fiend_speed);
	Cvar_RegisterVariable (&karst_ground_climb);
	Cvar_RegisterVariable (&karst_ground_normal);
	for (int i = 0; i < RELIEF_PARAM_COUNT; ++i)
		Cvar_RegisterVariable (&sv_relief_cvars[i]);
	for (int i = 0; i < VAULT_PARAM_COUNT; ++i)
		Cvar_RegisterVariable (&sv_vault_cvars[i]);
	Cvar_RegisterVariable (&terrain_axedig);
	Cvar_RegisterVariable (&terrain_axefx);
	Cvar_RegisterVariable (&terrain_jetpack);
	Cvar_RegisterVariable (&terrain_jetpack_thrust);
	Cvar_RegisterVariable (&terrain_jetpack_speed);
	Cvar_RegisterVariable (&terrain_ice);
	Cvar_RegisterVariable (&terrain_flare_burn);
	Cvar_RegisterVariable (&terrain_blast);
	Cvar_RegisterVariable (&terrain_slope);
	Cvar_RegisterVariable (&terrain_vault);
	Cvar_RegisterVariable (&terrain_vault_height);
	Cvar_RegisterVariable (&terrain_crawlers);
	Cvar_RegisterVariable (&terrain_crawler_speed);
	Cvar_RegisterVariable (&terrain_crawler_types);
	Cvar_RegisterVariable (&terrain_crawler_sense);
	Cvar_RegisterVariable (&terrain_crawler_nav);
	Cvar_RegisterVariable (&terrain_crawler_pounce);
	Cvar_RegisterVariable (&terrain_monsterstep);
	Cvar_RegisterVariable (&terrain_pathfind);
	Cvar_RegisterVariable (&terrain_monsterclimb);
	Cmd_AddCommand ("terrain_ents", SV_Terrain_Ents_f);
	Cmd_AddCommand ("karst_features", SV_Karst_Features_f);
	Cmd_AddCommand ("karst_rebuild", SV_Karst_Rebuild_f);
	Cmd_AddCommand ("karst_next", SV_Karst_Next_f);
	Cmd_AddCommand ("terrain_wake", SV_Terrain_Wake_f);
	Cmd_AddCommand ("terrain_flare", SV_Terrain_Flare_f);
	SV_Terrain_WormInit ();
	SV_Terrain_IceInit ();
	SV_Terrain_LavaInit ();
	SV_Workshop_Init ();
	SV_Enemies_Init ();
	SV_Festive_Init ();
	SV_Ruins_Init ();
	Cmd_AddCommand ("terrain_spawnenemy", SV_Terrain_SpawnEnemy_f);
	Cmd_AddCommand ("terrain_clearmonsters", SV_Terrain_ClearMonsters_f);
}
