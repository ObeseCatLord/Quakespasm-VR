#include "terrain.h"
#include <stdio.h>
#include <stdlib.h>
int main (void)
{
	const int32_t origin[3] = {-1792, -1792, -1024}, size[3] = {7, 7, 4};
	terrain_t	 *t = Terrain_Create (origin, size, 1);
	Terrain_GenerateKarst (t);
	int a[KARST_ANCHORS][3];
	Terrain_KarstAnchors (t, a);
	terrain_nav_t nav;
	Terrain_NavInit (&nav, t);
	Terrain_NavRefreshAll (&nav, t);
	uint16_t *dist = malloc (nav.count * sizeof (*dist));
	int		  stand[KARST_ANCHORS];
	for (int i = 0; i < KARST_ANCHORS; ++i)
	{
		float feet[3] = {origin[0] + a[i][0], origin[1] + a[i][1], origin[2] + a[i][2] + 8};
		stand[i] = Terrain_NavFindStand (&nav, 0, feet, 2, 4);
		if (stand[i] < 0)
			return 1;
	}
	for (int i = 0; i < KARST_ANCHORS; i++)
	{
		Terrain_NavFlood (&nav, 0, &stand[i], 1, dist);
		for (int j = 0; j < KARST_ANCHORS; j++)
		{
			printf ("%d -> %d: %u\n", i, j, dist[stand[j]]);
			if (dist[stand[j]] == UINT16_MAX)
				return 2;
		}
	}
	free (dist);
	Terrain_NavFree (&nav);
	Terrain_Free (t);
	return 0;
}
