/*
 * Giant: a spike for Shadow of the Colossus-scale bosses. On maps named giant*, the engine spawns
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

#define GIANT_MODEL	 "progs/giant_hknight.mdl"
#define WEAK_MODEL	 "progs/lavaball.mdl"
#define WEAK_HEALTH	 1000000.0f
#define STOCK_HEIGHT 102.76f // hknight.mdl, lowest to highest vertex over all its frames
#define MAX_WEAK	 8

static cvar_t giant_rate = {"giant_rate", "2", CVAR_NONE};		   // animation frames a second (the stock knight plays 10)
static cvar_t giant_circle = {"giant_circle", "4500", CVAR_NONE};  // radius of the circle it walks round the map's middle
static cvar_t giant_stride = {"giant_stride", "3.5", CVAR_NONE};   // stock knight units walked per walk frame
static cvar_t giant_walk = {"giant_walk", "1", CVAR_NONE};		   // 0: walks on the spot
static cvar_t giant_weak_scale = {"giant_weak_scale", "12", CVAR_NONE}; // weak point sphere scale (lavaball is ~10 units across)
static cvar_t giant_playact = {"giant_playact", "1", CVAR_NONE};  // every weapon, endless ammo and god mode on giant maps
static cvar_t giant_hook_lift = {"giant_hook_lift", "48", CVAR_NONE}; // the caught hook sits this far off the triangle

// The loop it plays: a name prefix from the model's frame names, how many times, and whether it walks.
static const struct
{
	const char *prefix;
	int			loops;
	qboolean	walks;
} giant_script[] = {
	{"stand", 2, false}, {"walk", 3, true},	 {"w_attack", 1, false}, {"stand", 1, false}, {"walk", 2, true},
	{"smash", 1, false}, {"magicc", 1, false}, {"walk", 2, true},	 {"slice", 1, false}, {"char_a", 1, true},
};
#define NUM_SCRIPT (int)countof (giant_script)

// Weak points: a spot in the stand1 pose given as a fraction of its box (x forward, y left, z up); the
// nearest vertex carries it.
static const struct
{
	const char *name;
	float		at[3];
} giant_weak_spots[] = {
	{"nape", {0.25f, 0.5f, 0.92f}},
	{"spine", {0.0f, 0.5f, 0.65f}},
	{"left calf", {0.25f, 1.0f, 0.12f}},
	{"right calf", {0.25f, 0.0f, 0.12f}},
	{"sword hand", {1.0f, 0.15f, 0.55f}},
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
	// the model, as the file has it
	int		 numverts, numtris, numframes;
	float	 scale[3], scale_origin[3];
	byte	*poses; // numframes * numverts * 4 (x, y, z, normal index)
	int		*tris;	// numtris * 3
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

int SV_Giant_Active (void)
{
	return giant.active && giant.ent && !giant.ent->free;
}

static qboolean Giant_LoadModel (void)
{
	int	  len;
	byte *buf = COM_LoadFile (GIANT_MODEL, NULL);
	len = (int)com_filesize;
	if (!buf)
	{
		Con_Printf ("giant: %s is missing; run tools/giant/build_giant.py\n", GIANT_MODEL);
		return false;
	}
	byte *p = buf, *end = buf + len;
	if (len < 84 || memcmp (buf, "IDPO", 4) || LittleLong (*(int *)(buf + 4)) != 6)
		goto bad;
	for (int i = 0; i < 3; ++i)
	{
		giant.scale[i] = LittleFloat (*(float *)(buf + 8 + 4 * i));
		giant.scale_origin[i] = LittleFloat (*(float *)(buf + 20 + 4 * i));
	}
	const int nskins = LittleLong (*(int *)(buf + 48)), skinw = LittleLong (*(int *)(buf + 52)), skinh = LittleLong (*(int *)(buf + 56));
	giant.numverts = LittleLong (*(int *)(buf + 60));
	giant.numtris = LittleLong (*(int *)(buf + 64));
	giant.numframes = LittleLong (*(int *)(buf + 68));
	p = buf + 84;
	for (int s = 0; s < nskins; ++s)
	{
		if (p + 4 > end || LittleLong (*(int *)p) != 0)
			goto bad; // skin groups: not needed for the knight
		p += 4 + skinw * skinh;
	}
	p += giant.numverts * 12; // texture coordinates
	if (p + giant.numtris * 16 > end)
		goto bad;
	giant.tris = malloc (sizeof (int) * 3 * giant.numtris);
	for (int t = 0; t < giant.numtris; ++t)
		for (int k = 0; k < 3; ++k)
			giant.tris[t * 3 + k] = LittleLong (*(int *)(p + t * 16 + 4 + k * 4));
	p += giant.numtris * 16;
	giant.poses = malloc (giant.numframes * giant.numverts * 4);
	giant.names = malloc (sizeof (*giant.names) * giant.numframes);
	for (int f = 0; f < giant.numframes; ++f)
	{
		if (p + 4 + 8 + 16 + giant.numverts * 4 > end || LittleLong (*(int *)p) != 0)
			goto bad; // frame groups: not needed for the knight
		p += 4 + 8;
		memcpy (giant.names[f], p, 16);
		giant.names[f][15] = 0;
		p += 16;
		memcpy (giant.poses + f * giant.numverts * 4, p, giant.numverts * 4);
		p += giant.numverts * 4;
	}
	for (int t = 0; t < giant.numtris * 3; ++t)
		if (giant.tris[t] < 0 || giant.tris[t] >= giant.numverts)
			goto bad;
	Mem_Free (buf);
	giant.world = malloc (sizeof (vec3_t) * giant.numverts);
	return true;
bad:
	Con_Printf ("giant: can't read %s\n", GIANT_MODEL);
	Mem_Free (buf);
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
	const float r = giant_circle.value;
	giant.ent->v.origin[0] = giant.center[0] + r * cosf (giant.theta);
	giant.ent->v.origin[1] = giant.center[1] + r * sinf (giant.theta);
	giant.ent->v.origin[2] = giant.floor_z - giant.foot;
	giant.ent->v.angles[1] = giant.theta * (float)(180.0 / M_PI) + 90.0f; // walking anticlockwise round the middle
}

static void Giant_SpawnWeakPoints (void)
{
	vec3_t mins = {1e9f, 1e9f, 1e9f}, maxs = {-1e9f, -1e9f, -1e9f}, v;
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
	const float r = 5.0f * giant_weak_scale.value;
	for (int w = 0; w < NUM_WEAK && w < MAX_WEAK; ++w)
	{
		vec3_t want;
		for (int k = 0; k < 3; ++k)
			want[k] = mins[k] + (maxs[k] - mins[k]) * giant_weak_spots[w].at[k];
		float best = 1e30f;
		int	  bv = 0;
		for (int i = 0; i < giant.numverts; ++i)
		{
			Giant_PoseVert (stand, i, v);
			vec3_t d;
			VectorSubtract (v, want, d);
			if (DotProduct (d, d) < best)
			{
				best = DotProduct (d, d);
				bv = i;
			}
		}
		edict_t *e = ED_Alloc ();
		e->v.classname = PR_SetEngineString ("giant_weakpoint");
		e->v.model = PR_SetEngineString (WEAK_MODEL);
		e->v.modelindex = SV_ModelIndex (WEAK_MODEL);
		e->v.movetype = MOVETYPE_NONE;
		e->v.solid = SOLID_BBOX;
		e->v.takedamage = 1; // DAMAGE_YES
		e->v.health = e->v.max_health = WEAK_HEALTH;
		e->v.effects = EF_BRIGHTLIGHT;
		for (int k = 0; k < 3; ++k)
		{
			e->v.mins[k] = -r;
			e->v.maxs[k] = r;
			e->v.size[k] = 2 * r;
		}
		eval_t *val = GetEdictFieldValue (e, qcvm->extfields.scale);
		if (val)
			val->_float = giant_weak_scale.value;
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
				MSG_WriteString (&cl->message, va ("%s struck for %d\n%d hits there, %d in all", giant_weak_spots[w].name, (int)dmg, wp->hits, giant.total_hits));
			}
		}
	}
}

static void Giant_StartFrame (int frame)
{
	giant.prev_frame = giant.frame;
	giant.frame = frame;
	giant.change_time = qcvm->time;
	giant.duration = 1.0 / q_max (0.05f, giant_rate.value);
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
		p->v.items = (int)p->v.items | IT_SHOTGUN | IT_SUPER_SHOTGUN | IT_NAILGUN | IT_SUPER_NAILGUN | IT_GRENADE_LAUNCHER | IT_ROCKET_LAUNCHER |
					 IT_LIGHTNING;
		p->v.ammo_shells = 100;
		p->v.ammo_nails = 200;
		p->v.ammo_rockets = 100;
		p->v.ammo_cells = 100;
		p->v.flags = (int)p->v.flags | FL_GODMODE;
	}
}

/* Before any entity thinks in a server frame: advance the animation and move the body. */
void SV_Giant_Frame (void)
{
	if (!SV_Giant_Active ())
		return;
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
	if (!Giant_LoadModel ())
		return;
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

	SV_Precache_Model (GIANT_MODEL);
	SV_Precache_Model (WEAK_MODEL);
	SV_Precache_Sound ("hknight/pain1.wav");
	SV_Workshop_Precache (); // the grapple, on a map with no cave

	// the floor under the map's middle
	const float *mn = qcvm->worldmodel->mins, *mx = qcvm->worldmodel->maxs;
	giant.center[0] = (mn[0] + mx[0]) * 0.5f;
	giant.center[1] = (mn[1] + mx[1]) * 0.5f;
	vec3_t top = {giant.center[0], giant.center[1], mx[2] - 64}, bottom = {giant.center[0], giant.center[1], mn[2]};
	trace_t tr = SV_Move (top, vec3_origin, vec3_origin, bottom, MOVE_NOMONSTERS, NULL);
	giant.floor_z = tr.fraction < 1 ? tr.endpos[2] : 0;

	edict_t *e = ED_Alloc ();
	e->v.classname = PR_SetEngineString ("giant");
	e->v.model = PR_SetEngineString (GIANT_MODEL);
	e->v.modelindex = SV_ModelIndex (GIANT_MODEL);
	e->v.movetype = MOVETYPE_STEP;
	e->v.flags = FL_FLY; // no gravity from the step physics
	e->v.solid = SOLID_NOT;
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
	Giant_UpdateWeakPoints ();
	Con_Printf ("giant: %.0f units tall (%.0fx), %d frames, %d triangles, %d weak points\n", hi - lo, giant.size_ratio, giant.numframes, giant.numtris,
				NUM_WEAK);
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
	Con_Printf ("giant: frame %d (%s) step %d origin %.0f %.0f %.0f yaw %.0f hits %d\n", giant.frame, giant.names[giant.frame], giant.step,
				giant.ent->v.origin[0], giant.ent->v.origin[1], giant.ent->v.origin[2], giant.ent->v.angles[1], giant.total_hits);
	for (int w = 0; w < NUM_WEAK; ++w)
		if (giant.weak[w].ent)
			Con_Printf ("giant: weak %s at %.0f %.0f %.0f hits %d\n", giant_weak_spots[w].name, giant.weak[w].ent->v.origin[0],
						giant.weak[w].ent->v.origin[1], giant.weak[w].ent->v.origin[2], giant.weak[w].hits);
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
	VectorCopy (ang, p->v.angles);
	VectorCopy (ang, p->v.v_angle);
	p->v.fixangle = 1;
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
