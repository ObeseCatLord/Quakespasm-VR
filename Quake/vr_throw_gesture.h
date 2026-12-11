#ifndef VR_THROW_GESTURE_H
#define VR_THROW_GESTURE_H

#include "q_stdinc.h"
#include "mathlib.h"

#define VR_THROW_MIN_TRAVEL_M		0.10f
#define VR_THROW_MIN_STROKE_MPS		0.60f
#define VR_THROW_MIN_RELEASE_MPS	1.25f
#define VR_THROW_MAX_STROKE_MPS		12.0f
#define VR_THROW_MIN_SAMPLE_SECONDS	0.002
#define VR_THROW_MAX_SAMPLE_SECONDS	0.060
#define VR_THROW_MIN_ALIGNMENT		0.50f /* cosine of 60 degrees */

typedef enum
{
	VR_THROW_IDLE,
	VR_THROW_RELEASED_NO_THROW,
	VR_THROW_RELEASED_WITH_THROW
} vr_throw_result_t;

typedef struct
{
	qboolean sampled;
	qboolean trigger_held;
	qboolean holding;
	double sample_time;
	vec3_t position;
	vec3_t travel;
} vr_throw_gesture_t;

static inline void VR_ThrowGestureReset (vr_throw_gesture_t *state)
{
	memset (state, 0, sizeof (*state));
}

/* Return the latest speed once at least two usable steps agree. */
static inline float VR_ThrowGestureAdvance (vec3_t travel, const vec3_t step, double dt)
{
	float distance, speed, previous_distance;

	if (dt < VR_THROW_MIN_SAMPLE_SECONDS || dt > VR_THROW_MAX_SAMPLE_SECONDS)
	{
		memset (travel, 0, sizeof (vec3_t));
		return 0.0f;
	}

	distance = sqrtf (DotProduct (step, step));
	speed = (float)(distance / dt);
	if (!isfinite (speed) || speed < VR_THROW_MIN_STROKE_MPS || speed > VR_THROW_MAX_STROKE_MPS)
	{
		memset (travel, 0, sizeof (vec3_t));
		return 0.0f;
	}

	previous_distance = sqrtf (DotProduct (travel, travel));
	if (previous_distance == 0.0f ||
		DotProduct (travel, step) < VR_THROW_MIN_ALIGNMENT * previous_distance * distance)
	{
		VectorCopy (step, travel);
		return 0.0f;
	}

	VectorAdd (travel, step, travel);
	return speed;
}

/* Reset on identity, menu, focus, rebase or tracking loss. Feed every fresh
 * tracked sample (including trigger-up) with seconds and tracking-space metres.
 * A trigger-up sample arms the next press, which emits at most one release.
 * Non-finite input resets the gesture. Duplicate or older samples are ignored.
 * Only WITH_THROW writes the optional normalized tracking-space direction. */
static inline vr_throw_result_t VR_ThrowGestureUpdate (vr_throw_gesture_t *state,
	qboolean trigger_held, double sample_time, const vec3_t position, vec3_t direction)
{
	qboolean was_holding;
	double dt;
	vec3_t step;
	float speed, distance;
	vr_throw_result_t result = VR_THROW_RELEASED_NO_THROW;

	if (!isfinite (sample_time) || !isfinite (position[0]) || !isfinite (position[1]) || !isfinite (position[2]))
	{
		VR_ThrowGestureReset (state);
		return VR_THROW_IDLE;
	}
	if (state->sampled && sample_time <= state->sample_time)
		return VR_THROW_IDLE;

	was_holding = state->holding;
	if (!trigger_held)
		state->holding = false;
	else if (state->sampled && !state->trigger_held)
		state->holding = true;
	state->trigger_held = trigger_held;
	state->sampled = true;
	dt = sample_time - state->sample_time;
	state->sample_time = sample_time;
	VectorSubtract (position, state->position, step);
	VectorCopy (position, state->position);
	if (!was_holding)
		return VR_THROW_IDLE;

	speed = VR_ThrowGestureAdvance (state->travel, step, dt);
	if (trigger_held)
		return VR_THROW_IDLE;

	distance = sqrtf (DotProduct (state->travel, state->travel));
	if (distance >= VR_THROW_MIN_TRAVEL_M && speed >= VR_THROW_MIN_RELEASE_MPS)
	{
		if (direction)
			for (int axis = 0; axis < 3; ++axis)
				direction[axis] = state->travel[axis] / distance;
		result = VR_THROW_RELEASED_WITH_THROW;
	}
	memset (state->travel, 0, sizeof (state->travel));
	return result;
}

#endif /* VR_THROW_GESTURE_H */
