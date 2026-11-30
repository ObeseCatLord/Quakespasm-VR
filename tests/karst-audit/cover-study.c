// Paired offline experiments on the upper Karst gallery.
#define main karst_audit_main
#include "metrics.c"
#undef main

enum
{
	BASE,
	LOW,
	TALL,
	TERRACE,
	DECK,
	MIX,
	ONE,
	TWO,
	VARIANTS
};
static const char *names[] = {"base", "low", "tall", "terrace", "deck", "mix", "one", "two"};

typedef struct
{
	int x0, x1, y0, y1, bottom, top0, top1;
} Slab;
typedef struct
{
	unsigned visible, full, partial;
} Cover;

static void solid (terrain_t *t, Slab s)
{
	// Approximate signed distance to a planar-topped slab, in Quake units.
	int zmax = s.top0 > s.top1 ? s.top0 : s.top1;
	for (int z = (s.bottom - 32) / 16; z <= (zmax + 32) / 16; z++)
		for (int y = (s.y0 - 32) / 16; y <= (s.y1 + 32) / 16; y++)
			for (int x = (s.x0 - 32) / 16; x <= (s.x1 + 32) / 16; x++)
			{
				float u = fmaxf (0, fminf (1, (x * 16 - s.x0) / (float)(s.x1 - s.x0)));
				float ceiling = s.top0 + (s.top1 - s.top0) * u;
				float d = fmaxf (fmaxf (s.x0 - x * 16, x * 16 - s.x1), fmaxf (s.y0 - y * 16, y * 16 - s.y1));
				d = fmaxf (d, fmaxf (s.bottom - z * 16, z * 16 - ceiling));
				int stamp = fmaxf (-127, fminf (127, 2 * d));
				if (stamp < Terrain_Sample (t, x, y, z, NULL))
					Terrain_SetSample (t, x, y, z, stamp, TERRAIN_MAT_ROCK);
			}
}
static void shape (terrain_t *t, const int p[3], int v)
{
	int x = p[0], y = p[1], z = p[2];
	if (v == LOW || v == TALL || v == MIX || v == ONE || v == TWO)
	{
		static const int centers[3][2] = {{40, -62}, {166, -58}, {258, 47}};
		int				 height = v == TALL || v == MIX ? 104 : 52;
		int				 radius = 32;
		for (int i = 0; i < (v == ONE ? 1 : v == TWO ? 2 : 3); i++)
		{
			int cx = x + centers[i][0], cy = y + centers[i][1], h = v == MIX && i != 1 ? 52 : height;
			solid (t, (Slab){cx - radius, cx + radius, cy - radius, cy + radius, z - 16, z + h, z + h});
		}
	}
	if (v == TERRACE || v == DECK || v == MIX)
	{
		int north = y + 80, edge = y + 248, height = v == DECK ? 112 : 80;
		solid (t, (Slab){x - 48, x + 112, north, edge, z - 16, z, z + height});
		solid (t, (Slab){x + 112, x + 272, north, edge, v == DECK ? z + 88 : z - 16, z + height, z + height});
		solid (t, (Slab){x + 272, x + 448, north, edge, z - 16, z + height, z});
	}
}
static Cover observe (const terrain_t *t, const Point from)
{
	Cover c = {0};
	Point eye = {from[0], from[1], from[2] + 22};
	Point shelter[128];
	int	  n = 0;
	for (int i = 0; i < 16; i++)
	{
		double a = i * turn / 16;
		Point  p;
		memcpy (p, from, sizeof (Point));
		for (int j = 0; j < 8; j++)
		{
			if (!step (t, p, 16 * cos (a), 16 * sin (a), player_min, player_max))
				break;
			memcpy (shelter[n++], p, sizeof (Point));
		}
	}
	for (int i = 0; i < 16; i++)
	{
		double a = i * turn / 16;
		Point  src = {eye[0] + 256 * cos (a), eye[1] + 256 * sin (a), eye[2]};
		if (ray (t, eye, src) < 1)
			continue;
		c.visible |= 1u << i;
		for (int j = 0; j < n; j++)
		{
			Point head = {shelter[j][0], shelter[j][1], shelter[j][2] + 22};
			if (ray (t, src, shelter[j]) >= 1)
				continue;
			c.partial |= 1u << i;
			if (ray (t, src, head) < 1)
			{
				c.full |= 1u << i;
				break;
			}
		}
	}
	return c;
}

static int stand_at (const terrain_t *t, Point p, int x, int y, int start)
{
	p[0] = x;
	p[1] = y;
	p[2] = start;
	return floor_point (t, p, 192, player_min, player_max);
}

static int audit (unsigned seed, int variant)
{
	terrain_t *base = cave (seed), *alternate = cave (seed);
	int		   anchors[KARST_ANCHORS][3];
	Terrain_KarstAnchors (base, anchors);
	int *p = anchors[KARST_UPPER];
	shape (alternate, p, variant);
	int		 x0 = base->origin[0] + p[0], y0 = base->origin[1] + p[1], z0 = base->origin[2] + p[2];
	unsigned points = 0, paired = 0, old = 0, new = 0, partial = 0, screened = 0, total = 0, standing = 0, raised = 0, stacked = 0;
	for (int x = x0 - 128; x <= x0 + 480; x += 32)
		for (int y = y0 - 192; y <= y0 + 192; y += 32)
		{
			Point before, after, below;
			if (stand_at (alternate, after, x, y, z0 + 176))
			{
				standing++;
				if (after[2] > z0 + 24 + 48)
				{
					raised++;
					if (stand_at (alternate, below, x, y, z0 + 58) && after[2] - below[2] > 64)
						stacked++;
				}
			}
			if (!stand_at (base, before, x, y, z0 + 60) || !stand_at (alternate, after, x, y, z0 + 60) || fabsf (after[2] - before[2]) > 3)
				continue;
			points++;
			Cover	 a = observe (base, before), b = observe (alternate, after);
			unsigned common = a.visible & b.visible;
			paired += __builtin_popcount (common);
			old += __builtin_popcount (a.full & common);
			new += __builtin_popcount (b.full & common);
			partial += __builtin_popcount ((b.partial & ~b.full) & common);
			screened += __builtin_popcount (a.visible & ~b.visible);
			total += __builtin_popcount (a.visible);
		}

	// The deck should connect through walking ramps at both ends.
	// Floor-level reachability is measured separately using the walking grid.
	int ramp_ok = 0, overlook = 0, under_walk = 0;
	if (variant == TERRACE || variant == DECK || variant == MIX)
	{
		for (int side = 0; side < 2; side++)
		{
			int	  direction = side ? -1 : 1;
			int	  x = side ? x0 + 464 : x0 - 64;
			Point p;
			if (!stand_at (alternate, p, x, y0 + 144, z0 + 66))
				continue;
			int walked = 0;
			for (; walked < 20; walked++)
				if (!step (alternate, p, direction * 16, 0, player_min, player_max))
					break;
			ramp_ok += p[2] > z0 + 24 + 48;
		}
		for (int x = x0 + 112; x <= x0 + 256; x += 32)
		{
			Point upper, lower;
			if (!stand_at (alternate, upper, x, y0 + 144, z0 + 176) || !stand_at (alternate, lower, x, y0 - 32, z0 + 70))
				continue;
			if (upper[2] - lower[2] < 48)
				continue;
			upper[2] += 22;
			lower[2] += 22;
			overlook += ray (alternate, upper, lower) >= 1;
		}
		Point path;
		if (stand_at (alternate, path, x0 + 192, y0 + 32, z0 + 58))
		{
			for (int s = 0; s < 8; s++)
			{
				if (!step (alternate, path, 0, 16, player_min, player_max))
					break;
				if (path[1] >= y0 + 128)
					under_walk = 1;
			}
		}
	}
	printf (
		"%u,%s,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d,%d,%d\n", seed, names[variant], points, paired, old, new, partial, screened, total, standing, raised, stacked,
		ramp_ok, overlook, under_walk);
	Terrain_Free (alternate);
	Terrain_Free (base);
	return 0;
}
static void supplemental (unsigned seed, int variant, const char *mode)
{
	terrain_t *t = cave (seed);
	int		   anchors[KARST_ANCHORS][3];
	Terrain_KarstAnchors (t, anchors);
	int *upper = anchors[KARST_UPPER];
	shape (t, upper, variant);
	int x = t->origin[0] + upper[0], y = t->origin[1] + upper[1], z = t->origin[2] + upper[2];
	if (!strcmp (mode, "section"))
	{
		for (int h = 340; h >= -16; h -= 4)
		{
			for (int lateral = -224; lateral <= 256; lateral += 4)
			{
				Point p = {x + 192, y + lateral, z + h};
				putchar (Terrain_PointSolid (t, p) ? '#' : '.');
			}
			putchar ('\n');
		}
	}
	else if (!strcmp (mode, "actors"))
	{
		// Normal-skill upper roster at its original anchor offsets.
		const int offsets[][3] = {{336, 48, 16}, {108, -112, 16}, {216, 126, 32}, {360, -116, 16}};
		unsigned  clear = 0, refloor = 0;
		for (int i = 0; i < 4; i++)
		{
			int	  side = offsets[i][2];
			Point origin = {x + offsets[i][0], y + offsets[i][1], z + 25};
			Point mins = {-side, -side, -24}, maxs = {side, side, side == 32 ? 64 : 40};
			clear += !Terrain_BoxOverlaps (t, origin, mins, maxs);
			origin[2] = z + 164;
			refloor += floor_point (t, origin, 160, mins, maxs);
		}
		printf ("%u,%s,%u,%u\n", seed, names[variant], clear, refloor);
	}
	else if (!strcmp (mode, "routes"))
	{
		printf ("%s ", names[variant]);
		routes (t);
	}
	Terrain_Free (t);
}
int main (int argc, char **argv)
{
	if (argc >= 4 && !strcmp (argv[1], "section"))
	{
		supplemental ((unsigned)strtoul (argv[2], NULL, 10), atoi (argv[3]), argv[1]);
		return 0;
	}
	if (argc >= 3 && (!strcmp (argv[1], "actors") || !strcmp (argv[1], "routes")))
	{
		for (int i = 2; i < argc; i++)
			for (int v = 0; v < VARIANTS; v++)
				supplemental ((unsigned)strtoul (argv[i], NULL, 10), v, argv[1]);
		return 0;
	}
	puts (
		"seed,variant,paired_points,paired_directions,baseline_cover,new_cover,torso_only,screened,baseline_directions,standing_columns,raised_columns,stacked_"
		"columns,walkable_ramps,overlook_witnesses,underpass_walk");
	int from = 0;
	if (getenv ("KARST_COVER_SPARSE"))
		from = ONE;
	for (int i = 1; i < argc; i++)
		for (int v = from; v < VARIANTS; v++)
			audit ((unsigned)strtoul (argv[i], NULL, 10), v);
}
