/*
 * Client copy of the editable terrain (see sv_terrain.c, NETSYNC). The server sends the region's
 * parameters, the client generates the same cave from the seed, then replays the server's op log
 * as it arrives. Rendering and the client's player prediction use this copy, so a listen server's
 * own client and a remote one see the cave the same way.
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"

static int cl_terrain_ops_applied;

static void CL_Terrain_Free (void)
{
	R_Terrain_FinishMeshing ();
	if (terrain_client)
	{
		Terrain_Free (terrain_client);
		terrain_client = NULL;
		++terrain_client_epoch;
	}
	cl_terrain_ops_applied = 0;
}

void CL_Terrain_Clear (void)
{
	CL_Workshop_Clear ();
	CL_Terrain_Free ();
}

/*
//terrain_init <seed> <origin x y z> <size x y z> <ice> <walk_normal> [<arena floor height, -1 for a cave>]
//terrain_init none
*/
static void CL_Terrain_Init_f (void)
{
	// the workshop state was cleared with the server info; the server's workshop_flarecount can
	// come ahead of this line, so clearing it again here would lose it
	CL_Terrain_Free ();
	const int argc = Cmd_Argc ();
	if (argc != 10 && argc != 11 && argc != 12 && argc != 12 + RELIEF_PARAM_COUNT && argc != 13 + RELIEF_PARAM_COUNT && argc != 13 + RELIEF_PARAM_COUNT + VAULT_PARAM_COUNT)
	{
		CL_Workshop_Clear (); // "none": this map has no cave, or terrain_clear removed it
		return;
	}
	int32_t origin[3], size[3];
	for (int a = 0; a < 3; ++a)
	{
		origin[a] = atoi (Cmd_Argv (2 + a));
		size[a] = atoi (Cmd_Argv (5 + a));
		if (size[a] < 1 || size[a] > 12 || abs (origin[a]) > 65536)
		{
			Con_Warning ("terrain_init: bad region size from server\n");
			return;
		}
	}
	const uint32_t seed = (uint32_t)strtoul (Cmd_Argv (1), NULL, 10);
	const int recipe = argc >= 12 ? atoi (Cmd_Argv (10)) : 0;
	const qboolean vault = recipe == TERRAIN_KARST_VAULT_VERSION;
	const qboolean full = recipe >= TERRAIN_KARST_FULL_VERSION;
	const qboolean use_relief = recipe >= TERRAIN_KARST_RELIEF_VERSION;
	if ((argc >= 12 && (recipe < TERRAIN_KARST_VERSION || recipe > TERRAIN_KARST_GLACIER_VERSION)) ||
		(use_relief != (argc == (full ? 13 : 12) + RELIEF_PARAM_COUNT + (vault ? VAULT_PARAM_COUNT : 0))))
	{
		Con_Warning ("terrain_init: unsupported cave recipe %d or wrong parameter count\n", recipe);
		return;
	}
	int relief[RELIEF_PARAM_COUNT];
	if (use_relief)
		for (int i = 0; i < RELIEF_PARAM_COUNT; ++i)
		{
			const char *arg = Cmd_Argv (12 + i);
			char *end;
			const long value = strtol (arg, &end, 10);
			if (arg == end || *end || value < 0 || value > terrain_relief_max[i])
			{
				Con_Warning ("terrain_init: bad relief parameter %d\n", i);
				return;
			}
			relief[i] = (int)value;
		}
	unsigned features = 0;
	if (full)
	{
		const char *arg = Cmd_Argv (12 + RELIEF_PARAM_COUNT);
		char *end;
		const unsigned long value = strtoul (arg, &end, 10);
		if (arg == end || *end || value > KARST_FULL_ALL)
		{
			Con_Warning ("terrain_init: bad Karst feature mask\n");
			return;
		}
		features = (unsigned)value;
	}
	int vault_options[VAULT_PARAM_COUNT];
	if (vault)
		for (int i = 0; i < VAULT_PARAM_COUNT; ++i)
		{
			const char *arg = Cmd_Argv (13 + RELIEF_PARAM_COUNT + i);
			char *end;
			const long value = strtol (arg, &end, 10);
			if (arg == end || *end || value < 0 || value > VAULT_PARAM_MAX)
			{
				Con_Warning ("terrain_init: bad vault parameter %d\n", i);
				return;
			}
			vault_options[i] = (int)value;
		}
	terrain_t *t = Terrain_Create (origin, size, seed);
	const int arena_floor = argc == 11 ? atoi (Cmd_Argv (10)) : -1;
	if (arena_floor >= 0 && arena_floor <= size[2] * TERRAIN_CHUNK)
		Terrain_GenerateFlat (t, arena_floor); // a debug arena's flat floor
	else if (recipe == TERRAIN_KARST_GLACIER_VERSION)
		Terrain_GenerateKarstGlacier (t, relief, features);
	else if (full)
		Terrain_GenerateKarstVaults (t, relief, features, vault ? vault_options : NULL);
	else if (recipe >= TERRAIN_KARST_SLICES_VERSION)
		Terrain_GenerateKarstSlices (t, use_relief ? relief : NULL);
	else if (recipe == TERRAIN_KARST_CAMPAIGN_VERSION)
		Terrain_GenerateKarstCampaign (t);
	else if (recipe == TERRAIN_KARST_VERSION)
		Terrain_GenerateKarst (t);
	else
		Terrain_Generate (t);
	if (arena_floor < 0 && atoi (Cmd_Argv (8)))
		Terrain_GenerateIce (t);
	t->walk_normal = CLAMP (0.0f, (float)atof (Cmd_Argv (9)), 1.0f);
	if (recipe && Terrain_Hash (t) != strtoull (Cmd_Argv (11), NULL, 16))
	{
		Con_Warning ("terrain_init: cave recipe checksum mismatch\n");
		Terrain_Free (t);
		return;
	}
	terrain_client = t;
	++terrain_client_epoch;
}

static int HexNibble (char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

// What the server itself can produce: a known kind, a known material, the server's largest radius,
// a centre inside the region with room for that radius and the distance falloff past it (an op
// centred just outside still changes the samples near the edge).
static qboolean CL_Terrain_OpSane (const terrain_op_t *op)
{
	if (op->kind == TERRAIN_OP_DETACH)
	{
		// centre is a lattice sample, radius the island's sample cap (terrain_ice.c clamps it again)
		for (int a = 0; a < 3; ++a)
			if (op->center[a] < 0 || op->center[a] >= terrain_client->size[a] * TERRAIN_CHUNK)
				return false;
		return true;
	}
	if (op->kind == TERRAIN_OP_STAMP)
	{
		// radius is a brick id (an unknown one stamps nothing), centre the pose position in TERRAIN_SUB units
		for (int a = 0; a < 3; ++a)
		{
			const int32_t extent = terrain_client->size[a] * TERRAIN_CHUNK * TERRAIN_SUB;
			if (op->center[a] < -extent || op->center[a] > 2 * extent)
				return false;
		}
		return true;
	}
	if (op->kind > TERRAIN_OP_DISK || op->material >= TERRAIN_MAT_COUNT || op->radius > 512 * TERRAIN_SUB / TERRAIN_CELL ||
		op->thickness > 120 * TERRAIN_SUB / TERRAIN_CELL)
		return false;
	for (int a = 0; a < 3; ++a)
	{
		const int32_t extent = terrain_client->size[a] * TERRAIN_CHUNK * TERRAIN_SUB;
		const int32_t reach = (int32_t)op->radius + (int32_t)op->thickness + TERRAIN_SDF_MAX + TERRAIN_SUB;
		if (op->center[a] < -reach || op->center[a] > extent + reach)
			return false;
	}
	return true;
}

/*
//terrain_ops <index of the first op> <bytes per op> <ops as hex>
*/
static void CL_Terrain_Ops_f (void)
{
	if (!terrain_client || Cmd_Argc () != 4)
		return;
	const int	first = atoi (Cmd_Argv (1)), bytes = atoi (Cmd_Argv (2));
	const char *hex = Cmd_Argv (3);
	const int	len = (int)strlen (hex);
	if (bytes != TERRAIN_OP_BYTES || len % (bytes * 2))
	{
		Con_Warning ("terrain_ops: unknown op format from server\n");
		return;
	}
	if (first != cl_terrain_ops_applied)
	{
		Con_Warning ("terrain_ops: expected op %d, got %d; the cave may differ from the server's\n", cl_terrain_ops_applied, first);
		if (first < cl_terrain_ops_applied)
			return; // already have these
	}
	R_Terrain_FinishMeshing (); // workers may be reading the field
	for (int at = 0; at < len; at += bytes * 2)
	{
		uint8_t packed[TERRAIN_OP_BYTES];
		for (int b = 0; b < bytes; ++b)
		{
			const int hi = HexNibble (hex[at + b * 2]), lo = HexNibble (hex[at + b * 2 + 1]);
			if (hi < 0 || lo < 0)
				return;
			packed[b] = (uint8_t)(hi << 4 | lo);
		}
		terrain_op_t op;
		Terrain_OpUnpack (packed, &op);
		if (!CL_Terrain_OpSane (&op))
		{
			Con_Warning (
				"terrain_ops: op %d from the server is out of range (kind %d radius %d centre %d %d %d)\n", first + at / (bytes * 2), op.kind, op.radius,
				op.center[0], op.center[1], op.center[2]);
			continue;
		}
		Terrain_ApplyOp (terrain_client, &op);
	}
	cl_terrain_ops_applied = first + len / (bytes * 2);
}

/*
terrain_clhash
Prints the client copy's hash next to the server's, when this process runs both.
*/
static void CL_Terrain_Hash_f (void)
{
	Con_Printf (
		"terrain_clhash: client %016llx ops %d, server %016llx\n", terrain_client ? (unsigned long long)Terrain_Hash (terrain_client) : 0ull,
		cl_terrain_ops_applied, terrain_active ? (unsigned long long)Terrain_Hash (terrain_active) : 0ull);
}

static void CL_Karst_Result_f (void)
{
	if (Cmd_Argc () != 4 || cl.intermission != 1 || !terrain_client)
		return;
	int result[3];
	for (int i = 0; i < 3; ++i)
	{
		const char *arg = Cmd_Argv (1 + i);
		char *end;
		const long value = strtol (arg, &end, 10);
		if (arg == end || *end || value < 0 || value > 86400)
			return;
		result[i] = (int)value;
	}
	cl.completed_time = result[0];
	cl.stats[STAT_MONSTERS] = cl.statsf[STAT_MONSTERS] = result[1];
	cl.stats[STAT_TOTALMONSTERS] = cl.statsf[STAT_TOTALMONSTERS] = result[2];
}

void CL_Terrain_Init (void)
{
	Cmd_AddCommand_ServerCommand ("terrain_init", CL_Terrain_Init_f);
	Cmd_AddCommand_ServerCommand ("karst_result", CL_Karst_Result_f);
	Cmd_AddCommand_ServerCommand ("terrain_ops", CL_Terrain_Ops_f);
	Cmd_AddCommand ("terrain_clhash", CL_Terrain_Hash_f);
	CL_Workshop_Init ();
}
