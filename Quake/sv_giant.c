/*
 * Giants share the same animated alias mesh and grapple anchors. The Glacier Titan
 * adds moving brush decks, targetable locks, and a timed pulse attack. On other
 * maps named giant*, the original spike spawns
 * one enormous death knight (the progs' hknight.mdl scaled up offline by tools/giant/build_giant.py,
 * because the network's entity scale stops near 16x) that plays its animations slowly on a loop and
 * walks a wide circle. It has no AI, attacks or health. The grapple (sv_workshop.c) traces against
 * its animated triangles and rides the triangle it caught, so players can swing up onto it. Glowing
 * weak points ride chosen vertices; shooting one flashes it and counts the hit. Players get every
 * weapon, endless ammo and god mode so the fight can be play-acted.
 *
 * Everything here is server side; clients see an ordinary alias model entity, and frame changes are
 * sent with their duration (nextthink) so the client blends each slow frame over its full length.
 *
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"
#include <float.h>

#define TITAN_MAP			 "giant_glacier"
#define TITAN_MODEL			 "progs/titan/glacier_titan.mdl"
#define TITAN_LOCK			 "progs/titan/relay.mdl"
#define GIANT_MODEL			 "progs/giant_hknight.mdl"
#define WEAK_MODEL			 "progs/lavaball.mdl"
#define WEAK_HEALTH			 1000000.0f
#define STOCK_HEIGHT		 102.76f // hknight.mdl, lowest to highest vertex over all its frames
#define MAX_WEAK			 8
#define TITAN_DECKS			 7
#define TITAN_ATTACK_RADIUS	 235.f
#define TITAN_ATTACK_WARNING 2.5f

static const vec3_t titan_spots[] = {
	// Mount the knees low on their armor so ground fire stays within Quake's hitscan range.
	{680, -1289, 1800}, {680, 1289, 1800}, {812, -2836, 3320}, {1191, -938, 4766}, {1562, 0, 5195},
};
static const char *const titan_names[] = {"left knee lock", "right knee lock", "gauntlet relay", "chest relay", "heart"};
static const char *const titan_lock_tags[] = {"titan_lock_0", "titan_lock_1", "titan_lock_2", "titan_lock_3", "titan_lock_4"};
static const float		 titan_health[] = {32, 32, 48, 56, 90};
static const char *const titan_orders[] = {
	"Advance into shotgun range. Shoot both knee locks to power the lift.",
	"Ride the lift runes. Break the gauntlet relay from its deck.",
	"Climb to the chest deck and break its relay.",
	"Take the last lift. Shoot the heart from the inner shoulder rune.",
};
static const int titan_gate_decks[] = {0, 3, 5, 6};
static const int titan_lift_phases[] = {1, 1, 1, 2, 2, 3};

static cvar_t giant_rate = {"giant_rate", "2", CVAR_NONE};				// animation frames a second (the stock knight plays 10)
static cvar_t giant_circle = {"giant_circle", "4500", CVAR_NONE};		// radius of the circle it walks round the map's middle
static cvar_t giant_stride = {"giant_stride", "3.5", CVAR_NONE};		// stock knight units walked per walk frame
static cvar_t giant_walk = {"giant_walk", "1", CVAR_NONE};				// 0: walks on the spot
static cvar_t giant_weak_scale = {"giant_weak_scale", "12", CVAR_NONE}; // weak point sphere scale (lavaball is ~10 units across)
static cvar_t giant_playact = {"giant_playact", "1", CVAR_NONE};		// every weapon, endless ammo and god mode on giant maps
static cvar_t giant_hook_lift = {"giant_hook_lift", "48", CVAR_NONE};	// the caught hook sits this far off the triangle

// The loop it plays: a name prefix from the model's frame names, how many times, and whether it walks.
static const struct
{
	const char *prefix;
	int			loops;
	qboolean	walks;
} giant_script[] = {
	{"stand", 2, false}, {"walk", 3, true},	   {"w_attack", 1, false}, {"stand", 1, false}, {"walk", 2, true},
	{"smash", 1, false}, {"magicc", 1, false}, {"walk", 2, true},	   {"slice", 1, false}, {"char_a", 1, true},
};
#define NUM_SCRIPT (int)countof (giant_script)

// Weak points: a spot in the stand1 pose given as a fraction of its box (x forward, y left, z up); the
// nearest vertex carries it.
static const struct
{
	const char *name;
	float		at[3];
} giant_weak_spots[] = {
	{"nape", {0.25f, 0.5f, 0.92f}},		  {"spine", {0.0f, 0.5f, 0.65f}},		{"left calf", {0.25f, 1.0f, 0.12f}},
	{"right calf", {0.25f, 0.0f, 0.12f}}, {"sword hand", {1.0f, 0.15f, 0.55f}},
};
#define NUM_WEAK (int)countof (giant_weak_spots)

typedef struct
{
	edict_t *ent;
	int		 vert;
	int		 hits;
	float	 outward_sign;
} weak_t;

static struct
{
	qboolean active;
	qboolean finale;
	struct
	{
		edict_t *ent;
		vec3_t	 home; // center of the origin brush in the bind pose
		int		 vertex;
	} decks[TITAN_DECKS];
	byte  orders[MAX_SCOREBOARD];
	float warning_ping, next_pad_fx;
	int	  titan_frames[4];

	// the model, as the file has it
	int	  numverts, numtris, numframes;
	float scale[3], scale_origin[3];
	byte *poses; // numframes * numverts * 4 (x, y, z, normal index)
	int	 *tris;	 // numtris * 3
	char (*names)[16];
	float	 foot; // lowest z of stand1, model space
	float	 size_ratio;
	int		 script_first[NUM_SCRIPT], script_count[NUM_SCRIPT];
	// the animation
	edict_t *ent;
	int		 step, loop, seq_frame, frame, prev_frame;
	double	 change_time, duration;
	float	 theta, center[2], floor_z;
	// world-space vertices for the current time
	vec3_t	*world;
	double	 world_time;
	weak_t	 weak[MAX_WEAK];
	int		 total_hits;
} giant;

static void Giant_Free (void)
{
	free (giant.poses);
	free (giant.tris);
	free (giant.names);
	free (giant.world);
	memset (&giant, 0, sizeof (giant));
}

int SV_Giant_FinaleAvailable (void)
{
	return !deathmatch.value && COM_FileExists ("maps/" TITAN_MAP ".bsp", NULL) && COM_FileExists (TITAN_MODEL, NULL);
}

int SV_Giant_Active (void)
{
	return giant.active && giant.ent && !giant.ent->free;
}

static int Giant_ReadInt (const byte *p)
{
	int n;
	memcpy (&n, p, sizeof (n));
	return LittleLong (n);
}

static float Giant_ReadFloat (const byte *p)
{
	float n;
	memcpy (&n, p, sizeof (n));
	return LittleFloat (n);
}

static qboolean Giant_LoadModel (const char *model)
{
	int				  handle;
	const qfilesize_t len = COM_OpenFile (model, &handle, NULL);
	if (handle < 0)
	{
		Con_Printf ("giant: %s is missing; run tools/giant/build_giant.py\n", model);
		return false;
	}
	if (len < 84 || len > INT_MAX)
	{
		COM_CloseFile (handle);
		return false;
	}
	byte	 *buf = Mem_Alloc ((size_t)len);
	const int bytes_read = Sys_FileRead (handle, buf, (int)len);
	COM_CloseFile (handle);
	size_t pos = 84;
	if (bytes_read != len || memcmp (buf, "IDPO", 4) || Giant_ReadInt (buf + 4) != 6)
		goto bad;
	const int nskins = Giant_ReadInt (buf + 48), skinw = Giant_ReadInt (buf + 52), skinh = Giant_ReadInt (buf + 56);
	giant.numverts = Giant_ReadInt (buf + 60);
	giant.numtris = Giant_ReadInt (buf + 64);
	giant.numframes = Giant_ReadInt (buf + 68);
	if (nskins < 1 || nskins > 32 || skinw < 1 || skinw > 4096 || skinh < 1 || skinh > 4096 || giant.numverts < 1 || giant.numverts > MAXALIASVERTS ||
		giant.numtris < 1 || giant.numtris > 65536 || giant.numframes < 1 || giant.numframes > MAXALIASFRAMES)
		goto bad;
	for (int i = 0; i < 3; ++i)
	{
		giant.scale[i] = Giant_ReadFloat (buf + 8 + 4 * i);
		giant.scale_origin[i] = Giant_ReadFloat (buf + 20 + 4 * i);
		if (!isfinite (giant.scale[i]) || !isfinite (giant.scale_origin[i]))
			goto bad;
	}
	const size_t skinsize = 4 + (size_t)skinw * skinh;
	for (int s = 0; s < nskins; ++s)
	{
		if (skinsize > (size_t)len - pos || Giant_ReadInt (buf + pos) != 0)
			goto bad;
		pos += skinsize;
	}
	const size_t stsize = (size_t)giant.numverts * 12, trisize = (size_t)giant.numtris * 16;
	const size_t vertsize = (size_t)giant.numverts * 4, framesize = 28 + vertsize;
	if (stsize + trisize + framesize * giant.numframes > (size_t)len - pos)
		goto bad;
	pos += stsize;
	giant.tris = malloc (sizeof (int) * 3 * giant.numtris);
	giant.poses = malloc (giant.numframes * vertsize);
	giant.names = malloc (sizeof (*giant.names) * giant.numframes);
	giant.world = malloc (sizeof (vec3_t) * giant.numverts);
	if (!giant.tris || !giant.poses || !giant.names || !giant.world)
		goto bad;
	for (int t = 0; t < giant.numtris; ++t)
		for (int k = 0; k < 3; ++k)
			giant.tris[t * 3 + k] = Giant_ReadInt (buf + pos + t * 16 + 4 + k * 4);
	pos += trisize;
	for (int f = 0; f < giant.numframes; ++f)
	{
		if (Giant_ReadInt (buf + pos) != 0)
			goto bad;
		memcpy (giant.names[f], buf + pos + 12, 16);
		giant.names[f][15] = 0;
		memcpy (giant.poses + f * vertsize, buf + pos + 28, vertsize);
		pos += framesize;
	}
	for (int t = 0; t < giant.numtris * 3; ++t)
		if (giant.tris[t] < 0 || giant.tris[t] >= giant.numverts)
			goto bad;
	Mem_Free (buf);
	return true;
bad:
	Con_Printf ("giant: can't read %s\n", model);
	Mem_Free (buf);
	Giant_Free ();
	return false;
}

static void Giant_PoseVert (int frame, int v, float out[3])
{
	const byte *b = giant.poses + (frame * giant.numverts + v) * 4;
	for (int i = 0; i < 3; ++i)
		out[i] = b[i] * giant.scale[i] + giant.scale_origin[i];
}

static int Giant_FindFrames (const char *prefix, int *count)
{
	const size_t n = strlen (prefix);
	int			 first = -1;
	*count = 0;
	for (int f = 0; f < giant.numframes; ++f)
		if (!strncmp (giant.names[f], prefix, n) && giant.names[f][n] >= '0' && giant.names[f][n] <= '9')
		{
			if (first < 0)
				first = f;
			++*count;
		}
	return first;
}

// Every vertex in world space at the current time, blended as the client blends it.
static void Giant_UpdateWorld (void)
{
	if (giant.world_time == qcvm->time)
		return;
	giant.world_time = qcvm->time;
	const float blend = giant.duration > 0 ? CLAMP (0.0f, (float)((qcvm->time - giant.change_time) / giant.duration), 1.0f) : 1.0f;
	const float yaw = giant.ent->v.angles[1] * (float)(M_PI / 180.0), c = cosf (yaw), s = sinf (yaw);
	for (int v = 0; v < giant.numverts; ++v)
	{
		vec3_t a, b, m;
		Giant_PoseVert (giant.prev_frame, v, a);
		Giant_PoseVert (giant.frame, v, b);
		for (int i = 0; i < 3; ++i)
			m[i] = a[i] + (b[i] - a[i]) * blend;
		giant.world[v][0] = giant.ent->v.origin[0] + m[0] * c - m[1] * s;
		giant.world[v][1] = giant.ent->v.origin[1] + m[0] * s + m[1] * c;
		giant.world[v][2] = giant.ent->v.origin[2] + m[2];
	}
}

static void Giant_Place (void)
{
	if (giant.finale)
	{
		VectorCopy (vec3_origin, giant.ent->v.origin);
		giant.ent->v.origin[2] = giant.floor_z - giant.foot;
		giant.ent->v.angles[1] = 0;
		return;
	}
	const float r = giant_circle.value;
	giant.ent->v.origin[0] = giant.center[0] + r * cosf (giant.theta);
	giant.ent->v.origin[1] = giant.center[1] + r * sinf (giant.theta);
	giant.ent->v.origin[2] = giant.floor_z - giant.foot;
	giant.ent->v.angles[1] = giant.theta * (float)(180.0 / M_PI) + 90.0f; // walking anticlockwise round the middle
}

static int Giant_ClosestVertex (int frame, const vec3_t want)
{
	float best = FLT_MAX;
	int	  nearest = 0;
	for (int i = 0; i < giant.numverts; ++i)
	{
		vec3_t d;
		Giant_PoseVert (frame, i, d);
		VectorSubtract (d, want, d);
		const float dist2 = DotProduct (d, d);
		if (dist2 < best)
		{
			best = dist2;
			nearest = i;
		}
	}
	return nearest;
}

static void Giant_SpawnWeakPoints (void)
{
	vec3_t	  mins = {1e9f, 1e9f, 1e9f}, maxs = {-1e9f, -1e9f, -1e9f}, v;
	const int stand = giant.script_first[0] >= 0 ? giant.script_first[0] : 0;
	for (int i = 0; i < giant.numverts; ++i)
	{
		Giant_PoseVert (stand, i, v);
		for (int k = 0; k < 3; ++k)
		{
			mins[k] = q_min (mins[k], v[k]);
			maxs[k] = q_max (maxs[k], v[k]);
		}
	}
	const float scale = giant_weak_scale.value;
	const float r = giant.finale ? 70.f : 5.f * scale;
	for (int w = 0; w < NUM_WEAK && w < MAX_WEAK; ++w)
	{
		vec3_t want;
		for (int k = 0; k < 3; ++k)
			want[k] = mins[k] + (maxs[k] - mins[k]) * giant_weak_spots[w].at[k];
		if (giant.finale)
			VectorCopy (titan_spots[w], want);
		const int bv = Giant_ClosestVertex (stand, want);
		edict_t	 *e = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("giant_weakpoint");
		if (giant.finale)
			e->v.targetname = PR_SetEngineString (titan_lock_tags[w]);
		const char *model = giant.finale ? TITAN_LOCK : WEAK_MODEL;
		e->v.model = PR_SetEngineString (model);
		e->v.modelindex = SV_ModelIndex (model);
		e->v.movetype = MOVETYPE_NONE;
		e->v.solid = SOLID_BBOX;
		e->v.takedamage = 1; // DAMAGE_YES
		e->v.health = e->v.max_health = WEAK_HEALTH + (giant.finale ? titan_health[w] : 0.f);
		e->v.effects = EF_BRIGHTLIGHT;
		for (int k = 0; k < 3; ++k)
		{
			e->v.mins[k] = -r;
			e->v.maxs[k] = r;
			e->v.size[k] = 2 * r;
		}
		eval_t *val = GetEdictFieldValue (e, qcvm->extfields.scale);
		if (val && !giant.finale)
			val->_float = scale;
		giant.weak[w].ent = e;
		giant.weak[w].vert = bv;
		giant.weak[w].hits = 0;
	}
}

static void Giant_UpdateWeakPoints (void)
{
	const float lift = 2.5f * giant_weak_scale.value; // half buried in the body
	for (int w = 0; w < NUM_WEAK && w < MAX_WEAK; ++w)
	{
		weak_t *wp = &giant.weak[w];
		if (!wp->ent || wp->ent->free)
			continue;
		const float *at = giant.world[wp->vert];
		vec3_t		 out = {at[0] - giant.ent->v.origin[0], at[1] - giant.ent->v.origin[1], 0};
		if (VectorNormalize (out) == 0)
			out[2] = 1;
		VectorMA (at, lift, out, wp->ent->v.origin);
		wp->ent->v.angles[1] = anglemod ((float)qcvm->time * 60.0f + w * 40.0f);
		SV_LinkEdict (wp->ent, false);
		if (wp->ent->v.health < WEAK_HEALTH)
		{
			const float dmg = WEAK_HEALTH - wp->ent->v.health;
			wp->ent->v.health = WEAK_HEALTH;
			wp->hits++;
			giant.total_hits++;
			vec3_t up = {0, 0, 4};
			SV_StartParticle (wp->ent->v.origin, up, 251, 255);
			SV_StartSound (wp->ent, NULL, 0, "hknight/pain1.wav", 255, 0.1f);
			for (int c = 0; c < svs.maxclients; ++c)
			{
				client_t *cl = &svs.clients[c];
				if (!cl->active || !cl->spawned || cl->message.cursize + 80 > cl->message.maxsize)
					continue;
				MSG_WriteByte (&cl->message, svc_centerprint);
				MSG_WriteString (
					&cl->message, va ("%s struck for %d\n%d hits there, %d in all", giant_weak_spots[w].name, (int)dmg, wp->hits, giant.total_hits));
			}
		}
	}
}

static void Giant_StartFrame (int frame)
{
	giant.prev_frame = giant.frame;
	giant.frame = frame;
	giant.change_time = qcvm->time;
	giant.duration = giant.finale ? 0.45 : 1.0 / q_max (0.05f, giant_rate.value);
	edict_t *e = giant.ent;
	// what SV_RunThink would leave for a progs monster, so the frame goes out with its duration
	e->oldframe = e->v.frame;
	e->oldthinktime = qcvm->time;
	e->v.frame = frame;
	e->v.nextthink = qcvm->time + giant.duration;
}

static void Giant_NextFrame (void)
{
	for (int guard = 0; guard <= NUM_SCRIPT; ++guard)
	{
		if (++giant.seq_frame >= giant.script_count[giant.step])
		{
			giant.seq_frame = 0;
			if (++giant.loop >= giant_script[giant.step].loops)
			{
				giant.loop = 0;
				giant.step = (giant.step + 1) % NUM_SCRIPT;
			}
		}
		if (giant.script_count[giant.step] > 0)
			break;
	}
	Giant_StartFrame (giant.script_first[giant.step] + giant.seq_frame);
}

static void Giant_Playact (void)
{
	if (!giant_playact.value)
		return;
	for (int c = 0; c < svs.maxclients; ++c)
	{
		if (!svs.clients[c].active || !svs.clients[c].spawned)
			continue;
		edict_t *p = EDICT_NUM (c + 1);
		if (p->free || p->v.health <= 0)
			continue;
		p->v.items = (int)p->v.items | IT_SHOTGUN | IT_SUPER_SHOTGUN | IT_NAILGUN | IT_SUPER_NAILGUN | IT_GRENADE_LAUNCHER | IT_ROCKET_LAUNCHER | IT_LIGHTNING;
		p->v.ammo_shells = 100;
		p->v.ammo_nails = 200;
		p->v.ammo_rockets = 100;
		p->v.ammo_cells = 100;
		p->v.flags = (int)p->v.flags | FL_GODMODE;
	}
}

static void Titan_ReadDecks (qboolean restored)
{
	for (int n = svs.maxclients + 1; n < qcvm->num_edicts; ++n)
	{
		edict_t *e = EDICT_NUM (n);
		if (e->free || e->v.solid != SOLID_BSP || e->v.movetype != MOVETYPE_PUSH)
			continue;
		const char *name = PR_GetString (e->v.targetname);
		for (int i = 0; i < TITAN_DECKS; ++i)
		{
			if (strcmp (name, va ("titan_deck_%d", i)))
				continue;
			giant.decks[i].ent = e;
			if (restored)
				continue;
			VectorCopy (e->v.origin, giant.decks[i].home);
			vec3_t want;
			VectorCopy (e->v.origin, want);
			want[0] -= 135;
			want[2] += 75;
			giant.decks[i].vertex = Giant_ClosestVertex (0, want);
		}
	}
	if (restored)
		return;
	for (int n = svs.maxclients + 1; n < qcvm->num_edicts; ++n)
	{
		edict_t *e = EDICT_NUM (n);
		if (e->free || strcmp (PR_GetString (e->v.classname), "info_notnull"))
			continue;
		for (int i = 1; i < TITAN_DECKS; ++i)
			if (!strcmp (PR_GetString (e->v.targetname), va ("titan_mount_%d", i)))
				giant.decks[i].vertex = Giant_ClosestVertex (0, e->v.origin);
	}
}

static edict_t *Titan_Player (int slot)
{
	const client_t *cl = &svs.clients[slot];
	edict_t		   *player = cl->edict;
	if (!cl->active || !cl->spawned || !player || player->free || player->v.health <= 0 || player->v.deadflag)
		return NULL;
	return player;
}

static qboolean Titan_OnDeck (const edict_t *player, edict_t *deck)
{
	return deck && !deck->free && ((int)player->v.flags & FL_ONGROUND) && player->v.groundentity == EDICT_TO_PROG (deck);
}

static qboolean Titan_Message (int slot, int opcode, const char *message)
{
	sizebuf_t *msg = &svs.clients[slot].message;
	if (msg->cursize + strlen (message) + 2 > msg->maxsize)
		return false;
	MSG_WriteByte (msg, opcode);
	MSG_WriteString (msg, message);
	return true;
}

static int Titan_Phase (void)
{
	if (giant.weak[0].ent->v.health > WEAK_HEALTH || giant.weak[1].ent->v.health > WEAK_HEALTH)
		return 0;
	for (int phase = 1; phase <= 3; ++phase)
		if (giant.weak[phase + 1].ent->v.health > WEAK_HEALTH)
			return phase;
	return 4;
}

static qboolean Titan_DeckOccupied (int index)
{
	for (int c = 0; c < svs.maxclients; ++c)
	{
		edict_t *p = Titan_Player (c);
		if (p && Titan_OnDeck (p, giant.decks[index].ent))
			return true;
	}
	return false;
}

static void Titan_WeakPoints (int phase)
{
	const qboolean exposed = phase == 0 || (phase < 4 && Titan_DeckOccupied (titan_gate_decks[phase]));
	for (int i = 0; i < NUM_WEAK; ++i)
	{
		edict_t		  *e = giant.weak[i].ent;
		const qboolean live = e->v.health > WEAK_HEALTH;
		const qboolean open = live && exposed && phase == (i < 2 ? 0 : i - 1);
		if (!live && e->v.modelindex)
		{
			vec3_t up = {0, 0, 8};
			SV_StartParticle (e->v.origin, up, 144, 96);
			SV_StartSound (e, NULL, 0, "hknight/pain1.wav", 255, 0.45f);
		}
		e->v.modelindex = live ? SV_ModelIndex (TITAN_LOCK) : 0;
		e->v.model = live ? PR_SetEngineString (TITAN_LOCK) : 0;
		e->v.skin = open ? 0 : 1;
		e->v.solid = open ? SOLID_BBOX : SOLID_NOT;
		e->v.takedamage = open ? 1 : 0;
		e->v.effects = open ? EF_BRIGHTLIGHT : 0;
		VectorCopy (giant.world[giant.weak[i].vert], e->v.origin);
		e->v.origin[0] += 50.f;
		SV_LinkEdict (e, false);
	}
}

static void Titan_MoveDecks (void)
{
	if (host_frametime <= 0)
		return;
	for (int i = 1; i < TITAN_DECKS; ++i)
	{
		edict_t *deck = giant.decks[i].ent;
		if (!deck || deck->free)
			continue;
		// Standard brush pushers carry the riders. Keep deck tilt at zero and
		// limit the travel to keep the launch routes clear during a strike.
		vec3_t	  rest, delta, ideal;
		const int v = giant.decks[i].vertex;
		Giant_PoseVert (0, v, rest);
		VectorAdd (rest, giant.ent->v.origin, rest);
		VectorSubtract (giant.world[v], rest, delta);
		for (int a = 0; a < 3; ++a)
			ideal[a] = giant.decks[i].home[a] + CLAMP (-20.f, delta[a], 20.f);
		VectorSubtract (ideal, deck->v.origin, delta);
		const float length = VectorNormalize (delta);
		const float speed = q_min (140.f, length / (float)host_frametime);
		VectorScale (delta, speed, deck->v.velocity);
	}
}

static void Titan_Launch (edict_t *player, int phase)
{
	for (int i = 0; i < TITAN_DECKS - 1; ++i)
	{
		edict_t *deck = giant.decks[i].ent, *next = giant.decks[i + 1].ent;
		if (phase < titan_lift_phases[i] || !Titan_OnDeck (player, deck) || !next || next->free)
			continue;
		vec3_t delta;
		VectorSubtract (player->v.origin, deck->v.origin, delta);
		if (delta[0] < 36 || delta[0] > 154 || fabsf (delta[1]) > 64)
			continue;
		extern cvar_t sv_gravity;
		const float	  g = sv_gravity.value;
		if (!isfinite (g) || g <= 0)
			return;
		vec3_t landing;
		VectorCopy (next->v.origin, landing);
		// Land on the rear half, clear of the next launch tile during
		// both the descent and the short runout on the deck.
		landing[0] -= 95;
		landing[2] -= player->v.mins[2];
		VectorSubtract (landing, player->v.origin, delta);
		const float speed = sqrtf (2.f * g * (q_max (0.f, delta[2]) + 148.f));
		const float time = (speed + sqrtf (q_max (0.f, speed * speed - 2.f * g * delta[2]))) / g;
		VectorScale (delta, 1.f / (time + .16f), player->v.velocity);
		player->v.velocity[2] = speed;
		player->v.flags = (int)player->v.flags & ~FL_ONGROUND;
		player->v.groundentity = 0;
		SV_StartSound (deck, NULL, 0, "misc/r_tele1.wav", 210, 0.6f);
		vec3_t up = {0, 0, 14};
		SV_StartParticle (player->v.origin, up, 108, 35);
		return;
	}
}

static void Titan_Damage (edict_t *player, float damage)
{
	dfunction_t *f = ED_FindFunction ("T_Damage");
	if (!f || !player->v.takedamage)
		return;
	const int self = pr_global_struct->self, other = pr_global_struct->other;
	G_INT (OFS_PARM0) = EDICT_TO_PROG (player);
	G_INT (OFS_PARM1) = EDICT_TO_PROG (giant.ent);
	G_INT (OFS_PARM2) = EDICT_TO_PROG (giant.ent);
	G_FLOAT (OFS_PARM3) = damage;
	pr_global_struct->time = qcvm->time;
	PR_ExecuteProgram (f - qcvm->functions);
	pr_global_struct->self = self;
	pr_global_struct->other = other;
}

static float Titan_PulseRadius (const vec3_t center)
{
	return center[2] > 250.f ? 120.f : TITAN_ATTACK_RADIUS;
}

static void Titan_PulseRing (const vec3_t center, int color, int count)
{
	vec3_t		up = {0, 0, 9};
	const float radius = Titan_PulseRadius (center);
	for (int i = 0; i < 16; ++i)
	{
		const float angle = (float)(i * M_PI / 8.0);
		vec3_t		p = {center[0] + cosf (angle) * radius, center[1] + sinf (angle) * radius, center[2]};
		SV_StartParticle (p, up, color, count);
	}
}

static void Titan_Attack (int phase)
{
	edict_t	   *boss = giant.ent;
	const float now = (float)qcvm->time;
	// ltime, ideal_yaw and oldorigin are saved with the edict. They hold the
	// strike time, last strike time and fixed center of the warned blast.
	if (!boss->v.ltime)
	{
		int first = (int)now % svs.maxclients; // cycle the threatened player in co-op
		for (int i = 0; i < svs.maxclients; ++i)
		{
			const int c = (first + i) % svs.maxclients;
			edict_t	 *p = Titan_Player (c);
			if (!p)
				continue;
			VectorCopy (p->v.origin, boss->v.oldorigin);
			boss->v.oldorigin[2] += p->v.mins[2] + 6;
			boss->v.ltime = now + TITAN_ATTACK_WARNING;
			Titan_PulseRing (boss->v.oldorigin, 144, 10);
			SV_StartSound (boss, NULL, 0, "titan/charge.wav", 255, 0);
			Titan_Message (c, svc_centerprint, "Pulse incoming! Move outside the sparks.");
			break;
		}
		return;
	}
	if (now < boss->v.ltime)
	{
		if (now > boss->v.ltime - TITAN_ATTACK_WARNING && now >= giant.warning_ping)
		{
			Titan_PulseRing (boss->v.oldorigin, 144, 5);
			giant.warning_ping = now + .30f;
		}
		return;
	}
	Titan_PulseRing (boss->v.oldorigin, 144, 22);
	SV_StartSound (boss, NULL, 0, "titan/strike.wav", 255, 0);
	const float radius = Titan_PulseRadius (boss->v.oldorigin);
	for (int c = 0; c < svs.maxclients; ++c)
	{
		edict_t *p = Titan_Player (c);
		if (!p)
			continue;
		vec3_t d;
		VectorSubtract (p->v.origin, boss->v.oldorigin, d);
		if (fabsf (d[2]) < 120.f && d[0] * d[0] + d[1] * d[1] < radius * radius)
			Titan_Damage (p, 18.f + 4.f * phase);
	}
	boss->v.ideal_yaw = now;
	// Next strike winds up after several seconds of recovery.
	boss->v.ltime = 0;
}

static void Titan_Animate (int phase)
{
	edict_t *boss = giant.ent;
	int		 frame;
	if (phase == 4)
		frame = giant.titan_frames[3] + CLAMP (0, (int)((qcvm->time - boss->v.ltime) / .45), 3);
	else if (boss->v.ltime > 0)
		frame = giant.titan_frames[1] + CLAMP (0, (int)((qcvm->time - boss->v.ltime + TITAN_ATTACK_WARNING) / .63), 2);
	else if (qcvm->time - boss->v.ideal_yaw < 1.35 && boss->v.ideal_yaw > 0)
		frame = giant.titan_frames[2] + CLAMP (0, (int)((qcvm->time - boss->v.ideal_yaw) / .45), 2);
	else
		frame = giant.titan_frames[0] + (int)(qcvm->time / .65) % 4;
	if (frame != giant.frame)
		Giant_StartFrame (frame);
}

static void Titan_ShowLifts (int phase)
{
	if (phase == 4 || qcvm->time < giant.next_pad_fx)
		return;
	giant.next_pad_fx = qcvm->time + .28f;
	for (int i = 0; i < TITAN_DECKS - 1; ++i)
	{
		if (phase < titan_lift_phases[i])
			continue;
		edict_t *deck = giant.decks[i].ent;
		vec3_t	 glow, up = {0, 0, 14};
		VectorCopy (deck->v.origin, glow);
		glow[0] += 87;
		glow[2] += 18;
		SV_StartParticle (glow, up, 108, 7);
	}
}

static void Titan_Frame (void)
{
	edict_t	 *boss = giant.ent;
	const int phase = Titan_Phase ();
	if (phase == 4 && boss->v.health > 0)
	{
		boss->v.health = -1;
		boss->v.ltime = qcvm->time;
		SV_StartSound (boss, NULL, 0, "titan/strike.wav", 255, 0);
		Con_Printf ("Glacier Titan defeated\n");
	}
	else if (phase < 4 && (boss->v.ltime > 0 || qcvm->time > boss->v.ideal_yaw + 7 - phase * .65))
		Titan_Attack (phase);
	Titan_Animate (phase);
	SV_LinkEdict (boss, false);
	giant.world_time = -1;
	Giant_UpdateWorld ();
	Titan_MoveDecks ();
	Titan_WeakPoints (phase);
	Titan_ShowLifts (phase);
	for (int c = 0; c < svs.maxclients; ++c)
	{
		edict_t *p = Titan_Player (c);
		if (!p)
		{
			giant.orders[c] = 0;
			continue;
		}
		if (phase < 4)
		{
			p->v.items = (int)p->v.items | IT_SUPER_SHOTGUN;
			p->v.ammo_shells = q_max (p->v.ammo_shells, 24);
			Titan_Launch (p, phase);
		}
		// Let the collapse play before the finale text takes over the screen.
		if (phase == 4 && qcvm->time < boss->v.ltime + 2.5)
			continue;
		if (giant.orders[c] == phase + 1)
			continue;
		const char *message = phase < 4 ? titan_orders[phase] : "THE GLACIER TITAN HAS FALLEN\n\nThe way out of the ice is clear.";
		if (Titan_Message (c, phase == 4 ? svc_finale : svc_centerprint, message))
			giant.orders[c] = phase + 1;
	}
}

/* Before any entity thinks in a server frame: advance the animation and move the body. */
void SV_Giant_Frame (void)
{
	if (!SV_Giant_Active ())
		return;
	if (giant.finale)
	{
		Titan_Frame ();
		return;
	}
	const float dt = (float)host_frametime;
	// frames change a tick early, as SV_RunThink fires them, so its own think never runs
	if (qcvm->time + host_frametime >= giant.change_time + giant.duration)
		Giant_NextFrame ();
	if (giant_script[giant.step].walks && giant_walk.value && giant_circle.value > 1)
	{
		const float speed = giant_stride.value * giant.size_ratio * giant_rate.value;
		giant.theta += speed * dt / giant_circle.value;
	}
	Giant_Place ();
	SV_LinkEdict (giant.ent, false);
	giant.world_time = -1;
	Giant_UpdateWorld ();
	Giant_UpdateWeakPoints ();
	Giant_Playact ();
}

void SV_Giant_NewMap (void)
{
	Giant_Free ();
}

/* After the map's entities spawn: maps named giant* get the giant. */
void SV_Giant_PlaceEntities (void)
{
	if (strncmp (sv.name, "giant", 5))
		return;
	giant.finale = !strcmp (sv.name, TITAN_MAP);
	const char *model = giant.finale ? TITAN_MODEL : GIANT_MODEL;
	if (!Giant_LoadModel (model))
		return;
	if (giant.finale)
	{
		static const char *const prefixes[] = {"stand", "charge", "strike", "fall"};
		static const int		 lengths[] = {4, 3, 3, 4};
		for (int i = 0; i < countof (prefixes); ++i)
		{
			int count;
			giant.titan_frames[i] = Giant_FindFrames (prefixes[i], &count);
			if (count != lengths[i])
				Host_Error ("Glacier Titan: invalid %s animation", prefixes[i]);
		}
		Titan_ReadDecks (false);
		for (int i = 0; i < TITAN_DECKS; ++i)
			if (!giant.decks[i].ent)
				Host_Error ("Glacier Titan: deck %d is missing", i);
		SV_Precache_Sound ("titan/charge.wav");
		SV_Precache_Sound ("titan/strike.wav");
		SV_Precache_Sound ("misc/r_tele1.wav");
	}
	for (int i = 0; i < NUM_SCRIPT; ++i)
		giant.script_first[i] = Giant_FindFrames (giant_script[i].prefix, &giant.script_count[i]);
	float lo = 1e9f, hi = -1e9f, foot = 1e9f;
	for (int f = 0; f < giant.numframes; ++f)
		for (int v = 0; v < giant.numverts; ++v)
		{
			vec3_t p;
			Giant_PoseVert (f, v, p);
			lo = q_min (lo, p[2]);
			hi = q_max (hi, p[2]);
			if (f == q_max (0, giant.script_first[0]))
				foot = q_min (foot, p[2]);
		}
	giant.foot = foot;
	giant.size_ratio = (hi - lo) / STOCK_HEIGHT;

	SV_Precache_Model (model);
	SV_Precache_Model (giant.finale ? TITAN_LOCK : WEAK_MODEL);
	SV_Precache_Sound ("hknight/pain1.wav");
	SV_Workshop_Precache (); // the grapple, on a map with no cave

	// the floor under the map's middle
	const float *mn = qcvm->worldmodel->mins, *mx = qcvm->worldmodel->maxs;
	giant.center[0] = (mn[0] + mx[0]) * 0.5f;
	giant.center[1] = (mn[1] + mx[1]) * 0.5f;
	vec3_t	top = {giant.center[0], giant.center[1], mx[2] - 64}, bottom = {giant.center[0], giant.center[1], mn[2]};
	trace_t tr = SV_Move (top, vec3_origin, vec3_origin, bottom, MOVE_NOMONSTERS, NULL);
	giant.floor_z = tr.fraction < 1 ? tr.endpos[2] : 0;

	edict_t *e = ED_Alloc ();
	e->v.classname = PR_SetEngineString (giant.finale ? "glacier_titan" : "giant");
	e->v.model = PR_SetEngineString (model);
	e->v.modelindex = SV_ModelIndex (model);
	e->v.movetype = MOVETYPE_STEP;
	e->v.flags = FL_FLY; // no gravity from the step physics
	e->v.solid = SOLID_NOT;
	e->v.health = giant.finale ? 1 : 0;
	dfunction_t *null_think = ED_FindFunction ("SUB_Null");
	e->v.think = null_think ? (func_t)(null_think - qcvm->functions) : 0;
	e->v.mins[0] = e->v.mins[1] = -64 * giant.size_ratio;
	e->v.mins[2] = lo;
	e->v.maxs[0] = e->v.maxs[1] = 64 * giant.size_ratio;
	e->v.maxs[2] = hi;
	VectorSubtract (e->v.maxs, e->v.mins, e->v.size);
	giant.ent = e;
	giant.active = true;
	giant.step = giant.loop = giant.seq_frame = 0;
	giant.frame = giant.prev_frame = q_max (0, giant.script_first[0]);
	Giant_StartFrame (giant.frame);
	Giant_Place ();
	SV_LinkEdict (e, false);
	giant.world_time = -1;
	Giant_UpdateWorld ();
	Giant_SpawnWeakPoints ();
	if (giant.finale)
		Titan_WeakPoints (0);
	else
		Giant_UpdateWeakPoints ();
	Con_Printf (
		"giant: %.0f units tall (%.0fx), %d frames, %d triangles, %d weak points\n", hi - lo, giant.size_ratio, giant.numframes, giant.numtris, NUM_WEAK);
}

/* Save slots may move when a co-op save is loaded with a different client
 * limit. The arena determines the bind pose; the save owns the edicts. */
void SV_Giant_RestoreFinale (void)
{
	if (!giant.finale || !giant.active)
		return;
	giant.ent = NULL;
	for (int i = 0; i < TITAN_DECKS; ++i)
		giant.decks[i].ent = NULL;
	for (int i = 0; i < NUM_WEAK; ++i)
		giant.weak[i].ent = NULL;
	Titan_ReadDecks (true);
	for (int n = svs.maxclients + 1; n < qcvm->num_edicts; ++n)
	{
		edict_t *e = EDICT_NUM (n);
		if (e->free)
			continue;
		const char *classname = PR_GetString (e->v.classname);
		if (!strcmp (classname, "glacier_titan"))
			giant.ent = e;
		else if (!strcmp (classname, "giant_weakpoint"))
			for (int i = 0; i < NUM_WEAK; ++i)
				if (!strcmp (PR_GetString (e->v.targetname), titan_lock_tags[i]))
					giant.weak[i].ent = e;
	}
	giant.active = giant.ent != NULL;
	for (int i = 0; i < TITAN_DECKS; ++i)
		giant.active = giant.active && giant.decks[i].ent != NULL;
	for (int i = 0; i < NUM_WEAK; ++i)
		giant.active = giant.active && giant.weak[i].ent != NULL;
	if (!giant.active)
	{
		Con_Printf ("Glacier Titan: save is missing encounter entities\n");
		return;
	}
	giant.frame = giant.prev_frame = CLAMP (0, (int)giant.ent->v.frame, giant.numframes - 1);
	giant.change_time = qcvm->time;
	giant.world_time = -1;
	giant.warning_ping = giant.next_pad_fx = 0;
	memset (giant.orders, 0, sizeof (giant.orders));
}

/*
The grapple's ray against the giant's triangles as they are drawn now. Returns 1 when it hits before
max_frac of the way from start to end, with where on which triangle.
*/
int SV_Giant_TraceRay (const float start[3], const float end[3], float max_frac, float *frac, giant_attach_t *at)
{
	if (!SV_Giant_Active ())
		return 0;
	Giant_UpdateWorld ();
	vec3_t dir;
	VectorSubtract (end, start, dir);
	float best = max_frac;
	int	  hit = 0;
	for (int t = 0; t < giant.numtris; ++t)
	{
		const float *v0 = giant.world[giant.tris[t * 3]], *v1 = giant.world[giant.tris[t * 3 + 1]], *v2 = giant.world[giant.tris[t * 3 + 2]];
		vec3_t		 e1, e2, pv, tv, qv;
		VectorSubtract (v1, v0, e1);
		VectorSubtract (v2, v0, e2);
		CrossProduct (dir, e2, pv);
		const float det = DotProduct (e1, pv);
		if (fabsf (det) < 1e-6f)
			continue;
		const float inv = 1.0f / det;
		VectorSubtract (start, v0, tv);
		const float u = DotProduct (tv, pv) * inv;
		if (u < 0 || u > 1)
			continue;
		CrossProduct (tv, e1, qv);
		const float v = DotProduct (dir, qv) * inv;
		if (v < 0 || u + v > 1)
			continue;
		const float f = DotProduct (e2, qv) * inv;
		if (f < 0 || f >= best)
			continue;
		vec3_t n;
		CrossProduct (e1, e2, n);
		best = f;
		hit = 1;
		at->tri = t;
		at->u = u;
		at->v = v;
		at->side = DotProduct (n, dir) < 0 ? 1.0f : -1.0f; // the face the hook came from
	}
	if (hit)
		*frac = best;
	return hit;
}

/* Where a caught hook is now: on its triangle, lifted off the face it struck. */
int SV_Giant_AttachPoint (const giant_attach_t *at, float out[3])
{
	if (!SV_Giant_Active () || at->tri < 0 || at->tri >= giant.numtris)
		return 0;
	Giant_UpdateWorld ();
	const float *v0 = giant.world[giant.tris[at->tri * 3]], *v1 = giant.world[giant.tris[at->tri * 3 + 1]], *v2 = giant.world[giant.tris[at->tri * 3 + 2]];
	vec3_t		 e1, e2, n;
	VectorSubtract (v1, v0, e1);
	VectorSubtract (v2, v0, e2);
	CrossProduct (e1, e2, n);
	VectorNormalize (n);
	for (int i = 0; i < 3; ++i)
		out[i] = v0[i] + e1[i] * at->u + e2[i] * at->v + n[i] * at->side * giant_hook_lift.value;
	return 1;
}

static void SV_Giant_Info_f (void)
{
	if (!sv.active)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	if (!sv.active || !SV_Giant_Active ())
	{
		Con_Printf ("giant: none on this map\n");
		goto done;
	}
	Con_Printf (
		"giant: frame %d (%s) step %d origin %.0f %.0f %.0f yaw %.0f hits %d\n", giant.frame, giant.names[giant.frame], giant.step, giant.ent->v.origin[0],
		giant.ent->v.origin[1], giant.ent->v.origin[2], giant.ent->v.angles[1], giant.total_hits);
	for (int w = 0; w < NUM_WEAK; ++w)
		if (giant.weak[w].ent)
			Con_Printf (
				"giant: weak %s at %.0f %.0f %.0f hits %d\n", giant.finale ? titan_names[w] : giant_weak_spots[w].name, giant.weak[w].ent->v.origin[0],
				giant.weak[w].ent->v.origin[1], giant.weak[w].ent->v.origin[2], giant.weak[w].hits);
	if (giant.finale)
	{
		Con_Printf ("titan: phase %d\n", Titan_Phase ());
		for (int i = 0; i < TITAN_DECKS; ++i)
		{
			const float *p = giant.decks[i].ent->v.origin;
			Con_Printf ("titan: deck %d at %.0f %.0f %.0f\n", i, p[0], p[1], p[2]);
		}
	}
done:
	PR_SwitchQCVM (NULL);
}

/* giant_aim <weak point number | -1 for the chest>: turns player 1 to face it (for tests and pictures). */
static void SV_Giant_Aim_f (void)
{
	if (!sv.active)
		return;
	PR_SwitchQCVM (&sv.qcvm);
	if (!sv.active || !SV_Giant_Active () || svs.maxclients < 1)
		goto done;
	const int w = Cmd_Argc () > 1 ? atoi (Cmd_Argv (1)) : -1;
	vec3_t	  target;
	if (w >= 0 && w < NUM_WEAK && giant.weak[w].ent)
		VectorCopy (giant.weak[w].ent->v.origin, target);
	else
	{
		VectorCopy (giant.ent->v.origin, target);
		target[2] += giant.ent->v.mins[2] + 0.6f * (giant.ent->v.maxs[2] - giant.ent->v.mins[2]);
	}
	edict_t *p = EDICT_NUM (1);
	vec3_t	 eye, d, ang;
	VectorAdd (p->v.origin, p->v.view_ofs, eye);
	VectorSubtract (target, eye, d);
	VectorAngles (d, NULL, ang);
	client_t *client = &svs.clients[0];
	if (!client->active || !client->spawned || client->message.cursize + 7 > client->message.maxsize)
		goto done;
	// Send the view angles directly. Player physics rewrites the model's
	// pitch before fixangle is serialized.
	if (cls.state == ca_connected && cl.viewentity == 1)
		V_StopPitchDrift ();
	MSG_WriteByte (&client->message, svc_setangle);
	for (int axis = 0; axis < 3; ++axis)
		MSG_WriteAngle (&client->message, ang[axis], sv.protocolflags);
	Con_Printf ("giant: aimed at %.0f %.0f %.0f\n", target[0], target[1], target[2]);
done:
	PR_SwitchQCVM (NULL);
}

void SV_Giant_Init (void)
{
	Cvar_RegisterVariable (&giant_rate);
	Cvar_RegisterVariable (&giant_circle);
	Cvar_RegisterVariable (&giant_stride);
	Cvar_RegisterVariable (&giant_walk);
	Cvar_RegisterVariable (&giant_weak_scale);
	Cvar_RegisterVariable (&giant_playact);
	Cvar_RegisterVariable (&giant_hook_lift);
	Cmd_AddCommand ("giant_info", SV_Giant_Info_f);
	Cmd_AddCommand ("giant_aim", SV_Giant_Aim_f);
}
