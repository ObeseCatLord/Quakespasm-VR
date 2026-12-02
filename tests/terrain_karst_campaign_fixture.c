#include "terrain.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int relief_blocks_view (const terrain_t *terrain, const int a[3], const int b[3])
{
	int from[3], to[3];
	Terrain_KarstSlicesPoint (terrain, a, from);
	Terrain_KarstSlicesPoint (terrain, b, to);
	const float start[3] = {terrain->origin[0] + from[0], terrain->origin[1] + from[1], terrain->origin[2] + from[2]};
	const float end[3] = {terrain->origin[0] + to[0], terrain->origin[1] + to[1], terrain->origin[2] + to[2]};
	const float point[3] = {0};
	terrain_hit_t hit;
	return Terrain_TraceBox (terrain, start, point, point, end, &hit) && !hit.startsolid &&
		hit.fraction > 0.01f && hit.fraction < 0.99f;
}

static int verify_campaign (unsigned seed, int slices, unsigned features)
{
	const int32_t origin[3] = {-1792, -1792, -1024}, size[3] = {7, 7, 4};
	terrain_t *terrain = Terrain_Create (origin, size, seed);
	int anchors[KARST_CAMPAIGN_ANCHORS][3], stand[KARST_CAMPAIGN_ANCHORS];
	if (slices >= 3)
	{
		terrain_karst_layout_t layout;
		if (slices == 5)
		{
			Terrain_KarstGlacierLayout (terrain, features, &layout);
			Terrain_GenerateKarstGlacier (terrain, terrain_relief_defaults, features);
		}
		else
		{
			Terrain_KarstFullLayout (terrain, features, &layout);
			Terrain_GenerateKarstVaults (terrain, terrain_relief_defaults, features, slices == 4 ? terrain_vault_defaults : NULL);
		}
		for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
			Terrain_KarstSlicesPoint (terrain, layout.point[i], anchors[i]);
	}
	else if (slices)
	{
		Terrain_GenerateKarstSlices (terrain, slices == 2 ? terrain_relief_defaults : NULL);
		for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
		{
			int offset[3];
			Terrain_KarstSlicesAnchor (i, offset);
			Terrain_KarstSlicesPoint (terrain, offset, anchors[i]);
		}
	}
	else
	{
		Terrain_GenerateKarstCampaign (terrain);
		Terrain_KarstCampaignAnchors (terrain, anchors);
	}
	terrain_nav_t nav;
	Terrain_NavInit (&nav, terrain);
	Terrain_NavRefreshAll (&nav, terrain);
	uint16_t *dist = malloc (nav.count * sizeof (*dist));
	int result = 1;

	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
	{
		const float feet[3] = {origin[0] + anchors[i][0], origin[1] + anchors[i][1], origin[2] + anchors[i][2] + 8};
		stand[i] = Terrain_NavFindStand (&nav, 0, feet, 1, 1);
		if (stand[i] < 0 && !(slices >= 3 && i == KARST_RIM))
		{
			fprintf (stderr, "seed %u: anchor %d lacks a standing cell\n", seed, i);
			goto done;
		}
	}
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
	{
		if (slices >= 3 && i == KARST_RIM)
			continue; // Recipe 5's high shelf is an optional tool route.
		Terrain_NavFlood (&nav, 0, &stand[i], 1, dist);
		for (int j = 0; j < KARST_CAMPAIGN_ANCHORS; ++j)
			if (!(slices >= 3 && j == KARST_RIM) && dist[stand[j]] == TERRAIN_NAV_FAR)
			{
				fprintf (stderr, "seed %u: anchor %d cannot reach %d\n", seed, i, j);
				goto done;
			}
	}
	if (slices == 2)
	{
		const int approach[] = {-1195,-580,-190}, around_bend[] = {-950,-920,-190};
		const int behind_block[] = {-600,-1030,-194}, enemy[] = {-463,-957,-194};
		if (!relief_blocks_view (terrain, approach, around_bend) || !relief_blocks_view (terrain, behind_block, enemy))
		{
			fprintf (stderr, "seed %u: open sightline across the bend or ice block\n", seed);
			goto done;
		}
	}
	printf ("seed %u: all %d anchors connected, hash %016" PRIx64 "\n", seed, KARST_CAMPAIGN_ANCHORS - (slices >= 3), Terrain_Hash (terrain));
	result = 0;

done:
	free (dist);
	Terrain_NavFree (&nav);
	Terrain_Free (terrain);
	return result;
}

int main (int argc, char **argv)
{
	const int slices = argc > 1 && !strcmp (argv[1], "--glacier") ? 5 :
		argc > 1 && !strcmp (argv[1], "--vaults") ? 4 :
		argc > 1 && !strcmp (argv[1], "--full") ? 3 :
		argc > 1 && !strcmp (argv[1], "--relief") ? 2 : argc > 1 && !strcmp (argv[1], "--slices");
	const char *mask = getenv ("KARST_TEST_FEATURES");
	const unsigned features = mask ? (unsigned)strtoul (mask, NULL, 10) : KARST_FULL_ALL;
	const int first = slices ? 2 : 1;
	if (argc == first)
		return verify_campaign (1, slices, features);
	for (int i = first; i < argc; ++i)
		if (verify_campaign ((unsigned)strtoul (argv[i], NULL, 10), slices, features))
			return 1;
	return 0;
}
