/* Body tracker filter and profile storage: retained targets stay fixed in the
 * room, feet are planted only on known speeds, and an empty or linked write
 * folder is not an error. */
#include "../Quake/quakedef.h"
#include "../Quake/vr_fbt_filter.h"
#include "../Quake/vr_fbt_storage.h"
#include "../Quake/vr_fbt_filter.c"
#include "../Quake/vr_fbt_storage.c"
#include "../Quake/vr_fbt_profile.c"
#include "../Quake/vr_fbt.c"
#include <assert.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static char write_root[256];
const char *COM_GetWriteRoot (void) { return write_root; }
int q_snprintf (char *str, size_t size, const char *format, ...)
{
	va_list args;
	int length;
	va_start (args, format);
	length = vsnprintf (str, size, format, args);
	va_end (args);
	return length;
}

static vr_fbt_filter_t filter;
static uint64_t snapshot;
static double now;

/* A foot standing in the room, seen from a body at `body` turned by `yaw`. */
static vr_fbt_filter_output_t step (const float foot[2], const float body[2], float yaw, float foot_yaw,
	int velocity_valid, int tracked)
{
	vr_fbt_filter_input_t input;
	vr_fbt_filter_output_t output;
	const float r = yaw * (float)M_PI / 180.0f, c = cosf (r), s = sinf (r);
	const float half = -(foot_yaw - yaw) * (float)M_PI / 360.0f;
	const float dx = foot[0] - body[0], dy = foot[1] - body[1];

	memset (&input, 0, sizeof (input));
	input.snapshot_id = ++snapshot;
	input.snapshot_time = now += 1.0 / 90.0;
	input.identity = 7;
	input.identity_valid = input.connected = input.floor_valid = input.root_yaw_valid = input.tracking_origin_valid = 1;
	input.tracking_valid = tracked;
	input.linear_velocity_valid = velocity_valid;
	input.position[0] = dx * c + dy * s;
	input.position[1] = -dx * s + dy * c;
	input.tracking_origin[0] = -body[0] * c - body[1] * s;
	input.tracking_origin[1] = body[0] * s - body[1] * c;
	input.orientation[0] = cosf (half); // the engine's row-basis quaternions
	input.orientation[3] = sinf (half);
	input.root_yaw_degrees = yaw;
	assert (VR_FBT_FilterUpdate (&filter, VR_FBT_FILTER_ROLE_LEFT_FOOT, &input, &output));
	return output;
}

static void in_room (const vr_fbt_filter_output_t *output, const float body[2], float yaw, const float foot[2], float foot_yaw)
{
	const float r = yaw * (float)M_PI / 180.0f, c = cosf (r), s = sinf (r);
	const float x = body[0] + output->position[0] * c - output->position[1] * s;
	const float y = body[1] + output->position[0] * s + output->position[1] * c;
	float turned = yaw - 2.0f * atan2f (output->orientation[3], output->orientation[0]) * 180.0f / (float)M_PI - foot_yaw;

	turned -= 360.0f * roundf (turned / 360.0f);
	if (fabsf (x - foot[0]) > 0.002f || fabsf (y - foot[1]) > 0.002f || fabsf (turned) > 0.2f)
	{
		fprintf (stderr, "foot at %.3f %.3f off %.1f degrees, expected %.3f %.3f\n", x, y, turned, foot[0], foot[1]);
		assert (0);
	}
}

int main (void)
{
	const float foot[2] = {0.2f, 0.1f};
	float body[2] = {0.0f, 0.0f}, moving[2] = {0.0f, 0.0f};
	vr_fbt_filter_output_t output;
	vr_fbt_profile_t profile;
	vr_fbt_profile_error_t profile_error;
	vr_fbt_storage_error_t error;
	char temporary[] = "/tmp/vr-fbt-XXXXXX", real[300];

	VR_FBT_FilterInit (&filter);
	for (int i = 0; i < 40; ++i)
		output = step (foot, body, 0.0f, 90.0f, 1, 1);
	assert (output.planted);
	/* Lean 30 cm, then turn: the standing foot stays where it is. */
	for (int i = 0; i < 27; ++i)
	{
		body[0] += 0.3f / 27.0f;
		output = step (foot, body, 0.0f, 90.0f, 1, 1);
		in_room (&output, body, 0.0f, foot, 90.0f);
	}
	output = step (foot, body, 45.0f, 90.0f, 1, 1);
	in_room (&output, body, 45.0f, foot, 90.0f);
	/* Also while it is occluded. */
	output = step (foot, body, 100.0f, 90.0f, 1, 0);
	assert (!output.tracked && output.state == VR_FBT_FILTER_STATE_PREDICTING);
	in_room (&output, body, 100.0f, foot, 90.0f);

	/* Without a velocity the foot is followed, never pinned. */
	VR_FBT_FilterInit (&filter);
	body[0] = 0.0f;
	for (int i = 0; i < 90; ++i)
	{
		moving[0] += 1.0f / 90.0f;
		output = step (moving, body, 0.0f, 0.0f, 0, 1);
		assert (!output.planted);
	}
	assert (fabsf (output.position[0] - moving[0]) < 0.06f);

	assert (mkdtemp (temporary));
	q_snprintf (real, sizeof (real), "%s/real", temporary);
	assert (!mkdir (real, 0700));
	q_snprintf (write_root, sizeof (write_root), "%s/link", temporary);
	assert (!symlink (real, write_root));
	assert (!VR_FBT_StorageLoadProfile ("menu_fbt_1", &profile, &profile_error, &error));
	assert (error == VR_FBT_STORAGE_ERR_NOT_FOUND);
	/* A link below the write root is still refused. */
	q_snprintf (real, sizeof (real), "%s/real/vrik", temporary);
	assert (!symlink ("/tmp", real));
	assert (!VR_FBT_StorageLoadProfile ("menu_fbt_1", &profile, &profile_error, &error));
	assert (error != VR_FBT_STORAGE_ERR_NOT_FOUND || access ("/tmp/profiles", F_OK));
	unlink (real);
	unlink (write_root);
	q_snprintf (real, sizeof (real), "%s/real", temporary);
	rmdir (real);
	rmdir (temporary);
	puts ("Body tracker filter and storage checks passed");
	return 0;
}
