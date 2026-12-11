/* Native hammer release adapters for the audited server progs images. */
#ifndef QS_VR_THROW_QC_H
#define QS_VR_THROW_QC_H

enum
{
	SV_VR_THROW_MJOLNIR_ITEM = 262144, /* IT2_MJOLNIR, items2 */
	SV_VR_THROW_DRAKE_ITEM = 131072    /* WAR_MJOLNIR, arsenal */
};

typedef struct
{
	unsigned int profile;
	func_t target, launch, hostile, reload;
	const char *projectile_model;
} sv_vr_native_throw_program_t;

static const sv_vr_native_throw_program_t *SV_VRNativeThrowProgram (void)
{
	static const byte mjolnir_sha256[32] = {
		0x37, 0x78, 0x3b, 0x40, 0x19, 0x02, 0x7d, 0x2f,
		0xe2, 0x4f, 0x68, 0x69, 0x5a, 0x4a, 0x02, 0xeb,
		0xf0, 0xd7, 0xef, 0x24, 0x8a, 0x71, 0x82, 0xcc,
		0x0e, 0x9c, 0x31, 0x0a, 0xfc, 0x26, 0x11, 0x14
	};
	/* Tershibboleth, Nyarlathotep and Something Wicked ship the same image. */
	static const byte drake_sha256[32] = {
		0xe6, 0xd0, 0xe4, 0x9b, 0xeb, 0x60, 0x3b, 0x2b,
		0xd9, 0x11, 0xf3, 0xc0, 0x13, 0x2b, 0x91, 0x64,
		0x9c, 0x42, 0x86, 0x03, 0x3c, 0xd0, 0x7f, 0x12,
		0x25, 0xc5, 0x34, 0x3c, 0x62, 0xf0, 0x9f, 0x0d
	};
	static const sv_vr_native_throw_program_t mjolnir = {
		VR_WEAPON_CONTACT_PROFILE_MJOLNIR, 1773, 1896, 2674, 2673,
		"progs/drake/throwham.mdl"
	};
	static const sv_vr_native_throw_program_t drake = {
		VR_WEAPON_CONTACT_PROFILE_DRAKE, 1116, 1115, 1740, 1742,
		"progs/throwham.mdl"
	};
	static const byte scalar[] = {1}, launch_args[] = {3, 3, 1};

	if (qcvm != &sv.qcvm || !qcvm->progs)
		return NULL;
	if (qcvm->progssize == 4416218 &&
		!memcmp (qcvm->progssha256, mjolnir_sha256, sizeof (mjolnir_sha256)) &&
		SV_DwellFunctionPin (mjolnir.target, "W_ThorTarget", 65438, 34390, 18, 0, NULL) &&
		SV_DwellFunctionPin (mjolnir.launch, "Thor_Launch", 75693, 34390, 7, 3, launch_args) &&
		SV_DwellFunctionPin (mjolnir.hostile, "W_ShowHostile", 117073, 0, 0, 0, NULL) &&
		SV_DwellFunctionPin (mjolnir.reload, "W_Reload", 117052, 34390, 1, 1, scalar))
		return &mjolnir;
	if (qcvm->progssize == 1801512 &&
		!memcmp (qcvm->progssha256, drake_sha256, sizeof (drake_sha256)) &&
		SV_DwellFunctionPin (drake.target, "W_ThorTarget", 38225, 7187, 18, 0, NULL) &&
		SV_DwellFunctionPin (drake.launch, "Thor_Launch", 38138, 7175, 11, 3, launch_args) &&
		SV_DwellFunctionPin (drake.hostile, "W_ShowHostile", 55021, 9396, 0, 0, NULL) &&
		SV_DwellFunctionPin (drake.reload, "W_Reload", 55054, 9398, 1, 1, scalar))
		return &drake;
	return NULL;
}

static unsigned int SV_VRNativeThrowProfile (void)
{
	const sv_vr_native_throw_program_t *program = SV_VRNativeThrowProgram ();
	return program ? program->profile : VR_WEAPON_CONTACT_PROFILE_NONE;
}

static qboolean SV_VRNativeThrowMaskValid (float mask)
{
	return isfinite (mask) && mask >= 0 && mask < 2147483648.0f;
}

static qboolean SV_VRNativeThrowSelected (const sv_vr_native_throw_program_t *program,
	edict_t *player)
{
	const char *model;
	eval_t *inventory, *selection;

	if (!program || !player || player->free)
		return false;
	model = PR_GetString (player->v.weaponmodel);
	if (program->profile == VR_WEAPON_CONTACT_PROFILE_MJOLNIR)
	{
		inventory = SV_CoopRespawnGetTypedField (player, "items2", ev_float);
		selection = SV_CoopRespawnGetTypedField (player, "weaponismoditems", ev_float);
		return player->v.weapon == SV_VR_THROW_MJOLNIR_ITEM &&
			selection && selection->_float == 0 && inventory &&
			SV_VRNativeThrowMaskValid (inventory->_float) &&
			((int)inventory->_float & SV_VR_THROW_MJOLNIR_ITEM) &&
			(!strcmp (model, "progs/violentrumble/v_hammer.mdl") ||
			 !strcmp (model, "progs/violentrumble/v_hammerpw.mdl"));
	}
	inventory = SV_CoopRespawnGetTypedField (player, "arsenal", ev_float);
	selection = SV_CoopRespawnGetTypedField (player, "war", ev_float);
	return selection && selection->_float == SV_VR_THROW_DRAKE_ITEM && inventory &&
		SV_VRNativeThrowMaskValid (inventory->_float) &&
		((int)inventory->_float & SV_VR_THROW_DRAKE_ITEM) &&
		!strcmp (model, "progs/v_hammer.mdl");
}

static qboolean SV_VRNativeThrowWeaponSelected (edict_t *player)
{
	return SV_VRNativeThrowSelected (SV_VRNativeThrowProgram (), player);
}

static qboolean SV_VRNativeThrowReady (const sv_vr_native_throw_program_t *program,
	edict_t *player, const eval_t *attack, float *reload)
{
	const float time = (float)qcvm->time;
	const qboolean mjolnir = program->profile == VR_WEAPON_CONTACT_PROFILE_MJOLNIR;
	eval_t *held = SV_CoopRespawnGetTypedField (player, "hammer_finished", ev_float);
	eval_t *tome = SV_CoopRespawnGetTypedField (player, "tome_finished", ev_float);

	if (!isfinite (time) || !isfinite (player->v.health) || player->v.health <= 0 ||
		player->v.deadflag != DEAD_NO || !SV_VRNativeThrowMaskValid (player->v.flags) ||
		!((int)player->v.flags & FL_CLIENT) ||
		!attack || !isfinite (attack->_float) || attack->_float > time ||
		!held || !isfinite (held->_float) ||
		!tome || !isfinite (tome->_float) || !isfinite (player->v.ammo_cells) ||
		player->v.ammo_cells < 0 || (tome->_float == 0 && player->v.ammo_cells < (mjolnir ? 5 : 25)))
		return false;

	if (mjolnir)
	{
		eval_t *vehicle = SV_CoopRespawnGetTypedField (player, "in_a_vehicle", ev_float);
		eval_t *tether = SV_CoopRespawnGetTypedField (player, "tethered", ev_float);
		eval_t *options = SV_CoopRespawnGetTypedField (qcvm->edicts, "hipnoticoptions", ev_float);

		/* W_FireMjolnir checks hammer_finished and frame_pause. Both native
		 * entry variants reach it in the shipped image, with different reloads. */
		if (held->_float >= time || (player->v.think != 2781 && player->v.think != 2782) ||
			!isfinite (G_FLOAT (500)) || G_FLOAT (500) > 0 ||   /* intermission_running */
			!isfinite (G_FLOAT (1489)) || G_FLOAT (1489) > 0 || /* cinematic_running */
			!isfinite (G_FLOAT (2575)) || G_FLOAT (2575) > 0 || /* cutscene */
			!vehicle || vehicle->_float != 0 || !tether || tether->_float != 0 ||
			!options || !SV_VRNativeThrowMaskValid (options->_float))
			return false;
		*reload = ((int)options->_float & 1) ? 0.8f : 0.4f; /* HIPNOTIC_OLDMJOLNIR */
	}
	else
	{
		eval_t *form = SV_CoopRespawnGetTypedField (player, "form_active", ev_float);

		/* W_FireThor rejects any nonzero hammer_finished. HIP_ThrowMjolnir
		 * can do melee before reaching that projectile-only branch. */
		if (held->_float != 0 || player->v.think != 1431 ||
			G_FLOAT (503) != 0 || G_FLOAT (516) != 0 || /* intermission, cutscene */
			!form || form->_float != 0)
			return false;
		*reload = 0.6f;
	}
	return true;
}

/* Caller scopes VM state and supplies release aim in player->v.v_angle.
 * Native homing checks visibility from the eye. The missile itself starts
 * at the validated grip, with the validated release direction. */
static qboolean SV_VRNativeThrow (edict_t *player, const vec3_t origin, const vec3_t direction)
{
	const sv_vr_native_throw_program_t *program = SV_VRNativeThrowProgram ();
	eval_t *attack;
	float reload;
	int i, target;

	if (!SV_VRNativeThrowSelected (program, player) ||
		pr_global_struct->self != EDICT_TO_PROG (player))
		return false;
	attack = SV_CoopRespawnGetTypedField (player, "attack_finished", ev_float);
	if (!SV_VRNativeThrowReady (program, player, attack, &reload))
		return false;

	for (i = 1; i < MAX_MODELS && sv.model_precache[i]; ++i)
		if (!strcmp (sv.model_precache[i], program->projectile_model))
			break;
	if (i == MAX_MODELS || !sv.model_precache[i])
		return false;

	qcvm->argc = 0;
	PR_ExecuteProgram (program->hostile);
	G_FLOAT (OFS_PARM0) = reload;
	qcvm->argc = 1;
	PR_ExecuteProgram (program->reload);
	attack->_float += 0.1f; /* Release after the native whiff cooldown. */
	SV_StartSound (player, NULL, 1, "knight/sword1.wav", 255, 1);

	qcvm->argc = 0;
	PR_ExecuteProgram (program->target);
	target = G_INT (OFS_RETURN);
	VectorCopy (origin, G_VECTOR (OFS_PARM0));
	VectorCopy (direction, G_VECTOR (OFS_PARM1));
	G_INT (OFS_PARM2) = target;
	qcvm->argc = 3;
	PR_ExecuteProgram (program->launch);
	return true;
}

#endif /* QS_VR_THROW_QC_H */
