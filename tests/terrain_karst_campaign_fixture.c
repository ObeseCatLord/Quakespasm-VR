#include "terrain.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int verify_campaign (unsigned seed, int slices)
{
	const int32_t origin[3] = {-1792, -1792, -1024}, size[3] = {7, 7, 4};
	terrain_t *terrain = Terrain_Create (origin, size, seed);
	int anchors[KARST_CAMPAIGN_ANCHORS][3], stand[KARST_CAMPAIGN_ANCHORS];
	if (slices)
	{
		Terrain_GenerateKarstSlices (terrain);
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
		if (stand[i] < 0)
		{
			fprintf (stderr, "seed %u: anchor %d lacks a standing cell\n", seed, i);
			goto done;
		}
	}
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
	{
		Terrain_NavFlood (&nav, 0, &stand[i], 1, dist);
		for (int j = 0; j < KARST_CAMPAIGN_ANCHORS; ++j)
			if (dist[stand[j]] == TERRAIN_NAV_FAR)
			{
				fprintf (stderr, "seed %u: anchor %d cannot reach %d\n", seed, i, j);
				goto done;
			}
	}
	printf ("seed %u: all %d anchors connected, hash %016" PRIx64 "\n", seed, KARST_CAMPAIGN_ANCHORS, Terrain_Hash (terrain));
	result = 0;

done:
	free (dist);
	Terrain_NavFree (&nav);
	Terrain_Free (terrain);
	return result;
}

int main (int argc, char **argv)
{
	const int slices = argc > 1 && !strcmp (argv[1], "--slices");
	const int first = slices ? 2 : 1;
	if (argc == first)
		return verify_campaign (1, slices);
	for (int i = first; i < argc; ++i)
		if (verify_campaign ((unsigned)strtoul (argv[i], NULL, 10), slices))
			return 1;
	return 0;
}
