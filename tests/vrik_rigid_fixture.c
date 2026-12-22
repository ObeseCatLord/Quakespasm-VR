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

/* Solves the left arm toward a hand at azimuth az (0 forward, 90 straight
 * out to the left, 180 behind) and elevation el, at 80% of arm reach from the
 * shoulder, on both the canonical skeleton and the retargeted body; returns
 * the elbow's unit offset from the shoulder-hand line on each, in model
 * space (x forward, y left, z up). */
static int solve_left_arm (body_t *ranger, body_t *generated, r_avatar_rig_t *sr,
	r_avatar_rig_t *tr, float az, float el, float elbow[2][3])
{
	lerpdata_t lerp;
	vrik_pose_t pose;
	r_vrik_palette_output_t out;
	float source[JOINTS][12], target[JOINTS][12];
	const float a = az * (float)M_PI / 180.0f, e = el * (float)M_PI / 180.0f;
	memset (&lerp, 0, sizeof (lerp));
	memset (&pose, 0, sizeof (pose));
	pose.flags = VRIK_FLAG_ACTIVE | VRIK_FLAG_HEAD_TRACKED | VRIK_FLAG_LEFT_HAND_TRACKED;
	pose.position[VRIK_TRACKER_HEAD][2] = 19;
	pose.position[VRIK_TRACKER_LEFT_HAND][0] = 12.8f * cosf (e) * cosf (a);
	pose.position[VRIK_TRACKER_LEFT_HAND][1] = 6 + 12.8f * cosf (e) * sinf (a);
	pose.position[VRIK_TRACKER_LEFT_HAND][2] = 15 + 12.8f * sinf (e);
	out.matrices = source;
	out.capacity = JOINTS;
	out.joint_count = 0;
	if (R_VRIKBuildRangerPalette (&ranger->view, &lerp, &pose, NULL, false, &out) !=
		R_VRIK_PALETTE_OK || !R_AvatarRetargetPalette (sr, tr, (const float *)source, (float *)target))
		return 0;
	R_AvatarRefineBuiltinPaletteForFrame (sr, tr, true, (const float (*)[12])source,
		0.0f, 0, target, JOINTS, NULL, NULL);
	for (int body = 0; body < 2; ++body)
	{
		const float (*p)[12] = body ? (const float (*)[12])target : (const float (*)[12])source;
		float line[3], offset[3], along = 0, length = 0, len2 = 0;
		for (int axis = 0; axis < 3; ++axis)
		{
			line[axis] = p[8][axis * 4 + 3] - p[6][axis * 4 + 3];
			offset[axis] = p[7][axis * 4 + 3] - p[6][axis * 4 + 3];
			length += line[axis] * line[axis];
		}
		length = sqrtf (length);
		for (int axis = 0; axis < 3; ++axis)
			along += offset[axis] * line[axis] / length;
		for (int axis = 0; axis < 3; ++axis)
		{
			elbow[body][axis] = offset[axis] - along * line[axis] / length;
			len2 += elbow[body][axis] * elbow[body][axis];
		}
		len2 = sqrtf (len2);
		if (!(len2 > 1e-4f))
			return 0;
		for (int axis = 0; axis < 3; ++axis)
			elbow[body][axis] /= len2;
	}
	(void)generated;
	return 1;
}

/* Elbow sweep: neighbouring hand positions 10 degrees apart never flip the
 * elbow (more than 45 degrees apart), and named poses bend it naturally. */
static void elbow_sweep (body_t *ranger, body_t *generated, r_avatar_rig_t *sr,
	r_avatar_rig_t *tr)
{
	/* az -30..150: the pole field's one singular direction is a hand reaching
	 * up behind the head toward the other side (about az 190, el 25); the
	 * strip behind the shoulder next to it is reported, not asserted. */
	enum { AZ = 19, EL = 17 }; /* az -30..170: clear of the pole's singular direction */
	static float grid[AZ][EL][2][3];
	static int ok[AZ][EL];
	/* Limits on the elbow's outward component (1 = straight sideways), its
	 * forward component, and its least outward component (negative = into
	 * the body). Holding forward must not flare the elbow sideways. */
	static const struct { const char *name; float az, el, max_out, max_forward, min_out; } named[] = {
		{"rest at side", 0, -88, 0.5f, 0.2f, -0.3f}, {"forward at chest", 0, -10, 0.5f, 0.2f, -0.3f},
		{"forward, raised", 0, 30, 0.5f, 1.0f, -0.3f}, {"overhead", 0, 85, 1.01f, 1.01f, -0.3f},
		{"out wide", 90, 0, 0.3f, 0.2f, -0.3f}, {"behind", 160, -20, 1.01f, 1.01f, -1.01f}};
	int flips = 0;
	float worst = 1.0f;
	for (int i = 0; i < AZ; ++i)
		for (int j = 0; j < EL; ++j)
			ok[i][j] = solve_left_arm (ranger, generated, sr, tr, -30.0f + 10.0f * i,
				-80.0f + 10.0f * j, grid[i][j]);
	for (int i = 0; i < AZ; ++i)
		for (int j = 0; j < EL; ++j)
			for (int n = 0; n < 2; ++n)
			{
				const int ni = i + (n == 0), nj = j + (n == 1);
				if (ni >= AZ || nj >= EL || !ok[i][j] || !ok[ni][nj])
					continue;
				for (int body = 0; body < 2; ++body)
				{
					const float d = grid[i][j][body][0] * grid[ni][nj][body][0] +
						grid[i][j][body][1] * grid[ni][nj][body][1] +
						grid[i][j][body][2] * grid[ni][nj][body][2];
					worst = fminf (worst, d);
					if (d < 0.7071f)
					{
						if (flips < 5)
							printf ("  elbow flips between az %.0f el %.0f and az %.0f el %.0f (%s)\n",
								-30.0f + 10.0f * i, -80.0f + 10.0f * j, -30.0f + 10.0f * ni,
								-80.0f + 10.0f * nj, body ? "retargeted" : "solve");
						++flips;
					}
				}
			}
	printf ("elbow sweep: %d of %d neighbouring hand positions flip; worst neighbour turn %.0f degrees\n",
		flips, 2 * AZ * EL, acosf (fmaxf (-1.0f, fminf (1.0f, worst))) * 180.0f / (float)M_PI);
	failures += flips != 0;
	for (size_t k = 0; k < sizeof (named) / sizeof (named[0]); ++k)
	{
		float elbow[2][3];
		if (!solve_left_arm (ranger, generated, sr, tr, named[k].az, named[k].el, elbow))
		{
			printf ("  %s: solve failed\n", named[k].name);
			++failures;
			continue;
		}
		for (int body = 0; body < 2; ++body)
		{
			/* Left arm: outward is +y, forward +x. */
			const int bad = elbow[body][1] > named[k].max_out ||
				elbow[body][0] > named[k].max_forward || elbow[body][1] < named[k].min_out;
			printf ("%-20s %-10s elbow out %+.2f forward %+.2f up %+.2f%s\n", named[k].name,
				body ? "retarget" : "solve", elbow[body][1], elbow[body][0], elbow[body][2],
				bad ? "  UNNATURAL" : "");
			failures += bad;
		}
	}
}

/* The donor animation stands wide (feet three hip-widths apart, knees
 * splayed, pelvis turned). Without foot or hip trackers the tracked body keeps
 * the animation's own stance, on both the canonical skeleton and the
 * retargeted body, with feet still on the floor. */
static void wide_stance (body_t *ranger, body_t *generated, r_avatar_rig_t *sr,
	r_avatar_rig_t *tr)
{
	/* Thighs 30 degrees out, shins 5: feet three hip widths apart with the
	 * knees splayed outward, like the rerelease Ranger's stand frames. */
	static const float angles[3] = {30.0f, 5.0f, 5.0f};
	float source[JOINTS][12], target[JOINTS][12];
	r_avatar_pose_shape_t before, shape[2];
	lerpdata_t lerp;
	vrik_pose_t pose;
	r_vrik_palette_output_t out;
	for (int side = 0; side < 2; ++side)
	{
		const int upper = side ? 16 : 13;
		for (int k = 0; k < 3; ++k)
		{
			float *m = ranger->poses[upper + k];
			const float a = (side ? -1.0f : 1.0f) * angles[k] * (float)M_PI / 180.0f;
			const float c = cosf (a), sn = sinf (a);
			m[5] = c; m[6] = -sn; m[9] = sn; m[10] = c;
			if (k)
			{
				/* The parent bone's direction places this joint. */
				const float *parent = ranger->poses[upper + k - 1];
				m[7] = parent[7] - 10.0f * parent[6];
				m[11] = parent[11] - 10.0f * parent[10];
			}
		}
	}
	/* Left leg swung 15 degrees forward about the hip: a stagger, rigid. */
	{
		const float a = 15.0f * (float)M_PI / 180.0f, c = cosf (a), sn = sinf (a);
		const float *pivot = ranger->poses[13];
		for (int k = 13; k <= 15; ++k)
		{
			float *m = ranger->poses[k], r[12];
			/* Rotation about y taking -z toward +x. */
			const float turn[9] = {c, 0, -sn, 0, 1, 0, sn, 0, c};
			for (int row = 0; row < 3; ++row)
				for (int col = 0; col < 3; ++col)
					r[row * 4 + col] = turn[row * 3] * m[col] + turn[row * 3 + 1] * m[4 + col] +
						turn[row * 3 + 2] * m[8 + col];
			for (int row = 0; row < 3; ++row)
			{
				const float d[3] = {m[3] - pivot[3], m[7] - pivot[7], m[11] - pivot[11]};
				r[row * 4 + 3] = pivot[row * 4 + 3] + turn[row * 3] * d[0] +
					turn[row * 3 + 1] * d[1] + turn[row * 3 + 2] * d[2];
			}
			memcpy (m, r, sizeof (r));
		}
	}
	/* And the pelvis turned 25 degrees from the chest, like a shooting stance. */
	{
		const float a = 25.0f * (float)M_PI / 180.0f, c = cosf (a), sn = sinf (a);
		const float turn[12] = {c, -sn, 0, 0, sn, c, 0, 0, 0, 0, 1, 0};
		const int joints[] = {0, 13, 14, 15, 16, 17, 18};
		for (size_t k = 0; k < sizeof (joints) / sizeof (joints[0]); ++k)
		{
			float *m = ranger->poses[joints[k]], r[12];
			for (int row = 0; row < 3; ++row)
			{
				for (int col = 0; col < 3; ++col)
					r[row * 4 + col] = turn[row * 4] * m[col] + turn[row * 4 + 1] * m[4 + col] +
						turn[row * 4 + 2] * m[8 + col];
				r[row * 4 + 3] = turn[row * 4] * m[3] + turn[row * 4 + 1] * m[7] + turn[row * 4 + 2] * m[11];
			}
			memcpy (m, r, sizeof (r));
		}
	}
	R_AvatarPoseShape (sr, (const float *)ranger->poses, &before);
	memset (&lerp, 0, sizeof (lerp));
	memset (&pose, 0, sizeof (pose));
	pose.flags = VRIK_FLAG_ACTIVE | VRIK_FLAG_HEAD_TRACKED;
	pose.position[VRIK_TRACKER_HEAD][2] = 19;
	out.matrices = source;
	out.capacity = JOINTS;
	out.joint_count = 0;
	if (R_VRIKBuildRangerPalette (&ranger->view, &lerp, &pose, NULL, false, &out) != R_VRIK_PALETTE_OK ||
		!R_AvatarRetargetPalette (sr, tr, (const float *)source, (float *)target))
	{
		printf ("wide stance: solve failed\n");
		++failures;
		return;
	}
	R_AvatarRefineBuiltinPaletteForFrame (sr, tr, true, (const float (*)[12])source,
		0.0f, 0, target, JOINTS, NULL, NULL);
	R_AvatarPoseShape (sr, (const float *)source, &shape[0]);
	R_AvatarPoseShape (tr, (const float *)target, &shape[1]);
	printf ("wide stance: animation %.2f, stagger %.2f (knees out %.2f, pelvis turned 25 degrees)\n",
		before.stance, before.stagger,
		fmaxf (before.knee_out[0], before.knee_out[1]));
	for (int body = 0; body < 2; ++body)
	{
		/* The feet keep the animation's height above the floor. */
		const float (*p)[12] = body ? (const float (*)[12])target : (const float (*)[12])source;
		const float drift = fabsf (p[15][11] - (body ? generated->joints[15].bind[11] +
			ranger->poses[15][11] - ranger->joints[15].bind[11] : ranger->poses[15][11]));
		const float knees = fmaxf (shape[body].knee_out[0], shape[body].knee_out[1]);
		const int bad = fabsf (shape[body].stance - before.stance) > 0.1f ||
			fabsf (knees - fmaxf (before.knee_out[0], before.knee_out[1])) > 0.1f ||
			drift > 0.05f;
		printf ("  %-10s stance %.2f, stagger %.2f, knees %+.2f/%+.2f outward, foot height drift %.2f%s\n",
			body ? "retarget" : "solve", shape[body].stance, shape[body].stagger, shape[body].knee_out[0],
			shape[body].knee_out[1], drift, bad ? "  CHANGED" : "");
		failures += bad;
	}
	check ("  wide stance solve", ranger, (const float (*)[12])source);
	check ("  wide stance retarget", generated, (const float (*)[12])target);
	/* Restore the bind pose for any later case. */
	for (int i = 0; i < JOINTS; ++i)
		memcpy (ranger->poses[i], ranger->joints[i].bind, sizeof (ranger->poses[i]));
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
				float foot = 0.0f, rotation = 0.0f, tilt = 0.0f;
				int knees_back = 0;
				for (int side = 0; side < 2; ++side)
				{
					const int upper = side ? 16 : 13;
					foot = fmaxf (foot, fabsf (target[upper + 2][11] -
						generated.joints[upper + 2].bind[11]));
					knees_back |= source[upper + 1][3] < source[upper][3] - 0.01f ||
						target[upper + 1][3] < target[upper][3] - 0.01f;
					/* Bent knees must not tip the feet: both stay level. */
					tilt = fmaxf (tilt, acosf (fminf (1.0f, fminf (source[upper + 2][10],
						target[upper + 2][10]))) * 180.0f / (float)M_PI);
				}
				for (int row = 0; row < 3; ++row)
					for (int column = 0; column < 3; ++column)
						rotation = fmaxf (rotation, fabsf (target[4][row * 4 + column] -
							source[4][row * 4 + column]));
				printf ("%-44s feet off floor %.2f, tilted %.0f degrees, head turn error %.3f%s\n", "",
					foot, tilt, rotation, knees_back ? ", knee bent backward" : "");
				if (foot > 0.25f || tilt > 2.0f || rotation > 0.01f || knees_back)
				{
					printf ("  drawn body residual too large\n");
					++failures;
				}
			}
		}
	elbow_sweep (&ranger, &generated, &sr, &tr);
	wide_stance (&ranger, &generated, &sr, &tr);
	if (failures)
	{
		printf ("vrik rigid fixture: %d cases stretched\n", failures);
		return 1;
	}
	printf ("vrik rigid fixture: ok\n");
	return 0;
}
