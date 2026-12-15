/* Pure CPU adapter for the inherited canonical Ranger MD5 VRIK palette. */
#ifndef R_VRIK_H
#define R_VRIK_H

#include "quakedef.h"

typedef enum r_vrik_palette_result_e
{
	R_VRIK_PALETTE_OK,
	R_VRIK_PALETTE_INVALID_ARGUMENT,
	R_VRIK_PALETTE_INVALID_SKELETON,
	R_VRIK_PALETTE_INVALID_POSE,
	R_VRIK_PALETTE_INSUFFICIENT_CAPACITY
} r_vrik_palette_result_t;

/* Caller owns matrices and provides capacity in joints.  Every successful
 * result contains absolute, row-major 3x4 MD5 matrices suitable for upload to
 * the existing Vulkan skinning palette.  The output is unchanged on failure. */
typedef struct r_vrik_palette_output_s
{
	float (*matrices)[12];
	size_t capacity;
	size_t joint_count;
	qboolean muzzle_valid;
	vec3_t muzzle_origin;
	vec3_t muzzle_forward;
	/* The pre-solve animation body basis used to map raw network targets.
	 * Order is lateral, forward, up; valid only for a tracked solve. */
	qboolean body_basis_valid;
	vec3_t body_basis[3];
} r_vrik_palette_output_t;

/* Protocol-v3 lower targets sampled from one entity frame.  present_mask
 * means the payload is currently usable; tracked_mask distinguishes fresh
 * hardware samples from sender-held predictions.  Predicted values are kept
 * only from the newest sample and are never interpolated with older poses. */
typedef enum r_vrik_lower_role_e
{
	R_VRIK_LOWER_HIP = 0,
	R_VRIK_LOWER_LEFT_FOOT,
	R_VRIK_LOWER_RIGHT_FOOT,
	R_VRIK_LOWER_ROLE_COUNT
} r_vrik_lower_role_t;

#define R_VRIK_LOWER_BIT(role) (1u << (unsigned int)(role))

typedef struct r_vrik_lowerbody_targets_s
{
	unsigned char present_mask;
	unsigned char tracked_mask;
	unsigned char predicted_mask;
	float confidence[R_VRIK_LOWER_ROLE_COUNT];
	vec3_t position[R_VRIK_LOWER_ROLE_COUNT];
	vec3_t orientation[R_VRIK_LOWER_ROLE_COUNT];
} r_vrik_lowerbody_targets_t;

/* Bind-pose projection used by local FBT calibration. Positions and
 * quaternions are in the OpenXR floor-reference space, in metres and WXYZ. */
typedef struct r_vrik_calibration_projection_input_s
{
	vec3_t hmd_position;
	float floor_height;
	vec3_t forward;
	vec3_t right;
	vec3_t up;
} r_vrik_calibration_projection_input_t;

typedef struct r_vrik_calibration_projection_s
{
	float metres_per_bind_unit;
	vec3_t position[R_VRIK_LOWER_ROLE_COUNT];
	float orientation_wxyz[R_VRIK_LOWER_ROLE_COUNT][4];
} r_vrik_calibration_projection_t;

/* Sample only v3 hip/foot roles.  The output is cleared on failure. */
qboolean R_VRIKSampleEntityLowerTargets (const entity_t *entity,
	r_vrik_lowerbody_targets_t *out);

/* Requires the byte-verified rerelease Ranger skeleton and both supported
 * leg chains. Fails closed when that exact calibration reference is absent. */
qboolean R_VRIKProjectCalibrationReference (qmodel_t *model,
	const r_vrik_calibration_projection_input_t *input,
	r_vrik_calibration_projection_t *out);
qboolean R_VRIKCalibrationReferenceAvailable (qmodel_t *model);

/* Stateless builtin-avatar foot overlay using already-resolved semantic
 * Upper/Lower/Foot indices [left,right]. Goals are model-space, not wire-local
 * angles. Side bits are 1<<0 left and 1<<1 right; committed bits mean a valid
 * bounded solve (or finite zero-confidence no-op), not exact unbounded reach.
 * Each side rolls back independently and retains its incoming foot basis. */
/* Most a tracked body's untracked feet may stand apart: foot separation
 * across the body over the hip joints' separation. */
#define R_VRIK_MAX_STANCE 1.6f
/* Most a standing (both feet planted) body's untracked feet may stand
 * forward or back of the hip joints' midpoint, in half hip widths. */
#define R_VRIK_MAX_STAGGER 0.5f

/* Brings untracked feet that stand wider across the body than
 * R_VRIK_MAX_STANCE in toward it, and, when both feet are planted (standing,
 * not a stride), forward or back beyond R_VRIK_MAX_STAGGER, keeping their
 * height; then solves every untracked leg again,
 * rigidly, with its knee bending forward. joints[side] are upper leg, lower
 * leg and foot; side bits of skip_mask (tracked feet) are left alone. forward
 * and up are the body basis. Returns the mask of legs solved. */
unsigned char R_VRIKLimitStance (const md5_skeleton_view_t *skeleton,
	const int joints[2][3], unsigned char skip_mask, const vec3_t forward,
	const vec3_t up, float (*palette)[12]);

unsigned char R_VRIKRefineModelFeet (const md5_skeleton_view_t *skeleton,
	int hip, const int joints[2][3], unsigned char usable_mask,
	const vec3_t goals[2], const float confidence[2], qboolean mirrored_poles,
	float (*palette)[12], size_t capacity);

/* Interpolate the two absolute animation poses using lerpdata, then apply the
 * donor Ranger head/arm and held-prop solve from pose.  Optional v3 hip/foot
 * roles are mapped through the same animated body basis and solved in this
 * same frame palette.  Retargeting, CPU vertex skinning, model state, and
 * renderer state remain outside this adapter. */
/* Elbow hint for a tracked arm: the direction, perpendicular to the
 * shoulder-to-hand direction toward, the elbow bends to. Down (a little out)
 * when the hand is held forward, down-back when it is out wide, back when the
 * arm hangs and forward when it is raised overhead. It varies continuously
 * with toward everywhere except near one direction nobody holds a hand in
 * (reaching up behind the head toward the other side), so the elbow does not
 * flip between neighbouring hand positions. outward is the body's side axis
 * on the arm's side; forward and up complete the body basis. False only for
 * non-finite input. */
qboolean R_VRIKElbowPole (const vec3_t toward, const vec3_t outward,
	const vec3_t forward, const vec3_t up, vec3_t pole);

r_vrik_palette_result_t R_VRIKBuildRangerPalette (
	const md5_skeleton_view_t *skeleton, const lerpdata_t *lerpdata,
	const vrik_pose_t *pose, const r_vrik_lowerbody_targets_t *lower_targets,
	qboolean muzzleflash,
	r_vrik_palette_output_t *out);

/* Canonical Ranger animation for an alternate desktop body, or a peer whose
 * tracking is absent. Uses the same interpolation and validation as the live
 * VRIK solve, without inventing a tracked pose or changing donor MD5 state. */
r_vrik_palette_result_t R_VRIKBuildRangerAnimationPalette (
	const md5_skeleton_view_t *skeleton, const lerpdata_t *lerpdata,
	r_vrik_palette_output_t *out);

#endif /* R_VRIK_H */
