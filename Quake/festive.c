/*
 * Festive dressing for the generated caves (drg* maps, terrain_festive 1):
 *
 * Elves: the progs' grunts, enforcers and ogres wear Christmas elf costumes and pointed hats. The models are
 * made when they load, from the player's own progs/soldier.mdl, progs/enforcer.mdl and progs/ogre.mdl (nothing of
 * id's is shipped; without them there are no elves):
 *  - The costume is a repaint of the clothes only (progs/workshop/elf_*.lmp: width, height, then a
 *    palette index per pixel, 255 where the player's own skin shows through), laid over the skin when
 *    it is the size the repaint was made for (a mod's own grunt keeps its clothes, but still gets the
 *    hat).
 *  - The hat is new geometry: a felt cone with a fur band and a pompom, sat on the head of the first
 *    (standing) frame and carried with the head through every frame by a best rigid fit of the head's
 *    vertices (Horn's quaternion method), so it follows the head through running, pain and death. Its
 *    texture (progs/workshop/elf_hat_*.lmp) is added as rows under the skin.
 * The grunt's model keeps its own frames, so the progs' animations play on it unchanged.
 *
 * Seal: the Thunderbolt becomes a glowing Baikal seal pup held in both hands
 * (progs/workshop/v_seal.mdl). It wriggles while held, squirms while it fires, and fires the
 * lightning from its eyes as two magenta beams (progs/workshop/bolt_seal.mdl, made when it loads from
 * the player's own progs/bolt2.mdl in pink and white, and drawn glowing). Now and then it barks.
 *
 * The decorations (seal statues and murals) are props, in r_terrain_props.c; Santa's robot is one of
 * the cave's enemies, in sv_enemies.c.
 *
 * GPL-2.0-or-later, as the rest of the engine.
 */
#include "quakedef.h"
#include "terrain.h"

#define ELF_SOLDIER	   "progs/workshop/elf_soldier.mdl"
#define ELF_ENFORCER   "progs/workshop/elf_enforcer.mdl"
#define ELF_OGRE	   "progs/workshop/elf_ogre.mdl"
#define SEAL_VIEWMODEL "progs/workshop/v_seal.mdl"
#define SEAL_BOLT	   "progs/workshop/bolt_seal.mdl"

// the seal's eyes in its model's own units (Misc/workshop_assets/v_seal): x forward, y left (the left eye; the right is at -y)
#define SEAL_EYE_X 21.37f
#define SEAL_EYE_Y 3.04f
#define SEAL_EYE_Z -7.29f

#define CHAN_AUTO 0
#define ATTN_NORM 1

cvar_t terrain_festive = {"terrain_festive", "1", CVAR_NONE}; // elves, the seal and the festive props on drg* maps

static float festive_normals[162][3] = {
#include "anorms.h"
};

/*
==============================================================================

MODELS (client and server alike: gl_model.c asks for them by name)

==============================================================================
*/

typedef struct
{
	const char *name, *source, *costume, *hat;
} elf_recipe_t;

static const elf_recipe_t elf_recipes[] = {
	{ELF_SOLDIER, "progs/soldier.mdl", "progs/workshop/elf_soldier.lmp", "progs/workshop/elf_hat_red.lmp"},		  // green tunic, red hat
	{ELF_ENFORCER, "progs/enforcer.mdl", "progs/workshop/elf_enforcer.lmp", "progs/workshop/elf_hat_green.lmp"}, // red armour, green hat
	{ELF_OGRE, "progs/ogre.mdl", "progs/workshop/elf_ogre.lmp", "progs/workshop/elf_hat_green.lmp"},			  // red jerkin, green hat
};

#define HAT_SIDES 8
#define HAT_RINGS 4
#define HAT_VERTS (HAT_SIDES * HAT_RINGS + 1 + 6) // rings, the tip, the pompom
#define HAT_TRIS  ((HAT_RINGS - 1) * HAT_SIDES * 2 + HAT_SIDES + (HAT_SIDES - 2) + 8)
#define HAT_ROWS  16 // skin rows under the model's own for the hat's felt and fur

// A little-endian int anywhere in a model file (skins of any size leave what follows unaligned).
static int Festive_Int (const byte *p)
{
	int v;
	memcpy (&v, p, sizeof (v));
	return LittleLong (v);
}

// Owned copies: Mod_LoadModel frees a generated buffer with free; a loaded file is the hunk's.
static byte *Festive_Owned (const byte *src, size_t size)
{
	byte *out = (byte *)malloc (size);
	if (out)
		memcpy (out, src, size);
	return out;
}

/*
Horn's method: the rotation that best carries the points p (about their centre cp) onto q (about cq),
as the largest eigenvector of a 4x4 matrix (by power iteration, shifted so it is positive definite).
*/
static void Festive_RigidFit (const float (*p)[3], const float (*q)[3], int n, float rot[3][3], float cp[3], float cq[3])
{
	double s[3][3] = {{0}};
	for (int a = 0; a < 3; ++a)
	{
		cp[a] = cq[a] = 0.0f;
		for (int i = 0; i < n; ++i)
		{
			cp[a] += p[i][a] / n;
			cq[a] += q[i][a] / n;
		}
	}
	for (int i = 0; i < n; ++i)
		for (int a = 0; a < 3; ++a)
			for (int b = 0; b < 3; ++b)
				s[a][b] += (double)(p[i][a] - cp[a]) * (q[i][b] - cq[b]);
	const double xx = s[0][0], xy = s[0][1], xz = s[0][2], yx = s[1][0], yy = s[1][1], yz = s[1][2], zx = s[2][0], zy = s[2][1], zz = s[2][2];
	double		 m[4][4] = {
		  {xx + yy + zz, yz - zy, zx - xz, xy - yx},
		  {yz - zy, xx - yy - zz, xy + yx, zx + xz},
		  {zx - xz, xy + yx, -xx + yy - zz, yz + zy},
		  {xy - yx, zx + xz, yz + zy, -xx - yy + zz},
	  };
	double shift = 1e-6;
	for (int i = 0; i < 4; ++i)
		for (int j = 0; j < 4; ++j)
			shift += fabs (m[i][j]);
	for (int i = 0; i < 4; ++i)
		m[i][i] += shift;
	double v[4] = {1, 0, 0, 0};
	for (int it = 0; it < 100; ++it)
	{
		double w[4], len = 0;
		for (int i = 0; i < 4; ++i)
		{
			w[i] = m[i][0] * v[0] + m[i][1] * v[1] + m[i][2] * v[2] + m[i][3] * v[3];
			len += w[i] * w[i];
		}
		len = sqrt (len);
		if (len < 1e-12)
			break;
		for (int i = 0; i < 4; ++i)
			v[i] = w[i] / len;
	}
	const double q0 = v[0], qx = v[1], qy = v[2], qz = v[3];
	rot[0][0] = (float)(1 - 2 * (qy * qy + qz * qz));
	rot[0][1] = (float)(2 * (qx * qy - q0 * qz));
	rot[0][2] = (float)(2 * (qx * qz + q0 * qy));
	rot[1][0] = (float)(2 * (qx * qy + q0 * qz));
	rot[1][1] = (float)(1 - 2 * (qx * qx + qz * qz));
	rot[1][2] = (float)(2 * (qy * qz - q0 * qx));
	rot[2][0] = (float)(2 * (qx * qz - q0 * qy));
	rot[2][1] = (float)(2 * (qy * qz + q0 * qx));
	rot[2][2] = (float)(1 - 2 * (qx * qx + qy * qy));
}

static int Festive_NearestNormal (const float n[3])
{
	int	  best = 0;
	float best_d = -2.0f;
	for (int i = 0; i < 162; ++i)
	{
		const float d = DotProduct (n, festive_normals[i]);
		if (d > best_d)
		{
			best_d = d;
			best = i;
		}
	}
	return best;
}

// An lmp of ours: width, height, then w * h palette indices. NULL unless it is whole.
static byte *Festive_LoadLmp (const char *name, int *w, int *h)
{
	byte *lmp = COM_LoadFile (name, NULL);
	if (!lmp)
		return NULL;
	if (com_filesize < 8 || LittleLong (((int *)lmp)[0]) <= 0 || LittleLong (((int *)lmp)[1]) <= 0 ||
		LittleLong (((int *)lmp)[0]) > 4096 || LittleLong (((int *)lmp)[1]) > 4096 ||
		(size_t)com_filesize < 8 + (size_t)LittleLong (((int *)lmp)[0]) * (size_t)LittleLong (((int *)lmp)[1]))
	{
		Mem_Free (lmp);
		return NULL;
	}
	*w = LittleLong (((int *)lmp)[0]);
	*h = LittleLong (((int *)lmp)[1]);
	return lmp;
}

/*
Where each part of an alias model starts, after checking every count against the file's size.
Frames are listed as the offsets of their vertices (a group's every frame), at most max_frames.
*/
typedef struct
{
	const mdl_t *hdr;
	int			 numverts, numtris, numskins, w, h;
	size_t		 skins_at, st_at, tris_at, frames_at, end;
	int			 num_poses;
	size_t		*pose_at; // each pose's trivertx_t array
} mdl_layout_t;

static qboolean Festive_Layout (const byte *buf, size_t size, mdl_layout_t *l)
{
	memset (l, 0, sizeof (*l));
	if (size < sizeof (mdl_t))
		return false;
	l->hdr = (const mdl_t *)buf;
	if (LittleLong (l->hdr->ident) != IDPOLYHEADER || LittleLong (l->hdr->version) != ALIAS_VERSION)
		return false;
	l->numverts = LittleLong (l->hdr->numverts);
	l->numtris = LittleLong (l->hdr->numtris);
	l->numskins = LittleLong (l->hdr->numskins);
	l->w = LittleLong (l->hdr->skinwidth);
	l->h = LittleLong (l->hdr->skinheight);
	const int numframes = LittleLong (l->hdr->numframes);
	for (int a = 0; a < 3; ++a)
		if (!isfinite (LittleFloat (l->hdr->scale[a])) || !isfinite (LittleFloat (l->hdr->scale_origin[a])))
			return false;
	if (l->numverts <= 0 || l->numverts > 2048 || l->numtris <= 0 || l->numtris > 4096 || l->numskins <= 0 || l->numskins > 32 || l->w <= 0 ||
		l->w > 2048 || l->h <= 0 || l->h > 2048 || numframes <= 0 || numframes > 1024)
		return false;
	size_t at = sizeof (mdl_t);
	l->skins_at = at;
	for (int s = 0; s < l->numskins; ++s)
	{
		if (at + 4 > size)
			return false;
		const int type = Festive_Int (buf + at);
		at += 4;
		int count = 1;
		if (type != ALIAS_SKIN_SINGLE)
		{
			if (at + 4 > size)
				return false;
			count = Festive_Int (buf + at);
			if (count <= 0 || count > 64)
				return false;
			at += 4 + 4 * (size_t)count;
		}
		at += (size_t)count * (size_t)(l->w * l->h);
		if (at > size)
			return false;
	}
	l->st_at = at;
	at += (size_t)l->numverts * sizeof (stvert_t);
	l->tris_at = at;
	at += (size_t)l->numtris * sizeof (dtriangle_t);
	l->frames_at = at;
	if (at > size)
		return false;
	const size_t pose_size = sizeof (daliasframe_t) + (size_t)l->numverts * sizeof (trivertx_t);
	l->pose_at = (size_t *)malloc (sizeof (size_t) * 4096);
	if (!l->pose_at)
		return false;
	for (int f = 0; f < numframes; ++f)
	{
		if (at + 4 > size)
			return false;
		const int type = Festive_Int (buf + at);
		at += 4;
		int count = 1;
		if (type != ALIAS_SINGLE)
		{
			if (at + sizeof (daliasgroup_t) > size)
				return false;
			count = Festive_Int (buf + at);
			if (count <= 0 || count > 256)
				return false;
			at += sizeof (daliasgroup_t) + 4 * (size_t)count;
		}
		for (int k = 0; k < count; ++k)
		{
			if (at + pose_size > size || l->num_poses == 4096)
				return false;
			l->pose_at[l->num_poses++] = at + sizeof (daliasframe_t);
			at += pose_size;
		}
	}
	l->end = at;
	return true;
}

static void Festive_Decode (const byte *buf, const mdl_layout_t *l, int pose, int i, float out[3])
{
	const trivertx_t *v = (const trivertx_t *)(buf + l->pose_at[pose]) + i;
	for (int a = 0; a < 3; ++a)
		out[a] = v->v[a] * LittleFloat (l->hdr->scale[a]) + LittleFloat (l->hdr->scale_origin[a]);
}

/*
The elf: the source model with its clothes repainted and a hat. NULL when the source is missing or
not a model this can read; the server tries the elf before it uses it (Festive_Usable), so the
monster then stays the plain grunt.
*/
static byte *Festive_Elf (const elf_recipe_t *recipe, unsigned int *path_id, size_t *generated_size)
{
	byte *src = COM_LoadFile (recipe->source, path_id);
	if (!src)
		return NULL;
	const size_t size = (size_t)com_filesize;
	mdl_layout_t l;
	byte		*out = NULL;
	float(*hat_at)[3] = NULL;
	if (!Festive_Layout (src, size, &l))
		goto done;
	const int nv = l.numverts, nt = l.numtris, w = l.w, h = l.h;

	// the head: what is near the topmost vertex of the first (standing) frame
	float(*f0)[3] = (float(*)[3])malloc (sizeof (float[3]) * nv);
	int	 *head = (int *)malloc (sizeof (int) * nv);
	if (!f0 || !head)
	{
		free (f0);
		free (head);
		goto done;
	}
	int	  top = 0;
	float zmin = 1e9f, ztop = -1e9f;
	for (int i = 0; i < nv; ++i)
	{
		Festive_Decode (src, &l, 0, i, f0[i]);
		zmin = q_min (zmin, f0[i][2]);
		if (f0[i][2] > ztop)
		{
			ztop = f0[i][2];
			top = i;
		}
	}
	const float unit = CLAMP (0.5f, (ztop - zmin) / 49.0f, 3.0f); // the grunt is 49 tall
	// the head: the vertices near the top one, the circle searched growing until it holds enough of
	// them to fit (an ogre's head has few)
	int	  num_head = 0, num_crown = 0;
	float base[3] = {0, 0, f0[top][2] - 3.0f * unit}, reach = 7.0f * unit; // sunk onto the skull
	for (;; reach += unit)
	{
		num_head = num_crown = 0;
		base[0] = base[1] = 0.0f;
		for (int i = 0; i < nv; ++i)
		{
			float d[3];
			VectorSubtract (f0[i], f0[top], d);
			if (VectorLength (d) >= reach)
				continue;
			head[num_head++] = i;
			if (f0[i][2] > f0[top][2] - 3.0f * reach / 7.0f)
			{
				base[0] += f0[i][0];
				base[1] += f0[i][1];
				++num_crown;
			}
		}
		if ((num_head >= 6 && num_crown >= 3) || reach > 14.0f * unit)
			break;
	}
	base[0] /= q_max (num_crown, 1);
	base[1] /= q_max (num_crown, 1);
	float radius = 3.0f * unit;
	for (int k = 0; k < num_head; ++k)
	{
		const float *p = f0[head[k]];
		if (p[2] > f0[top][2] - 5.5f * reach / 7.0f)
			radius = q_max (radius, sqrtf ((p[0] - base[0]) * (p[0] - base[0]) + (p[1] - base[1]) * (p[1] - base[1])));
	}
	radius = q_min (radius, q_min (6.5f * reach / 7.0f, 6.0f * unit)); // a head, not the shoulders
	const float hat_unit = q_max (unit, radius / 7.0f); // a wide head gets a taller hat

	// the hat as it sits on the first frame, and its normals: rings of (radius, height, lean back)
	static const float ring_r[HAT_RINGS] = {1.04f, 1.04f, 0.56f, 0.27f}, ring_z[HAT_RINGS] = {-1.0f, 1.2f, 5.5f, 10.0f},
					   ring_lean[HAT_RINGS] = {0.0f, 0.0f, -1.2f, -3.8f};
	float hat[HAT_VERTS][3], hat_n[HAT_VERTS][3];
	int	  hat_s[HAT_VERTS], hat_t[HAT_VERTS];
	for (int k = 0; k < HAT_RINGS; ++k)
		for (int j = 0; j < HAT_SIDES; ++j)
		{
			const float a = 2.0f * (float)M_PI * j / HAT_SIDES, c = cosf (a), s = sinf (a);
			const int	i = k * HAT_SIDES + j;
			hat[i][0] = base[0] + ring_lean[k] * hat_unit + radius * ring_r[k] * c;
			hat[i][1] = base[1] + radius * ring_r[k] * s;
			hat[i][2] = base[2] + ring_z[k] * hat_unit;
			hat_n[i][0] = c;
			hat_n[i][1] = s;
			hat_n[i][2] = k ? 0.45f : -0.6f;
			VectorNormalize (hat_n[i]);
			hat_s[i] = (j * (w - 1)) / HAT_SIDES;
			// the two lower rings are the fur band; the cone is felt, darker towards the tip
			hat_t[i] = h + (k == 0 ? HAT_ROWS - 1 : k == 1 ? HAT_ROWS * 5 / 8 : k == 2 ? HAT_ROWS * 3 / 8 : HAT_ROWS / 8);
		}
	const int tip = HAT_RINGS * HAT_SIDES;
	hat[tip][0] = base[0] - 8.5f * hat_unit;
	hat[tip][1] = base[1];
	hat[tip][2] = base[2] + 12.0f * hat_unit;
	hat_n[tip][0] = -0.5f;
	hat_n[tip][1] = 0.0f;
	hat_n[tip][2] = 0.86f;
	hat_s[tip] = w / 2;
	hat_t[tip] = h;
	static const float pom[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
	for (int j = 0; j < 6; ++j)
	{
		for (int a = 0; a < 3; ++a)
		{
			hat[tip + 1 + j][a] = hat[tip][a] + pom[j][a] * 1.4f * hat_unit;
			hat_n[tip + 1 + j][a] = pom[j][a];
		}
		hat_s[tip + 1 + j] = ((j + 1) * (w - 1)) / 8;
		hat_t[tip + 1 + j] = h + HAT_ROWS * 13 / 16;
	}

	// every pose: fit the head, carry the hat; then the bounds of it all
	hat_at = (float(*)[3])malloc (sizeof (float[3]) * HAT_VERTS * (size_t)l.num_poses);
	float(*fit_p)[3] = (float(*)[3])malloc (sizeof (float[3]) * q_max (num_head, 1));
	float(*fit_q)[3] = (float(*)[3])malloc (sizeof (float[3]) * q_max (num_head, 1));
	if (!hat_at || !fit_p || !fit_q || num_head < 3)
	{
		free (f0);
		free (head);
		free (fit_p);
		free (fit_q);
		goto done;
	}
	vec3_t mins, maxs;
	for (int a = 0; a < 3; ++a)
	{
		mins[a] = LittleFloat (l.hdr->scale_origin[a]);
		maxs[a] = mins[a] + 255.0f * LittleFloat (l.hdr->scale[a]);
	}
	byte(*hat_norm)[HAT_VERTS] = (byte(*)[HAT_VERTS])malloc ((size_t)HAT_VERTS * (size_t)l.num_poses);
	if (!hat_norm)
	{
		free (f0);
		free (head);
		free (fit_p);
		free (fit_q);
		goto done;
	}
	for (int k = 0; k < num_head; ++k)
		VectorCopy (f0[head[k]], fit_p[k]);
	for (int pose = 0; pose < l.num_poses; ++pose)
	{
		for (int k = 0; k < num_head; ++k)
			Festive_Decode (src, &l, pose, head[k], fit_q[k]);
		float rot[3][3], cp[3], cq[3];
		Festive_RigidFit ((const float(*)[3])fit_p, (const float(*)[3])fit_q, num_head, rot, cp, cq);
		for (int i = 0; i < HAT_VERTS; ++i)
		{
			float d[3], n[3], *o = hat_at[pose * HAT_VERTS + i];
			VectorSubtract (hat[i], cp, d);
			for (int a = 0; a < 3; ++a)
			{
				o[a] = rot[a][0] * d[0] + rot[a][1] * d[1] + rot[a][2] * d[2] + cq[a];
				n[a] = rot[a][0] * hat_n[i][0] + rot[a][1] * hat_n[i][1] + rot[a][2] * hat_n[i][2];
				mins[a] = q_min (mins[a], o[a]);
				maxs[a] = q_max (maxs[a], o[a]);
			}
			hat_norm[pose][i] = (byte)Festive_NearestNormal (n);
		}
	}
	free (f0);
	free (head);
	free (fit_p);
	free (fit_q);

	// the new model: skins taller by the hat's rows, the hat's vertices and triangles added, every
	// pose quantized again to the new bounds
	const int	 nh = h + HAT_ROWS;
	const size_t skin_bytes = (size_t)w * (size_t)h, new_skin_bytes = (size_t)w * (size_t)nh;
	size_t		 skin_count = 0, skin_meta = 0;
	{
		size_t at = l.skins_at;
		for (int s = 0; s < l.numskins; ++s)
		{
			const int type = Festive_Int (src + at);
			int		  count = 1;
			at += 4;
			skin_meta += 4;
			if (type != ALIAS_SKIN_SINGLE)
			{
				count = Festive_Int (src + at);
				at += 4 + 4 * (size_t)count;
				skin_meta += 4 + 4 * (size_t)count;
			}
			at += (size_t)count * skin_bytes;
			skin_count += (size_t)count;
		}
	}
	const size_t pose_bytes = (size_t)(nv + HAT_VERTS) * sizeof (trivertx_t);
	const size_t out_size = sizeof (mdl_t) + skin_meta + skin_count * new_skin_bytes + (size_t)(nv + HAT_VERTS) * sizeof (stvert_t) +
							(size_t)(nt + HAT_TRIS) * sizeof (dtriangle_t) + (l.end - l.frames_at) + (size_t)l.num_poses * HAT_VERTS * sizeof (trivertx_t);
	out = (byte *)calloc (1, out_size);
	if (!out)
	{
		free (hat_norm);
		goto done;
	}
	mdl_t *oh = (mdl_t *)out;
	memcpy (oh, l.hdr, sizeof (mdl_t));
	vec3_t scale;
	float  bound = 0.0f;
	for (int a = 0; a < 3; ++a)
	{
		scale[a] = q_max ((maxs[a] - mins[a]) / 255.0f, 1e-4f);
		oh->scale[a] = LittleFloat (scale[a]);
		oh->scale_origin[a] = LittleFloat (mins[a]);
		bound += q_max (mins[a] * mins[a], maxs[a] * maxs[a]);
	}
	oh->boundingradius = LittleFloat (sqrtf (bound));
	oh->skinheight = LittleLong (nh);
	oh->numverts = LittleLong (nv + HAT_VERTS);
	oh->numtris = LittleLong (nt + HAT_TRIS);

	// skins: the costume over the player's own, then the hat's felt and fur
	int	  cw = 0, ch = 0, hw = 0, hh = 0;
	byte *costume = Festive_LoadLmp (recipe->costume, &cw, &ch);
	byte *hattex = Festive_LoadLmp (recipe->hat, &hw, &hh);
	if (costume && (cw != w || ch != h)) // made for another grunt: its own clothes stay
	{
		Mem_Free (costume);
		costume = NULL;
	}
	size_t at = l.skins_at, o = sizeof (mdl_t);
	for (int s = 0; s < l.numskins; ++s)
	{
		const int type = Festive_Int (src + at);
		int		  count = 1;
		memcpy (out + o, src + at, 4);
		at += 4;
		o += 4;
		if (type != ALIAS_SKIN_SINGLE)
		{
			count = Festive_Int (src + at);
			memcpy (out + o, src + at, 4 + 4 * (size_t)count);
			at += 4 + 4 * (size_t)count;
			o += 4 + 4 * (size_t)count;
		}
		for (int k = 0; k < count; ++k, at += skin_bytes, o += new_skin_bytes)
		{
			memcpy (out + o, src + at, skin_bytes);
			if (costume)
				for (size_t p = 0; p < skin_bytes; ++p)
					if (costume[8 + p] != 255)
						out[o + p] = costume[8 + p];
			for (int y = 0; y < HAT_ROWS; ++y)
				for (int x = 0; x < w; ++x)
					out[o + skin_bytes + (size_t)(y * w + x)] =
						hattex ? hattex[8 + (y * hh / HAT_ROWS) * hw + (x * hw / w)] : (y < HAT_ROWS / 2 ? 251 : 254);
		}
	}
	if (costume)
		Mem_Free (costume);
	if (hattex)
		Mem_Free (hattex);

	// texture coordinates and triangles: the model's own, then the hat's
	memcpy (out + o, src + l.st_at, (size_t)nv * sizeof (stvert_t));
	o += (size_t)nv * sizeof (stvert_t);
	for (int i = 0; i < HAT_VERTS; ++i, o += sizeof (stvert_t))
	{
		const stvert_t st = {0, LittleLong (hat_s[i]), LittleLong (hat_t[i])};
		memcpy (out + o, &st, sizeof (st));
	}
	memcpy (out + o, src + l.tris_at, (size_t)nt * sizeof (dtriangle_t));
	o += (size_t)nt * sizeof (dtriangle_t);
	{
		// Quake winds triangles clockwise seen from the front
		int tri[HAT_TRIS][3], n = 0;
#define RING(k, j) (nv + (k) * HAT_SIDES + ((j) % HAT_SIDES))
		for (int k = 0; k < HAT_RINGS - 1; ++k)
			for (int j = 0; j < HAT_SIDES; ++j)
			{
				tri[n][0] = RING (k, j), tri[n][1] = RING (k + 1, j), tri[n][2] = RING (k, j + 1), ++n;
				tri[n][0] = RING (k, j + 1), tri[n][1] = RING (k + 1, j), tri[n][2] = RING (k + 1, j + 1), ++n;
			}
		for (int j = 0; j < HAT_SIDES; ++j)
			tri[n][0] = RING (HAT_RINGS - 1, j), tri[n][1] = nv + tip, tri[n][2] = RING (HAT_RINGS - 1, j + 1), ++n;
		for (int j = 1; j < HAT_SIDES - 1; ++j) // under the brim
			tri[n][0] = RING (0, 0), tri[n][1] = RING (0, j + 1), tri[n][2] = RING (0, j), ++n;
#undef RING
		static const int pairs[4][2] = {{0, 2}, {2, 1}, {1, 3}, {3, 0}};
		const int		 p = nv + tip + 1;
		for (int j = 0; j < 4; ++j)
		{
			tri[n][0] = p + pairs[j][0], tri[n][1] = p + 4, tri[n][2] = p + pairs[j][1], ++n;
			tri[n][0] = p + pairs[j][1], tri[n][1] = p + 5, tri[n][2] = p + pairs[j][0], ++n;
		}
		for (int i = 0; i < n; ++i, o += sizeof (dtriangle_t))
		{
			const dtriangle_t t = {LittleLong (1), {LittleLong (tri[i][0]), LittleLong (tri[i][1]), LittleLong (tri[i][2])}};
			memcpy (out + o, &t, sizeof (t));
		}
	}

	// frames: headers and group intervals as they were, every pose quantized again with its hat
	at = l.frames_at;
	int pose = 0;
	for (int f = 0; f < LittleLong (l.hdr->numframes); ++f)
	{
		const int type = Festive_Int (src + at);
		int		  count = 1;
		memcpy (out + o, src + at, 4);
		at += 4;
		o += 4;
		if (type != ALIAS_SINGLE)
		{
			count = Festive_Int (src + at);
			const size_t meta = sizeof (daliasgroup_t) + 4 * (size_t)count;
			memcpy (out + o, src + at, meta);
			memset (out + o + offsetof (daliasgroup_t, bboxmin), 0, sizeof (trivertx_t));
			memset (out + o + offsetof (daliasgroup_t, bboxmax), 255, sizeof (trivertx_t));
			at += meta;
			o += meta;
		}
		for (int k = 0; k < count; ++k, ++pose)
		{
			daliasframe_t *fr = (daliasframe_t *)(out + o);
			memcpy (fr, src + at, sizeof (daliasframe_t));
			at += sizeof (daliasframe_t);
			o += sizeof (daliasframe_t);
			trivertx_t *tv = (trivertx_t *)(out + o);
			byte		lo[3] = {255, 255, 255}, hi[3] = {0, 0, 0};
			for (int i = 0; i < nv + HAT_VERTS; ++i)
			{
				float p[3];
				if (i < nv)
				{
					Festive_Decode (src, &l, pose, i, p);
					tv[i].lightnormalindex = ((const trivertx_t *)(src + l.pose_at[pose]))[i].lightnormalindex;
				}
				else
				{
					VectorCopy (hat_at[pose * HAT_VERTS + i - nv], p);
					tv[i].lightnormalindex = hat_norm[pose][i - nv];
				}
				for (int a = 0; a < 3; ++a)
				{
					tv[i].v[a] = (byte)CLAMP (0, (int)floorf ((p[a] - mins[a]) / scale[a] + 0.5f), 255);
					lo[a] = q_min (lo[a], tv[i].v[a]);
					hi[a] = q_max (hi[a], tv[i].v[a]);
				}
			}
			memcpy (fr->bboxmin.v, lo, 3);
			memcpy (fr->bboxmax.v, hi, 3);
			at += (size_t)nv * sizeof (trivertx_t);
			o += pose_bytes;
		}
	}
	free (hat_norm);
	*generated_size = o;
	if (o != out_size)
	{
		free (out);
		out = NULL;
	}

done:
	free (hat_at);
	free (l.pose_at);
	Mem_Free (src);
	return out;
}

/*
The seal's beam: the player's progs/bolt2.mdl in plain greys, no fullbright pixels left, so that
CL_Festive_Light can tint it magenta as it draws it (the Quake palette has no strong magenta, and
no fullbright pink at all).
*/
static byte *Festive_SealBolt (unsigned int *path_id, size_t *generated_size)
{
	byte *src = COM_LoadFile ("progs/bolt2.mdl", path_id);
	if (!src)
		return NULL;
	const size_t size = (size_t)com_filesize;
	mdl_layout_t l;
	byte		*out = NULL;
	if (Festive_Layout (src, size, &l))
	{
		out = Festive_Owned (src, size);
		*generated_size = size;
		size_t at = l.skins_at;
		for (int s = 0; out && s < l.numskins; ++s)
		{
			const int type = Festive_Int (out + at);
			int		  count = 1;
			at += 4;
			if (type != ALIAS_SKIN_SINGLE)
			{
				count = Festive_Int (out + at);
				at += 4 + 4 * (size_t)count;
			}
			for (size_t p = 0; p < (size_t)count * (size_t)(l.w * l.h); ++p, ++at)
			{
				byte *px = out + at;
				if (*px >= 252) // the bolt's white core
					*px = 15;
				else if (*px >= 244 && *px <= 246) // its light blues
					*px = (byte)(12 + (*px - 244));
				else if (*px >= 32 && *px <= 47) // its blues: darker towards the edge
					*px = (byte)(4 + (47 - *px) / 3);
			}
		}
	}
	free (l.pose_at);
	Mem_Free (src);
	return out;
}

/*
Called by Mod_LoadModel for every model it loads: the generated festive models, as a malloc'd
buffer, or NULL for every other name.
*/
byte *Mod_GenerateFestiveModel (const char *name, unsigned int *path_id, size_t *generated_size)
{
	if (strncmp (name, "progs/workshop/", 15))
		return NULL;
	for (size_t i = 0; i < countof (elf_recipes); ++i)
		if (!strcmp (name, elf_recipes[i].name))
			return Festive_Elf (&elf_recipes[i], path_id, generated_size);
	if (!strcmp (name, SEAL_BOLT))
		return Festive_SealBolt (path_id, generated_size);
	return NULL;
}

/*
==============================================================================

SERVER

==============================================================================
*/

static const char *const seal_barks[] = {"workshop/seal_bark1.wav", "workshop/seal_bark2.wav", "workshop/seal_bark3.wav"};
#define SEAL_SQUEAL "workshop/seal_squeal.wav"
#define NUM_BARKS	((int)countof (seal_barks))

static qboolean festive_precached, have_seal, have_barks;
static int		elf_from[countof (elf_recipes)], elf_to[countof (elf_recipes)]; // the progs' model index, the elf's
static struct
{
	double next_bark;
	int	   was_firing;
} festive_players[MAX_SCOREBOARD + 1];

// The model's index if the map precached it, else 0 (SV_ModelIndex stops the server instead).
static int Festive_Precached (const char *name)
{
	for (int i = 1; i < MAX_MODELS && sv.model_precache[i]; ++i)
		if (!strcmp (sv.model_precache[i], name))
			return i;
	return 0;
}

static int	   seal_index;
static double  elves_checked;
static qboolean festive_reload; // a saved game was loaded: its precache list replaces ours

// True when a generated festive model really loads here (a mod's own grunt may be one it cannot read).
static qboolean Festive_Usable (const char *name)
{
	return Mod_ForName (name, false) != NULL;
}

// The seal's sounds are all in the precache list (a saved game made without them has not).
static qboolean Festive_SoundPrecached (void)
{
	int found = 0;
	for (int i = 1; i < MAX_SOUNDS && sv.sound_precache[i]; ++i)
	{
		if (!strcmp (sv.sound_precache[i], SEAL_SQUEAL))
			++found;
		for (int k = 0; k < NUM_BARKS; ++k)
			if (!strcmp (sv.sound_precache[i], seal_barks[k]))
				++found;
	}
	return found == NUM_BARKS + 1;
}

// The fewest models any client in the game can take (an index at or past it would not reach them).
static unsigned int Festive_ModelLimit (void)
{
	unsigned int limit = MAX_MODELS;
	for (int i = 0; i < svs.maxclients; ++i)
		if (svs.clients[i].active && svs.clients[i].limit_models)
			limit = q_min (limit, svs.clients[i].limit_models);
	return limit;
}

// Elves for the monsters the map has precached so far (a monster spawned later precaches its own).
static void Festive_FindElves (void)
{
	elves_checked = qcvm ? qcvm->time : 0.0;
	for (size_t i = 0; i < countof (elf_recipes); ++i)
		if (!elf_to[i] && COM_FileExists (elf_recipes[i].hat, NULL) && (elf_from[i] = Festive_Precached (elf_recipes[i].source)) &&
			Festive_Usable (elf_recipes[i].name))
			elf_to[i] = Festive_Precached (elf_recipes[i].name) ? Festive_Precached (elf_recipes[i].name) : SV_Precache_Model (elf_recipes[i].name);
}

static qboolean Festive_Active (void)
{
	return festive_precached && terrain_active && terrain_festive.value;
}

// While a drg* map loads, after its own entities spawned (so the progs' models are precached).
void SV_Festive_Precache (void)
{
	festive_precached = have_seal = have_barks = false;
	memset (elf_from, 0, sizeof (elf_from));
	memset (elf_to, 0, sizeof (elf_to));
	memset (festive_players, 0, sizeof (festive_players));
	if (!terrain_festive.value)
		return;
	festive_precached = true;
	// elves where the engine's costumes are, and only of the monsters this map has
	Festive_FindElves ();
	seal_index = COM_FileExists (SEAL_VIEWMODEL, NULL) ? SV_Precache_Model (SEAL_VIEWMODEL) : 0;
	have_seal = seal_index != 0;
	if (have_seal && COM_FileExists ("progs/bolt2.mdl", NULL) && Festive_Usable (SEAL_BOLT))
		SV_Precache_Model (SEAL_BOLT); // clients draw the player's lightning with it when they see it precached
	have_barks = COM_FileExists (va ("sound/%s", SEAL_SQUEAL), NULL);
	for (int i = 0; i < NUM_BARKS; ++i)
		have_barks &= COM_FileExists (va ("sound/%s", seal_barks[i]), NULL);
	if (have_barks)
	{
		for (int i = 0; i < NUM_BARKS; ++i)
			SV_Precache_Sound (seal_barks[i]);
		SV_Precache_Sound (SEAL_SQUEAL);
	}
}

// The Thunderbolt itself is out (not some other gun a mod keeps in its slot, nor no weapon at all).
static qboolean Festive_SealOut (const edict_t *ent)
{
	const char *model = PR_GetString (ent->v.weaponmodel);
	const size_t len = strlen (model);
	return have_seal && (int)ent->v.weapon == IT_LIGHTNING && ent->v.health > 0 && len >= 11 && !strcmp (model + len - 11, "v_light.mdl");
}

/*
The seal in place of the Thunderbolt in the player's hands: frames 0-7 its wriggle, 8-11 squirming
as it fires (the progs' weaponframe is not 0 while the lightning fires).
*/
int SV_Festive_ViewModel (client_t *client, int *modelindex, float *frame)
{
	const edict_t *ent = client->edict;
	if (!Festive_Active () || !ent || !Festive_SealOut (ent) || !seal_index || (unsigned int)seal_index >= client->limit_models)
		return 0;
	*modelindex = seal_index;
	*frame = ent->v.weaponframe ? 8.0f + (float)((int)(qcvm->time * 12.0) & 3) : (float)((int)(qcvm->time * 10.0) & 7);
	return 1;
}

// Once a server frame: elves are dressed as they appear; held seals bark.
void SV_Festive_Frame (void)
{
	if (!Festive_Active ())
		return;
	if (festive_reload)
	{
		// the save's own list: find our models in it again (or add them)
		festive_reload = false;
		memset (elf_from, 0, sizeof (elf_from));
		memset (elf_to, 0, sizeof (elf_to));
		seal_index = Festive_Precached (SEAL_VIEWMODEL);
		if (!seal_index && COM_FileExists (SEAL_VIEWMODEL, NULL))
			seal_index = SV_Precache_Model (SEAL_VIEWMODEL);
		have_seal = seal_index != 0;
		if (have_barks && !Festive_SoundPrecached ())
			have_barks = false; // a save made without them: no barks rather than a missing sound
		Festive_FindElves ();
	}
	if (qcvm->time > elves_checked + 1.0 || qcvm->time < elves_checked)
		Festive_FindElves ();
	const unsigned int limit = Festive_ModelLimit ();
	for (int e = svs.maxclients + 1; e < qcvm->num_edicts; ++e)
	{
		edict_t *ed = EDICT_NUM (e);
		const int index = (int)ed->v.modelindex;
		if (ed->free || !index)
			continue;
		for (size_t i = 0; i < countof (elf_recipes); ++i)
			if (index == elf_from[i] && elf_to[i] && (unsigned int)elf_to[i] < limit)
			{
				ed->v.model = PR_SetEngineString (elf_recipes[i].name);
				ed->v.modelindex = elf_to[i];
				break;
			}
	}
	if (!have_barks)
		return;
	for (int i = 1; i <= svs.maxclients && i <= MAX_SCOREBOARD; ++i)
	{
		edict_t *ent = EDICT_NUM (i);
		if (!svs.clients[i - 1].active || !Festive_SealOut (ent))
		{
			festive_players[i].was_firing = 0;
			continue;
		}
		const int firing = ent->v.weaponframe != 0;
		if (firing && !festive_players[i].was_firing)
		{
			SV_StartSound (ent, NULL, CHAN_AUTO, SEAL_SQUEAL, 230, ATTN_NORM);
			festive_players[i].next_bark = qcvm->time + 1.5 + (COM_Rand () % 100) * 0.03;
		}
		else if (qcvm->time >= festive_players[i].next_bark)
		{
			if (festive_players[i].next_bark > 0)
				SV_StartSound (ent, NULL, CHAN_AUTO, seal_barks[COM_Rand () % NUM_BARKS], firing ? 220 : 160, ATTN_NORM);
			festive_players[i].next_bark = qcvm->time + (firing ? 1.2 : 3.5) + (COM_Rand () % 100) * (firing ? 0.015 : 0.05);
		}
		festive_players[i].was_firing = firing;
	}
}

// A saved game is about to be loaded over this map: its precache list will replace the one our
// indices point into.
void SV_Festive_LoadingSave (void)
{
	festive_reload = true;
}

void SV_Festive_Init (void)
{
	Cvar_RegisterVariable (&terrain_festive);
}

/*
==============================================================================

CLIENT

==============================================================================
*/

// The seal's eyes in its model's own units (Misc/workshop_assets/v_seal), left then right.
static const float seal_eyes[2][3] = {{SEAL_EYE_X, SEAL_EYE_Y, SEAL_EYE_Z}, {SEAL_EYE_X, -SEAL_EYE_Y, SEAL_EYE_Z}};

static struct
{
	float  eyes[2][3];
	double when;
} seal_view;

static qboolean Festive_IsModel (const qmodel_t *m, const char *name)
{
	return m && !strcmp (m->name, name);
}

// The model a player's lightning is drawn with: the seal's beam when the server precached it.
qmodel_t *CL_Festive_BeamModel (int ent)
{
	if (ent < 1 || ent > cl.maxclients || !terrain_client)
		return NULL;
	for (int i = 1; i < MAX_MODELS && cl.model_precache[i]; ++i)
		if (Festive_IsModel (cl.model_precache[i], SEAL_BOLT))
			return cl.model_precache[i];
	return NULL;
}

// The renderer, drawing the view's weapon: where the seal's eyes are this frame.
void CL_Festive_NoteViewModel (const entity_t *e, const aliashdr_t *hdr, const float matrix[16])
{
	if (e != &cl.viewent || !Festive_IsModel (e->model, SEAL_VIEWMODEL) || !hdr)
		return;
	for (int k = 0; k < 2; ++k)
	{
		// the matrix takes the model's packed (0-255) coordinates
		float p[3];
		for (int a = 0; a < 3; ++a)
			p[a] = (seal_eyes[k][a] - hdr->scale_origin[a]) / (hdr->scale[a] ? hdr->scale[a] : 1.0f);
		for (int a = 0; a < 3; ++a)
			seal_view.eyes[k][a] = matrix[a] * p[0] + matrix[4 + a] * p[1] + matrix[8 + a] * p[2] + matrix[12 + a];
	}
	seal_view.when = realtime;
}

// True, with both eyes, while the local player's seal is drawn: its beams leave from them.
qboolean CL_Festive_SealEyes (float eyes[2][3])
{
	if (!Festive_IsModel (cl.viewent.model, SEAL_VIEWMODEL) || realtime - seal_view.when > 0.25)
		return false;
	for (int k = 0; k < 2; ++k)
	{
		if (!isfinite (seal_view.eyes[k][0]) || !isfinite (seal_view.eyes[k][1]) || !isfinite (seal_view.eyes[k][2]))
			return false;
		VectorCopy (seal_view.eyes[k], eyes[k]);
	}
	return true;
}

// The light a festive model is drawn with: the seal's beams glow magenta whatever the light; the seal
// and the ice seal statue are never darker than a soft glow.
void CL_Festive_Light (const entity_t *e, float light[3])
{
	float glow = 0.0f;
	if (!e->model || strncmp (e->model->name, "progs/", 6))
		return;
	if (Festive_IsModel (e->model, SEAL_BOLT))
	{
		static const float magenta[3] = {0.95f, 0.14f, 0.85f};
		for (int c = 0; c < 3; ++c)
			light[c] = magenta[c];
		return;
	}
	if (Festive_IsModel (e->model, SEAL_VIEWMODEL))
		glow = 0.75f;
	else if (Festive_IsModel (e->model, "progs/hyperborea/statue_iceseal.mdl"))
		glow = 0.6f;
	for (int c = 0; c < 3; ++c)
		light[c] = q_max (light[c], glow);
}
