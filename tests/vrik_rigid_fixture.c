/* Bone-length check for the tracked VRIK body: the canonical Ranger solve
 * (R_VRIKBuildRangerPalette) and the retarget onto a body of other
 * proportions must keep every bone at its bind length for any head and hand
 * targets, including ones out of reach. Prints the posed/bind ratio range of
 * each case and fails when a bone stretches or shrinks by more than 1%. */
#include "r_avatar.h"
#include "r_vrik.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Engine symbols r_vrik.c and mathlib.c reference but this check never uses. */
qboolean Mod_GetMD5Skeleton (const qmodel_t *mod, md5_skeleton_view_t *out)
{
	(void)mod; (void)out;
	return false;
}

void Sys_Error (const char *error, ...)
{
	fprintf (stderr, "Sys_Error: %s\n", error);
	abort ();
}

#define JOINTS 19

static const char *const names[JOINTS] = {
	"Hip", "Spine1", "Spine2", "Neck", "Head",
	"Shoulder_L", "UpperArm_L", "LowerArm_L", "Hand_L",
	"Shoulder_R", "UpperArm_R", "LowerArm_R", "Hand_R",
	"UpperLeg_L", "LowerLeg_L", "Foot_L", "UpperLeg_R", "LowerLeg_R", "Foot_R"};
static const int parents[JOINTS] = {-1, 0, 1, 2, 3, 2, 5, 6, 7, 2, 9, 10, 11, 0, 13, 14, 0, 16, 17};
/* Model space: x forward, y left, z up; arms hang, legs straight. */
static const float ranger_origin[JOINTS][3] = {
	{0, 0, 0}, {0, 0, 5}, {0, 0, 10}, {0, 0, 16}, {0, 0, 19},
	{0, 3, 15}, {0, 6, 15}, {0, 6, 6}, {0, 6, -1},
	{0, -3, 15}, {0, -6, 15}, {0, -6, 6}, {0, -6, -1},
	{0, 3, -1}, {0, 3, -11}, {0, 3, -21}, {0, -3, -1}, {0, -3, -11}, {0, -3, -21}};

static const int segments[][2] = {
	{0, 1}, {1, 2}, {2, 3}, {3, 4}, {5, 6}, {9, 10}, {6, 7}, {10, 11},
	{7, 8}, {11, 12}, {0, 13}, {0, 16}, {13, 14}, {16, 17}, {14, 15}, {17, 18}};

typedef struct
{
	md5_skeleton_joint_t joints[JOINTS];
	float poses[JOINTS][12];
	md5_skeleton_view_t view;
} body_t;

static int failures;

static void build (body_t *b, float arm, float leg, float torso)
{
	memset (b, 0, sizeof (*b));
	for (int i = 0; i < JOINTS; ++i)
	{
		float o[3];
		memcpy (o, ranger_origin[i], sizeof (o));
		if (i >= 6 && i <= 8) o[2] = 15 + (o[2] - 15) * arm;
		if (i >= 10 && i <= 12) o[2] = 15 + (o[2] - 15) * arm;
		if (i >= 14) { o[0] *= leg; o[2] = -1 + (o[2] + 1) * leg; }
		if (i >= 1 && i <= 12) o[2] *= torso;
		snprintf (b->joints[i].name, sizeof (b->joints[i].name), "%s", names[i]);
		b->joints[i].parent = parents[i];
		b->joints[i].poseparent = -1;
		b->joints[i].bind[0] = b->joints[i].bind[5] = b->joints[i].bind[10] = 1;
		b->joints[i].bind[3] = o[0];
		b->joints[i].bind[7] = o[1];
		b->joints[i].bind[11] = o[2];
		memcpy (b->poses[i], b->joints[i].bind, sizeof (b->poses[i]));
	}
	b->view.joints = b->joints;
	b->view.absolute_poses = (const float (*)[12])b->poses;
	b->view.joint_count = JOINTS;
	b->view.pose_count = 1;
	b->view.from_rerelease = false;
}

static float distance (const float *a, const float *b)
{
	const float d[3] = {a[3] - b[3], a[7] - b[7], a[11] - b[11]};
	return sqrtf (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

static void check (const char *label, const body_t *b, const float (*palette)[12])
{
	float low = 1e9f, high = -1e9f;
	for (size_t s = 0; s < sizeof (segments) / sizeof (segments[0]); ++s)
	{
		const float r = distance (palette[segments[s][1]], palette[segments[s][0]]) /
			distance (b->joints[segments[s][1]].bind, b->joints[segments[s][0]].bind);
		low = fminf (low, r);
		high = fmaxf (high, r);
	}
	const int bad = !(low > 0.99f && high < 1.01f);
	failures += bad;
	printf ("%-44s posed/bind %.3f..%.3f%s\n", label, low, high, bad ? "  STRETCHED" : "");
}

int main (void)
{
	static const float heads[][2] = {{0, 0}, {0, -10}, {0, 10}, {8, -6}, {0, -24}};
	static const float reaches[] = {0.5f, 1.0f, 1.5f};
	body_t ranger, generated;
	r_avatar_rig_t sr, tr;
	float source[JOINTS][12], target[JOINTS][12];
	char label[96];

	build (&ranger, 1.0f, 1.0f, 1.0f);
	/* A generated-rig-like body: same bone directions, other proportions. */
	build (&generated, 0.7f, 1.2f, 0.85f);
	if (!R_AvatarResolveRig (R_AvatarProfileForId (PLAYER_AVATAR_RANGER), &ranger.view, &sr) ||
		!R_AvatarResolveRig (R_AvatarProfileForId (PLAYER_AVATAR_RANGER), &generated.view, &tr))
	{
		printf ("rig resolution failed\n");
		return 1;
	}
	for (size_t h = 0; h < sizeof (heads) / sizeof (heads[0]); ++h)
		for (size_t r = 0; r < sizeof (reaches) / sizeof (reaches[0]); ++r)
		{
			lerpdata_t lerp;
			vrik_pose_t pose;
			r_vrik_palette_output_t out;
			const float reach = 16.0f * reaches[r];
			memset (&lerp, 0, sizeof (lerp));
			memset (&pose, 0, sizeof (pose));
			pose.flags = VRIK_FLAG_ACTIVE | VRIK_FLAG_HEAD_TRACKED |
				VRIK_FLAG_LEFT_HAND_TRACKED | VRIK_FLAG_RIGHT_HAND_TRACKED;
			pose.position[VRIK_TRACKER_HEAD][0] = heads[h][0];
			pose.position[VRIK_TRACKER_HEAD][2] = 19 + heads[h][1];
			/* Hands straight ahead of the shoulders at a fraction of reach. */
			pose.position[VRIK_TRACKER_LEFT_HAND][0] = reach;
			pose.position[VRIK_TRACKER_LEFT_HAND][1] = 6;
			pose.position[VRIK_TRACKER_LEFT_HAND][2] = 15;
			pose.position[VRIK_TRACKER_RIGHT_HAND][0] = reach * 0.7f;
			pose.position[VRIK_TRACKER_RIGHT_HAND][1] = -6 - reach * 0.7f;
			pose.position[VRIK_TRACKER_RIGHT_HAND][2] = 15;
			out.matrices = source;
			out.capacity = JOINTS;
			out.joint_count = 0;
			if (R_VRIKBuildRangerPalette (&ranger.view, &lerp, &pose, NULL, false, &out) !=
				R_VRIK_PALETTE_OK)
			{
				printf ("solve failed\n");
				return 1;
			}
			snprintf (label, sizeof (label), "solve head %+.0f,%+.0f hands %.1fx reach",
				heads[h][0], heads[h][1], reaches[r]);
			check (label, &ranger, (const float (*)[12])source);
			{
				/* Rigid must still reach: a lower or leaning head and an
				 * in-reach hand land on their targets. */
				const float head_error = hypotf (hypotf (source[4][3] - pose.position[0][0],
					source[4][7] - pose.position[0][1]), source[4][11] - pose.position[0][2]);
				const float hand_error = hypotf (hypotf (source[8][3] - pose.position[1][0],
					source[8][7] - pose.position[1][1]),
					source[8][11] - pose.position[1][2]);
				printf ("%-44s head off target %.2f, left hand %.2f\n", "", head_error, hand_error);
				if ((heads[h][1] <= 0 && heads[h][1] >= -10 && head_error > 1.0f) ||
					(reaches[r] < 1.0f && hand_error > 0.5f))
				{
					printf ("  target not reached\n");
					++failures;
				}
			}
			if (!R_AvatarRetargetPalette (&sr, &tr, (const float *)source, (float *)target))
			{
				printf ("retarget failed\n");
				return 1;
			}
			R_AvatarRefineBuiltinPaletteForFrame (&sr, &tr, true,
				(const float (*)[12])source, 0.0f, 0, target, JOINTS, NULL, NULL);
			snprintf (label, sizeof (label), "  retargeted onto other proportions");
			check (label, &generated, (const float (*)[12])target);
			{
				/* Residuals of the drawn body: feet stay planted, knees bend
				 * forward, and the head keeps the solved head orientation. */
				float foot = 0.0f, rotation = 0.0f;
				int knees_back = 0;
				for (int side = 0; side < 2; ++side)
				{
					const int upper = side ? 16 : 13;
					foot = fmaxf (foot, fabsf (target[upper + 2][11] -
						generated.joints[upper + 2].bind[11]));
					knees_back |= source[upper + 1][3] < source[upper][3] - 0.01f ||
						target[upper + 1][3] < target[upper][3] - 0.01f;
				}
				for (int row = 0; row < 3; ++row)
					for (int column = 0; column < 3; ++column)
						rotation = fmaxf (rotation, fabsf (target[4][row * 4 + column] -
							source[4][row * 4 + column]));
				printf ("%-44s feet off floor %.2f, head turn error %.3f%s\n", "",
					foot, rotation, knees_back ? ", knee bent backward" : "");
				if (foot > 0.25f || rotation > 0.01f || knees_back)
				{
					printf ("  drawn body residual too large\n");
					++failures;
				}
			}
		}
	if (failures)
	{
		printf ("vrik rigid fixture: %d cases stretched\n", failures);
		return 1;
	}
	printf ("vrik rigid fixture: ok\n");
	return 0;
}
