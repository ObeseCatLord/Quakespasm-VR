// Standalone geometry and encounter audit for the Karst Survey recipe.
#include "terrain.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef float		Point[3];
static const Point	zero = {0, 0, 0}, player_min = {-16, -16, -24}, player_max = {16, 16, 32};
static const double turn = 6.2831853071795864769;

static float ray (const terrain_t *t, const Point src, const Point dst)
{
	terrain_hit_t hit;
	Terrain_TraceBox (t, src, zero, zero, dst, &hit);
	return hit.fraction;
}

static int floor_point (const terrain_t *t, Point p, float down, const Point mins, const Point maxs)
{
	Point		  end = {p[0], p[1], p[2] - down};
	terrain_hit_t hit;
	if (!Terrain_TraceBox (t, p, mins, maxs, end, &hit) || hit.startsolid || hit.normal[2] < .55)
		return 0;
	p[2] -= down * hit.fraction - .5f;
	return !Terrain_BoxOverlaps (t, p, mins, maxs);
}

static int step (const terrain_t *t, Point p, float dx, float dy, const Point mins, const Point maxs)
{
	for (int rise = 0; rise <= 18; rise += 18)
	{
		Point		  top = {p[0], p[1], p[2] + rise}, ahead = {p[0] + dx, p[1] + dy, p[2] + rise};
		terrain_hit_t hit;
		if (rise && Terrain_TraceBox (t, p, mins, maxs, top, &hit))
			continue;
		if (Terrain_TraceBox (t, top, mins, maxs, ahead, &hit))
			continue;
		if (!floor_point (t, ahead, rise + 18.5f, mins, maxs))
			continue;
		memcpy (p, ahead, sizeof (Point));
		return 1;
	}
	return 0;
}

static terrain_t *cave (unsigned seed)
{
	const int32_t orig[3] = {-1792, -1792, -1024}, size[3] = {7, 7, 4};
	terrain_t	 *t = Terrain_Create (orig, size, seed);
	Terrain_GenerateKarst (t);
	return t;
}

static int stand (const terrain_nav_t *nav, int cls, const Point p, float mins_z)
{
	Point feet = {p[0], p[1], p[2] + mins_z + 8};
	return Terrain_NavFindStand (nav, cls, feet, 1, 2);
}

static int compare_float (const void *a, const void *b)
{
	float x = *(const float *)a, y = *(const float *)b;
	return (x > y) - (x < y);
}
static float median (float *values, int n)
{
	if (!n)
		return NAN;
	qsort (values, n, sizeof (float), compare_float);
	return (values[(n - 1) / 2] + values[n / 2]) / 2;
}
static unsigned random_number (unsigned *state)
{
	*state ^= *state << 13;
	*state ^= *state >> 17;
	*state ^= *state << 5;
	return *state;
}

static size_t collect_floor (const terrain_t *t, Point samples[256])
{
	unsigned rng = 1977;
	size_t	 n = 0;
	for (int x = 24; x < t->size[0] * TERRAIN_CHUNK_UNITS; x += 48)
		for (int y = 24; y < t->size[1] * TERRAIN_CHUNK_UNITS; y += 48)
		{
			int run = 0;
			for (int z = 16; z < t->size[2] * TERRAIN_CHUNK_UNITS - 16; z += 16)
			{
				Point p = {t->origin[0] + x, t->origin[1] + y, t->origin[2] + z};
				if (Terrain_PointSolid (t, p))
				{
					run = 0;
					continue;
				}
				if (++run != 5)
					continue;
				if (!floor_point (t, p, 96, player_min, player_max))
					continue;
				size_t slot = n < 256 ? n : random_number (&rng) % (n + 1);
				if (slot < 256)
					memcpy (samples[slot], p, sizeof (Point));
				n++;
			}
		}
	return n;
}

static void metrics (const terrain_t *t)
{
	Point  samples[256];
	size_t floor_samples = collect_floor (t, samples);
	int	   n = floor_samples < 256 ? (int)floor_samples : 256;
	int	   n_corridor = 0, n_gallery = 0, long_rays = 0, threats = 0, hidden = 0;
	float  lengths[4096], corridor[256], gallery[256], gallery_height[256];
	for (int j = 0; j < n; j++)
	{
		float lengths_here[16];
		Point eye = {samples[j][0], samples[j][1], samples[j][2] + 22};
		for (int i = 0; i < 16; i++)
		{
			double a = i * turn / 16;
			Point  end = {eye[0] + 768 * cos (a), eye[1] + 768 * sin (a), eye[2]};
			float  distance = 768 * ray (t, eye, end);
			lengths[j * 16 + i] = lengths_here[i] = distance;
			long_rays += distance >= 768;
		}
		int	  cross = 0;
		float width = 1536;
		for (int i = 0; i < 8; i++)
			if (lengths_here[i] + lengths_here[i + 8] < width)
			{
				width = lengths_here[i] + lengths_here[i + 8];
				cross = i;
			}
		int	  axis = (cross + 4) % 8;
		float along = lengths_here[axis] + lengths_here[axis + 8];
		if (width <= 160 && along >= 256 && along >= 2.5f * width)
			corridor[n_corridor++] = width;
		if (width < 256)
			continue;
		Point up = {eye[0], eye[1], eye[2] + 768}, down = {eye[0], eye[1], eye[2] - 768};
		gallery_height[n_gallery] = 768 * (ray (t, eye, up) + ray (t, eye, down));
		gallery[n_gallery++] = width;

		Point shelters[128];
		int	  count = 0;
		for (int i = 0; i < 16; i++)
		{
			double a = i * turn / 16;
			Point  p;
			memcpy (p, samples[j], sizeof (Point));
			for (int move = 0; move < 8; move++)
			{
				if (!step (t, p, 16 * cos (a), 16 * sin (a), player_min, player_max))
					break;
				memcpy (shelters[count++], p, sizeof (Point));
			}
		}
		for (int i = 0; i < 16; i++)
		{
			if (lengths_here[i] <= 256)
				continue;
			threats++;
			double a = i * turn / 16;
			Point  source = {eye[0] + 256 * cos (a), eye[1] + 256 * sin (a), eye[2]};
			for (int k = 0; k < count; k++)
			{
				Point head = {shelters[k][0], shelters[k][1], shelters[k][2] + 22};
				if (ray (t, source, head) < 1 && ray (t, source, shelters[k]) < 1)
				{
					hidden++;
					break;
				}
			}
		}
	}
	printf (
		"M,%u,%zu,%d,%.3f,%.5f,%.4f,%.3f,%.4f,%.3f,%.3f,%.4f\n", t->seed, floor_samples * 48 * 48, n, median (lengths, n * 16), long_rays / (16.0 * n),
		n_corridor / (double)n, median (corridor, n_corridor), n_gallery / (double)n, median (gallery, n_gallery), median (gallery_height, n_gallery),
		threats ? hidden / (double)threats : NAN);
}

static void spawns (const terrain_t *t)
{
	terrain_nav_t nav;
	Terrain_NavInit (&nav, t);
	Terrain_NavRefreshAll (&nav, t);
	uint16_t *distance = malloc (nav.count * sizeof (*distance));
	Point	  origin, mins, maxs;
	int		  id, kind;
	char	  name[80];
	int		  seed = -1;
	while (scanf (
			   "%d%d%79s%f%f%f%f%f%f%f%f%f", &id, &kind, name, &origin[0], &origin[1], &origin[2], &mins[0], &mins[1], &mins[2], &maxs[0], &maxs[1],
			   &maxs[2]) == 12)
	{
		if (kind == 1)
		{
			seed = stand (&nav, 0, origin, mins[2]);
			Terrain_NavFlood (&nav, 0, &seed, seed >= 0, distance);
		}
		int	  cell = stand (&nav, 0, origin, kind == 2 ? mins[2] : kind == 4 ? 0 : -24);
		int	  route = cell < 0 || seed < 0 ? -1 : distance[cell];
		Point floated = {origin[0], origin[1], origin[2] + 1};
		int	  overlap = Terrain_BoxOverlaps (t, floated, mins, maxs);
		int	  moves = 0, visible = 0;
		if (kind == 1 || kind == 2)
			for (int i = 0; i < 16; i++)
			{
				Point p;
				memcpy (p, floated, sizeof (Point));
				double a = i * turn / 16;
				if (step (t, p, 16 * cos (a), 16 * sin (a), mins, maxs))
					moves++;
			}
		if (kind == 4 && (!strncmp (name, "weapon_", 7) || !strncmp (name, "item_", 5)))
		{
			// Quake expands FL_ITEM triggers by 15 units on each horizontal side.
			// Look for a supported standing hull within that linked trigger.
			for (int dx = -40; dx <= 40; dx += 8)
				for (int dy = -40; dy <= 40; dy += 8)
				{
					Point viewer = {origin[0] + dx, origin[1] + dy, origin[2] + 54};
					if (!floor_point (t, viewer, 90, player_min, player_max))
						continue;
					int attached = stand (&nav, 0, viewer, -24);
					if (attached < 0 || seed < 0 || distance[attached] == TERRAIN_NAV_FAR)
						continue;
					int touch = 1;
					for (int axis = 0; axis < 3; axis++)
					{
						int expansion = axis < 2 ? 15 : 0;
						if (viewer[axis] + player_max[axis] < origin[axis] + mins[axis] - expansion ||
							viewer[axis] + player_min[axis] > origin[axis] + maxs[axis] + expansion)
							touch = 0;
					}
					visible += touch;
				}
		}
		if (kind == 2)
		{
			Point eye = {origin[0], origin[1], origin[2] + 18};
			for (int i = 0; i < nav.count; i++)
			{
				if (seed < 0 || distance[i] == TERRAIN_NAV_FAR)
					continue;
				Point viewer;
				Terrain_NavCellCenter (&nav, i, viewer);
				viewer[2] += 34;
				if (!floor_point (t, viewer, 64, player_min, player_max))
					continue;
				viewer[2] += 22;
				const double range = hypot (hypot (viewer[0] - eye[0], viewer[1] - eye[1]), viewer[2] - eye[2]);
				if (range < 96 || range > 768)
					continue;
				if (ray (t, viewer, eye) >= 1)
					visible++;
			}
		}
		printf ("S,%u,%d,%d,%s,%d,%d,%d,%d\n", t->seed, id, kind, name, route, overlap, moves, visible);
	}
	free (distance);
	Terrain_NavFree (&nav);
}

static void routes (const terrain_t *t)
{
	terrain_nav_t nav;
	Terrain_NavInit (&nav, t);
	Terrain_NavRefreshAll (&nav, t);
	uint16_t *dist = malloc (nav.count * sizeof (*dist));
	uint8_t	 *original = malloc (nav.count);
	memcpy (original, nav.flags, nav.count);
	int anchors[KARST_ANCHORS][3], cells[KARST_ANCHORS];
	Terrain_KarstAnchors (t, anchors);
	for (int i = 0; i < KARST_ANCHORS; i++)
	{
		Point feet = {t->origin[0] + anchors[i][0], t->origin[1] + anchors[i][1], t->origin[2] + anchors[i][2] + 8};
		cells[i] = Terrain_NavFindStand (&nav, 0, feet, 2, 4);
	}
	for (int variant = 0; variant < 3; variant++)
	{
		// Keep both galleries and cut the west fork or east link at an x plane.
		for (int i = 0; i < nav.count; i++)
		{
			float x = t->origin[0] + ((i % nav.dim[0]) + .5f) * TERRAIN_NAV_CELL;
			int	  cut = (variant == 1 && x < -320) || (variant == 2 && x > 544);
			nav.flags[i] = cut ? 0 : original[i];
		}
		int missing = 0;
		int first = variant == 0 ? 0 : KARST_LOWER;
		int last = variant == 0 ? KARST_ANCHORS : KARST_UPPER + 1;
		for (int i = first; i < last; i++)
		{
			Terrain_NavFlood (&nav, 0, &cells[i], cells[i] >= 0, dist);
			for (int j = first; j < last; j++)
				if (cells[j] < 0 || dist[cells[j]] == TERRAIN_NAV_FAR)
					missing++;
		}
		printf ("R,%u,%d,%d\n", t->seed, variant, missing);
	}
	free (dist);
	free (original);
	Terrain_NavFree (&nav);
}

int main (int argc, char **argv)
{
	if (argc < 3)
		return 2;
	for (int i = 2; i < argc; i++)
	{
		terrain_t *t = cave ((unsigned)strtoul (argv[i], NULL, 10));
		if (!strcmp (argv[1], "spawns"))
			spawns (t);
		else if (!strcmp (argv[1], "metrics"))
			metrics (t);
		else if (!strcmp (argv[1], "routes"))
			routes (t);
		else
			return 2;
		Terrain_Free (t);
	}
	return 0;
}
