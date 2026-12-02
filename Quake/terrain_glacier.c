/*
 * Glacier cave generator (Karst recipe 7).
 *
 * A port of the browser procgen lab: a mission graph (entrance, a two-tier
 * moulin atrium, three combat galleries, a supply pocket and extraction) is
 * laid out by a small force solve, each room is built from an archetype as a
 * list of signed-distance primitives, meltwater tunnels (sometimes braided)
 * join the rooms, and the primitives are evaluated into a multimaterial field
 * that is written into the shared terrain lattice. The lab is a quick visual
 * check of the same structure, not a seed-compatible reference.
 *
 * Every peer must produce identical bytes for the base hash. The generator uses
 * doubles but only the correctly rounded IEEE operations (+, -, *, /, sqrt,
 * floor); the trigonometry below is polynomial, and contraction into fused
 * multiply-adds is switched off for this file.
 *
 * This file is distributed under the same terms as the rest of the engine
 * (GPL-2.0-or-later).
 */
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(__GNUC__)
#pragma GCC optimize("fp-contract=off")
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

#include "terrain.h"
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define G_PI	 3.14159265358979323846
#define G_TAU	 6.28318530717958647692
#define TIER_DZ	 176.0
#define FAR		 96.0 // field clamp, Quake units
#define SPINE_HW 32.0
#define SPINE_H	 72.0
#define TAN26	 0.48773258856586144
#define TAN27	 0.50952544949442879
#define TAN32	 0.62486935190932746

// Lab materials, mapped to the terrain's materials when written (the ice biome
// draws rock as glacier ice, dirt as packed snow and gold as old blue ice).
enum
{
	M_ICE,
	M_GRAVEL,
	M_BLOCK,
	M_FILL,
	M_CLEARICE,
	M_POOL,
	M_BEACON,
	M_ROCK
};
static const uint8_t glacier_material[] = {
	[M_ICE] = TERRAIN_MAT_ROCK,		 [M_GRAVEL] = TERRAIN_MAT_DIRT, [M_BLOCK] = TERRAIN_MAT_GOLD,  [M_FILL] = TERRAIN_MAT_DIRT,
	[M_CLEARICE] = TERRAIN_MAT_GOLD, [M_POOL] = TERRAIN_MAT_GOLD,	[M_BEACON] = TERRAIN_MAT_GOLD, [M_ROCK] = TERRAIN_MAT_GOLD,
};

/* ---------------- deterministic math ---------------- */

static double Clampd (double x, double a, double b)
{
	return x < a ? a : x > b ? b : x;
}
static double Mind (double a, double b)
{
	return a < b ? a : b;
}
static double Maxd (double a, double b)
{
	return a > b ? a : b;
}
static double Hyp2 (double x, double y)
{
	return sqrt (x * x + y * y);
}
static double Hyp3 (double x, double y, double z)
{
	return sqrt (x * x + y * y + z * z);
}
static double Sq (double x)
{
	return x * x;
}

static double GSin (double x)
{
	x -= G_TAU * floor (x / G_TAU + 0.5); // [-pi, pi]
	if (x > G_PI * 0.5)
		x = G_PI - x;
	else if (x < -G_PI * 0.5)
		x = -G_PI - x;
	const double x2 = x * x;
	double		 s = 1.0 / 6227020800.0; // 1/13!
	s = s * x2 - 1.0 / 39916800.0;
	s = s * x2 + 1.0 / 362880.0;
	s = s * x2 - 1.0 / 5040.0;
	s = s * x2 + 1.0 / 120.0;
	s = s * x2 - 1.0 / 6.0;
	s = s * x2 + 1.0;
	return s * x;
}
static double GCos (double x)
{
	return GSin (x + G_PI * 0.5);
}
static double GAtanSmall (double x) // |x| <= 0.42
{
	const double x2 = x * x;
	double		 s = 0.0, term = 1.0;
	for (int k = 0; k < 16; ++k)
	{
		s += term / (2 * k + 1);
		term *= -x2;
	}
	return s * x;
}
static double GAtan (double x)
{
	const bool neg = x < 0;
	if (neg)
		x = -x;
	bool inv = false;
	if (x > 1.0)
	{
		x = 1.0 / x;
		inv = true;
	}
	const double h = x / (1.0 + sqrt (1.0 + x * x)); // atan x = 2 atan h, h <= 0.4143
	double		 a = 2.0 * GAtanSmall (h);
	if (inv)
		a = G_PI * 0.5 - a;
	return neg ? -a : a;
}
static double GAtan2 (double y, double x)
{
	if (x > 0)
		return GAtan (y / x);
	if (x < 0)
		return y >= 0 ? GAtan (y / x) + G_PI : GAtan (y / x) - G_PI;
	return y > 0 ? G_PI * 0.5 : y < 0 ? -G_PI * 0.5 : 0.0;
}
static double GRound (double x)
{
	return floor (x + 0.5);
}

/* ---------------- random ---------------- */

static uint32_t Hash32 (uint32_t a, uint32_t b)
{
	uint32_t h = (a * 0x9E3779B1u) ^ ((b + 0x7F4A7C15u) * 0x85EBCA77u);
	h ^= h >> 15;
	h *= 0x2C1B3C6Du;
	h ^= h >> 12;
	h *= 0x297A2D39u;
	h ^= h >> 15;
	return h;
}

typedef struct
{
	uint32_t s;
} grng_t;

static grng_t Rng (uint32_t seed)
{
	grng_t r = {seed};
	return r;
}
static double Rf (grng_t *r)
{
	r->s += 0x6D2B79F5u;
	uint32_t t = r->s;
	t = (t ^ (t >> 15)) * (t | 1u);
	t ^= t + (t ^ (t >> 7)) * (t | 61u);
	return (double)(t ^ (t >> 14)) / 4294967296.0;
}
static double Rr (grng_t *r, double a, double b)
{
	return a + (b - a) * Rf (r);
}
static int Ri (grng_t *r, int a, int b)
{
	return a + (int)floor (Rf (r) * (b - a + 1));
}
static double Rsign (grng_t *r)
{
	return Rf (r) < 0.5 ? -1.0 : 1.0;
}

/* ---------------- noise ---------------- */

typedef struct
{
	uint32_t nseed;
} gnoise_t;

static double VHash (const gnoise_t *g, int ix, int iy, int iz)
{
	uint32_t h = (uint32_t)ix * 374761393u + (uint32_t)iy * 668265263u + (uint32_t)iz * 1274126177u + g->nseed * 1442695041u;
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= h >> 16;
	return (double)(h & 0xffff) / 32767.5 - 1.0;
}
static double Fade (double f)
{
	return f * f * f * (f * (f * 6 - 15) + 10);
}
static double VNoise (const gnoise_t *g, double x, double y, double z)
{
	const double fx0 = floor (x), fy0 = floor (y), fz0 = floor (z);
	const int	 ix = (int)fx0, iy = (int)fy0, iz = (int)fz0;
	const double ux = Fade (x - fx0), uy = Fade (y - fy0), uz = Fade (z - fz0);
	const double a = VHash (g, ix, iy, iz), b = VHash (g, ix + 1, iy, iz), c = VHash (g, ix, iy + 1, iz), d = VHash (g, ix + 1, iy + 1, iz);
	const double e = VHash (g, ix, iy, iz + 1), f = VHash (g, ix + 1, iy, iz + 1), h1 = VHash (g, ix, iy + 1, iz + 1), h2 = VHash (g, ix + 1, iy + 1, iz + 1);
	const double x1 = a + (b - a) * ux, x2 = c + (d - c) * ux, x3 = e + (f - e) * ux, x4 = h1 + (h2 - h1) * ux;
	const double y1 = x1 + (x2 - x1) * uy, y2 = x3 + (x4 - x3) * uy;
	return y1 + (y2 - y1) * uz;
}
static double Fbm (const gnoise_t *g, double x, double y, double z)
{
	const double s = 1.0 / 170.0;
	return VNoise (g, x * s, y * s, z * s) * 0.62 + VNoise (g, x * s * 2.03 + 17.1, y * s * 2.03, z * s * 2.03) * 0.28 +
		   VNoise (g, x * s * 4.1, y * s * 4.1 + 31.7, z * s * 4.1) * 0.14;
}

static uint32_t H3 (const gnoise_t *g, int ix, int iy, int iz, uint32_t salt)
{
	uint32_t h = ((uint32_t)ix * 0x8da6b343u) ^ ((uint32_t)iy * 0xd8163841u) ^ ((uint32_t)iz * 0xcb1ab31fu) ^ ((salt + g->nseed) * 0x165667b1u);
	h ^= h >> 15;
	h *= 0x2C1B3C6Du;
	h ^= h >> 12;
	h *= 0x297A2D39u;
	h ^= h >> 15;
	return h;
}

typedef struct
{
	double	 f1, sx, sy, sz;
	uint32_t id;
} gvor_t;

// Anisotropic cellular noise: F1 in scaled units, the nearest site in world units and its id.
static void Voronoi (const gnoise_t *g, double x, double y, double z, double sx, double sy, double sz, uint32_t salt, gvor_t *out)
{
	const double X = x / sx, Y = y / sy, Z = z / sz;
	const int	 ix = (int)floor (X), iy = (int)floor (Y), iz = (int)floor (Z);
	double		 f1 = 1e9, bx = 0, by = 0, bz = 0;
	uint32_t	 bid = 0;
	for (int k = -1; k <= 1; ++k)
		for (int j = -1; j <= 1; ++j)
			for (int i = -1; i <= 1; ++i)
			{
				const int	   cx = ix + i, cy = iy + j, cz = iz + k;
				const uint32_t h = H3 (g, cx, cy, cz, salt);
				const double   px = cx + 0.1 + 0.8 * ((h & 1023) / 1023.0), py = cy + 0.1 + 0.8 * (((h >> 10) & 1023) / 1023.0),
							 pz = cz + 0.1 + 0.8 * (((h >> 20) & 1023) / 1023.0);
				const double d = Sq (px - X) + Sq (py - Y) + Sq (pz - Z);
				if (d < f1)
				{
					f1 = d;
					bx = px;
					by = py;
					bz = pz;
					bid = h;
				}
			}
	out->f1 = sqrt (f1);
	out->sx = bx * sx;
	out->sy = by * sy;
	out->sz = bz * sz;
	out->id = bid;
}

static double SMax (double a, double b, double k)
{
	if (k <= 0)
		return a > b ? a : b;
	const double h = Clampd (0.5 + 0.5 * (b - a) / k, 0, 1);
	return a + (b - a) * h + k * h * (1 - h);
}
static double SMin (double a, double b, double k)
{
	if (k <= 0)
		return a < b ? a : b;
	const double h = Clampd (0.5 + 0.5 * (b - a) / k, 0, 1);
	return b + (a - b) * h - k * h * (1 - h);
}
static double SegDist2D (double px, double py, double ax, double ay, double bx, double by)
{
	const double dx = bx - ax, dy = by - ay, l2 = dx * dx + dy * dy;
	double		 t = l2 > 0 ? ((px - ax) * dx + (py - ay) * dy) / l2 : 0;
	t = Clampd (t, 0, 1);
	return Hyp2 (ax + dx * t - px, ay + dy * t - py);
}
static double Cross2 (double ox, double oy, double px, double py, double qx, double qy)
{
	return (px - ox) * (qy - oy) - (py - oy) * (qx - ox);
}
static double SegSegDist2D (const double *a, const double *b, const double *c, const double *d)
{
	const double d1 = Cross2 (a[0], a[1], b[0], b[1], c[0], c[1]), d2 = Cross2 (a[0], a[1], b[0], b[1], d[0], d[1]);
	const double d3 = Cross2 (c[0], c[1], d[0], d[1], a[0], a[1]), d4 = Cross2 (c[0], c[1], d[0], d[1], b[0], b[1]);
	if (((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0)))
		return 0;
	return Mind (
		Mind (SegDist2D (a[0], a[1], c[0], c[1], d[0], d[1]), SegDist2D (b[0], b[1], c[0], c[1], d[0], d[1])),
		Mind (SegDist2D (c[0], c[1], a[0], a[1], b[0], b[1]), SegDist2D (d[0], d[1], a[0], a[1], b[0], b[1])));
}

/* ---------------- primitives ---------------- */

enum
{
	GP_ELL,
	GP_CONE,
	GP_BOX,
	GP_CYL,
	GP_TUBE,
	GP_SPINE,
	GP_WEDGE,
	GP_OTUBE,
	GP_ARC
};

// stage 0 air (smooth union, may be noisy), 1 decor ice (smooth), 2 exact fill, 3 late air, 4 walkway
typedef struct
{
	uint8_t type, stage, mat;
	bool	noisy, shaft, structural, decor, mound, has_floor, has_ceil, has_fab, chunk;
	double	k, amp, famp, scal, facet;
	double	floor, ceil, fa, fb;
	double	bb[6];
	double	cx, cy, cz, rx, ry, rz, c, s;			   // ellipsoid; box and cylinder centres
	double	ax, ay, az, bx, by, bz, r1, r2;			   // cone, tubes, walkway
	double	hx, hy, hz, m[9], r;					   // box (r rounds), tube radius, cylinder rounding
	double	rad, hh;								   // cylinder
	double	ox, oy, oz, ux, uy, uz, L, h, w, over, cs; // wedge; oval tube axis
	double	rw, rh, sx, sy;							   // oval tube
	double	rin, rout, a0, span, zt0, zt1, zb0, zb1;   // arc
	int		ncuts;
	double	cuts[6][4], wa; // broken ice block
} gprim_t;

typedef struct
{
	gprim_t *v;
	int		 n, cap;
} gprims_t;

static gprim_t *PrimNew (gprims_t *list, int type, int stage)
{
	if (list->n == list->cap)
	{
		list->cap = list->cap ? list->cap * 2 : 256;
		list->v = (gprim_t *)realloc (list->v, (size_t)list->cap * sizeof (gprim_t));
	}
	gprim_t *q = &list->v[list->n++];
	memset (q, 0, sizeof (*q));
	q->type = (uint8_t)type;
	q->stage = (uint8_t)stage;
	q->mat = M_ICE;
	q->scal = q->facet = 1.0;
	return q;
}

static gprim_t *Ell (gprims_t *l, int stage, double cx, double cy, double cz, double rx, double ry, double rz, double theta)
{
	gprim_t		*q = PrimNew (l, GP_ELL, stage);
	const double m = Maxd (rx, ry);
	q->cx = cx, q->cy = cy, q->cz = cz, q->rx = rx, q->ry = ry, q->rz = rz;
	q->c = GCos (theta), q->s = GSin (theta);
	const double bb[6] = {cx - m, cy - m, cz - rz, cx + m, cy + m, cz + rz};
	memcpy (q->bb, bb, sizeof (bb));
	return q;
}
static void SegBox (gprim_t *q, const double *a, const double *b, double m)
{
	for (int i = 0; i < 3; ++i)
	{
		q->bb[i] = Mind (a[i], b[i]) - m;
		q->bb[i + 3] = Maxd (a[i], b[i]) + m;
	}
}
static gprim_t *Cone (gprims_t *l, int stage, const double *a, const double *b, double r1, double r2)
{
	gprim_t *q = PrimNew (l, GP_CONE, stage);
	q->ax = a[0], q->ay = a[1], q->az = a[2], q->bx = b[0], q->by = b[1], q->bz = b[2], q->r1 = r1, q->r2 = r2;
	SegBox (q, a, b, Maxd (r1, r2));
	return q;
}
static void RotMat (double yaw, double pitch, double roll, double out[9])
{
	const double cy = GCos (yaw), sy = GSin (yaw), cp = GCos (pitch), sp = GSin (pitch), cr = GCos (roll), sr = GSin (roll);
	const double R[9] = {cy * cp, cy * sp * sr - sy * cr, cy * sp * cr + sy * sr, sy * cp, sy * sp * sr + cy * cr, sy * sp * cr - cy * sr, -sp, cp * sr,
						 cp * cr};
	const double T[9] = {R[0], R[3], R[6], R[1], R[4], R[7], R[2], R[5], R[8]};
	memcpy (out, T, sizeof (T));
}
static void BoxBounds (gprim_t *q)
{
	const double e = Hyp3 (q->hx, q->hy, q->hz);
	const double bb[6] = {q->cx - e, q->cy - e, q->cz - e, q->cx + e, q->cy + e, q->cz + e};
	memcpy (q->bb, bb, sizeof (bb));
}
static gprim_t *Box (gprims_t *l, int stage, double cx, double cy, double cz, double hx, double hy, double hz, double yaw, double pitch, double roll)
{
	gprim_t *q = PrimNew (l, GP_BOX, stage);
	q->cx = cx, q->cy = cy, q->cz = cz, q->hx = hx, q->hy = hy, q->hz = hz;
	RotMat (yaw, pitch, roll, q->m);
	BoxBounds (q);
	return q;
}
static gprim_t *Cyl (gprims_t *l, int stage, double cx, double cy, double cz, double rad, double hh)
{
	gprim_t *q = PrimNew (l, GP_CYL, stage);
	q->cx = cx, q->cy = cy, q->cz = cz, q->rad = rad, q->hh = hh, q->r = 8;
	q->mat = M_FILL;
	const double bb[6] = {cx - rad, cy - rad, cz - hh, cx + rad, cy + rad, cz + hh};
	memcpy (q->bb, bb, sizeof (bb));
	return q;
}
static gprim_t *Tube (gprims_t *l, const double *a, const double *b, double fa, double fb, double r)
{
	gprim_t *q = PrimNew (l, GP_TUBE, 0);
	q->ax = a[0], q->ay = a[1], q->az = a[2], q->bx = b[0], q->by = b[1], q->bz = b[2], q->fa = fa, q->fb = fb, q->has_fab = true, q->r = r;
	q->k = 24;
	SegBox (q, a, b, r);
	return q;
}
static gprim_t *Spine (gprims_t *l, const double *a, const double *b)
{
	gprim_t *q = PrimNew (l, GP_SPINE, 4);
	q->ax = a[0], q->ay = a[1], q->az = a[2], q->bx = b[0], q->by = b[1], q->bz = b[2];
	const double m = SPINE_HW + 2;
	const double bb[6] = {Mind (a[0], b[0]) - m, Mind (a[1], b[1]) - m, Mind (a[2], b[2]) - 2,
						  Maxd (a[0], b[0]) + m, Maxd (a[1], b[1]) + m, Maxd (a[2], b[2]) + SPINE_H + 6};
	memcpy (q->bb, bb, sizeof (bb));
	return q;
}
// A ramp rising h over run L along (ux, uy) from (ox, oy, oz), solid below. Built as a value so a room can try candidates.
static gprim_t WedgeMake (double ox, double oy, double oz, double ux, double uy, double L, double h, double w, double over)
{
	gprim_t q;
	memset (&q, 0, sizeof (q));
	q.type = GP_WEDGE, q.stage = 2, q.mat = M_FILL, q.scal = q.facet = 1.0;
	q.ox = ox, q.oy = oy, q.oz = oz, q.ux = ux, q.uy = uy, q.L = L, q.h = h, q.w = w, q.over = over;
	q.cs = L / Hyp2 (L, h);
	const double ex = ox + ux * (L + over), ey = oy + uy * (L + over);
	const double bb[6] = {Mind (ox, ex) - w, Mind (oy, ey) - w, oz - 44, Maxd (ox, ex) + w, Maxd (oy, ey) + w, oz + h + 4};
	memcpy (q.bb, bb, sizeof (bb));
	return q;
}
static gprim_t *PrimPush (gprims_t *list, const gprim_t *q)
{
	gprim_t *d = PrimNew (list, q->type, q->stage);
	*d = *q;
	return d;
}
static gprim_t *OTube (gprims_t *l, const double *a, const double *b, double rw, double rh)
{
	gprim_t		*q = PrimNew (l, GP_OTUBE, 0);
	const double dx = b[0] - a[0], dy = b[1] - a[1], dz = b[2] - a[2];
	double		 L = Hyp3 (dx, dy, dz), Lh = Hyp2 (dx, dy);
	if (L == 0)
		L = 1;
	if (Lh == 0)
		Lh = 1;
	q->ax = a[0], q->ay = a[1], q->az = a[2], q->bx = b[0], q->by = b[1], q->bz = b[2], q->rw = rw, q->rh = rh;
	q->sx = -dy / Lh, q->sy = dx / Lh, q->ux = dx / L, q->uy = dy / L, q->uz = dz / L;
	q->k = 24;
	SegBox (q, a, b, Maxd (rw, rh));
	return q;
}
static gprim_t *OTubeF (gprims_t *l, const double *a, const double *b, double fa, double fb, double rw, double rh)
{
	gprim_t *q = OTube (l, a, b, rw, rh);
	q->fa = fa, q->fb = fb, q->has_fab = true;
	return q;
}
static gprim_t *
Arc (gprims_t *l, int stage, double cx, double cy, double rin, double rout, double a0, double span, double zt0, double zt1, double zb0, double zb1)
{
	gprim_t		*q = PrimNew (l, GP_ARC, stage);
	const double len = span * (rin + rout) / 2;
	q->cx = cx, q->cy = cy, q->rin = rin, q->rout = rout, q->a0 = a0, q->span = span, q->zt0 = zt0, q->zt1 = zt1, q->zb0 = zb0, q->zb1 = zb1;
	q->cs = len / Hyp2 (len, zt1 - zt0);
	q->mat = M_FILL;
	const double bb[6] = {cx - rout, cy - rout, Mind (zb0, zb1), cx + rout, cy + rout, Maxd (zt0, zt1)};
	memcpy (q->bb, bb, sizeof (bb));
	return q;
}
static void Noisy (gprim_t *q, double amp, double famp, double k, double scal, double facet)
{
	q->noisy = true;
	q->amp = amp, q->famp = famp, q->k = k, q->scal = scal, q->facet = facet;
}

/* ---------------- signed distances ---------------- */

static double SdEll (const double *p, const gprim_t *q)
{
	const double dx = p[0] - q->cx, dy = p[1] - q->cy, dz = p[2] - q->cz;
	const double u = dx * q->c + dy * q->s, v = -dx * q->s + dy * q->c;
	const double k0 = Hyp3 (u / q->rx, v / q->ry, dz / q->rz);
	const double k1 = Hyp3 (u / (q->rx * q->rx), v / (q->ry * q->ry), dz / (q->rz * q->rz));
	return k1 > 1e-9 ? k0 * (k0 - 1) / k1 : -Mind (q->rx, Mind (q->ry, q->rz));
}
static double Signd (double x)
{
	return x > 0 ? 1 : x < 0 ? -1 : 0;
}
static double SdRoundCone (const double *p, const gprim_t *q)
{
	const double bax = q->bx - q->ax, bay = q->by - q->ay, baz = q->bz - q->az;
	const double l2 = bax * bax + bay * bay + baz * baz, rr = q->r1 - q->r2, a2 = l2 - rr * rr, il2 = 1 / l2;
	const double pax = p[0] - q->ax, pay = p[1] - q->ay, paz = p[2] - q->az;
	const double y = pax * bax + pay * bay + paz * baz, z = y - l2;
	const double xx = pax * l2 - bax * y, xy = pay * l2 - bay * y, xz = paz * l2 - baz * y;
	const double x2 = xx * xx + xy * xy + xz * xz, y2 = y * y * l2, z2 = z * z * l2;
	const double k = Signd (rr) * rr * rr * x2;
	if (Signd (z) * a2 * z2 > k)
		return sqrt (x2 + z2) * il2 - q->r2;
	if (Signd (y) * a2 * y2 < k)
		return sqrt (x2 + y2) * il2 - q->r1;
	return (sqrt (x2 * a2 * il2) + y * rr) * il2 - q->r1;
}
static double SdBox (const gnoise_t *g, const double *p, const gprim_t *q)
{
	double x = p[0], y = p[1], z = p[2];
	if (q->chunk && q->wa > 0)
	{
		const double s = 1.0 / 46.0;
		x += q->wa * VNoise (g, x * s + 3.1, y * s, z * s);
		y += q->wa * VNoise (g, x * s, y * s + 7.7, z * s);
		z += q->wa * 0.6 * VNoise (g, x * s, y * s, z * s + 13.3);
	}
	const double  dx = x - q->cx, dy = y - q->cy, dz = z - q->cz;
	const double *m = q->m;
	const double  ux = m[0] * dx + m[1] * dy + m[2] * dz, uy = m[3] * dx + m[4] * dy + m[5] * dz, uz = m[6] * dx + m[7] * dy + m[8] * dz;
	const double  lx = fabs (ux) - q->hx, ly = fabs (uy) - q->hy, lz = fabs (uz) - q->hz;
	const double  ox = Maxd (lx, 0), oy = Maxd (ly, 0), oz = Maxd (lz, 0);
	double		  d = Hyp3 (ox, oy, oz) + Mind (Maxd (lx, Maxd (ly, lz)), 0) - q->r;
	for (int i = 0; i < q->ncuts; ++i)
		d = Maxd (d, ux * q->cuts[i][0] + uy * q->cuts[i][1] + uz * q->cuts[i][2] - q->cuts[i][3]);
	return d;
}
static double SdCyl (const double *p, const gprim_t *q)
{
	const double a = Hyp2 (p[0] - q->cx, p[1] - q->cy) - (q->rad - q->r), b = fabs (p[2] - q->cz) - (q->hh - q->r);
	return Mind (Maxd (a, b), 0) + Hyp2 (Maxd (a, 0), Maxd (b, 0)) - q->r;
}
static double SdTube (const double *p, const gprim_t *q)
{
	const double pax = p[0] - q->ax, pay = p[1] - q->ay, paz = p[2] - q->az;
	const double bax = q->bx - q->ax, bay = q->by - q->ay, baz = q->bz - q->az;
	const double t = Clampd ((pax * bax + pay * bay + paz * baz) / (bax * bax + bay * bay + baz * baz), 0, 1);
	return Hyp3 (pax - bax * t, pay - bay * t, paz - baz * t) - q->r;
}
static double TubeFloor (const double *p, const gprim_t *q)
{
	const double bax = q->bx - q->ax, bay = q->by - q->ay;
	const double t = Clampd (((p[0] - q->ax) * bax + (p[1] - q->ay) * bay) / (bax * bax + bay * bay + 1e-9), 0, 1);
	return q->fa + (q->fb - q->fa) * t;
}
static double SdSpine (const double *p, const gprim_t *q)
{
	const double bax = q->bx - q->ax, bay = q->by - q->ay, l2 = bax * bax + bay * bay;
	const double t = l2 > 0 ? Clampd (((p[0] - q->ax) * bax + (p[1] - q->ay) * bay) / l2, 0, 1) : 0;
	const double dh = Hyp2 (q->ax + bax * t - p[0], q->ay + bay * t - p[1]) - SPINE_HW;
	const double zf = q->az + (q->bz - q->az) * t;
	const double dv = fabs (p[2] - (zf + 2 + SPINE_H / 2)) - SPINE_H / 2;
	return Mind (Maxd (dh, dv), 0) + Hyp2 (Maxd (dh, 0), Maxd (dv, 0));
}
static double SdWedge (const double *p, const gprim_t *q)
{
	const double dx = p[0] - q->ox, dy = p[1] - q->oy, z = p[2] - q->oz;
	const double t = dx * q->ux + dy * q->uy, s = -dx * q->uy + dy * q->ux;
	const double d1 = -t, d2 = t - (q->L + q->over), d3 = fabs (s) - q->w;
	const double d4 = Maxd ((z - q->h * t / q->L) * q->cs, z - q->h), d5 = -40 - z;
	return Maxd (Maxd (Maxd (d1, d2), Maxd (d3, d4)), d5);
}
static double SdOTube (const double *p, const gprim_t *q)
{
	const double bax = q->bx - q->ax, bay = q->by - q->ay, baz = q->bz - q->az, l2 = bax * bax + bay * bay + baz * baz;
	const double pax = p[0] - q->ax, pay = p[1] - q->ay, paz = p[2] - q->az;
	const double t0 = (pax * bax + pay * bay + paz * baz) / l2, t = Clampd (t0, 0, 1);
	const double ox = pax - bax * t, oy = pay - bay * t, oz = paz - baz * t;
	const double along = (t0 - t) * sqrt (l2);
	const double side = ox * q->sx + oy * q->sy, vert = oz - (ox * q->ux + oy * q->uy) * q->uz;
	const double rm = Mind (q->rw, q->rh);
	const double k = Hyp3 (side / q->rw, vert / q->rh, along / rm);
	return (k - 1) * rm;
}
static double SdArc (const double *p, const gprim_t *q)
{
	const double dx = p[0] - q->cx, dy = p[1] - q->cy, r = Hyp2 (dx, dy);
	double		 da = GAtan2 (dy, dx) - q->a0;
	da -= floor (da / G_TAU) * G_TAU;
	double dang, t;
	if (da <= q->span)
	{
		dang = -Mind (da, q->span - da) * r;
		t = da / q->span;
	}
	else
	{
		dang = Mind (da - q->span, G_TAU - da) * r;
		t = (da - q->span < G_TAU - da) ? 1 : 0;
	}
	const double zt = q->zt0 + (q->zt1 - q->zt0) * t, zb = q->zb0 + (q->zb1 - q->zb0) * t;
	const double dr = Maxd (q->rin - r, r - q->rout);
	const double dz = Maxd ((p[2] - zt) * q->cs, zb - p[2]);
	return Mind (Maxd (dr, Maxd (dang, dz)), 0) + Hyp3 (Maxd (dr, 0), Maxd (dang, 0), Maxd (dz, 0));
}
static double PrimSd (const gnoise_t *g, const double *p, const gprim_t *q)
{
	switch (q->type)
	{
	case GP_ELL:
		return SdEll (p, q);
	case GP_CONE:
		return SdRoundCone (p, q);
	case GP_BOX:
		return SdBox (g, p, q);
	case GP_CYL:
		return SdCyl (p, q);
	case GP_TUBE:
		return SdTube (p, q);
	case GP_SPINE:
		return SdSpine (p, q);
	case GP_WEDGE:
		return SdWedge (p, q);
	case GP_OTUBE:
		return SdOTube (p, q);
	case GP_ARC:
		return SdArc (p, q);
	}
	return 1e9;
}

// Give every fallen ice block fracture cuts and a warp, and sometimes a split-off slab leaning on it.
static void ShatterBlocks (gprims_t *prims, uint32_t seed)
{
	grng_t	  R = Rng (seed);
	const int count = prims->n;
	for (int qi = 0; qi < count; ++qi)
	{
		gprim_t *q = &prims->v[qi];
		if (q->type != GP_BOX || q->mat != M_BLOCK || q->chunk || q->structural)
			continue;
		const double hmin = Mind (q->hx, Mind (q->hy, q->hz));
		q->ncuts = Ri (&R, 4, 6);
		for (int i = 0; i < q->ncuts; ++i)
		{
			const double sx = Rsign (&R), sy = Rsign (&R), sz = Rf (&R) < 0.75 ? 1 : -1;
			double		 n[3] = {sx * Rr (&R, 0.35, 1), sy * Rr (&R, 0.35, 1), sz * Rr (&R, 0.35, 1)};
			if (i == 0)
			{
				const int	 ax = Ri (&R, 0, 2);
				const double sg = Rsign (&R);
				for (int k = 0; k < 3; ++k)
					n[k] = k == ax ? sg : Rr (&R, -0.6, 0.6);
			}
			const double L = Hyp3 (n[0], n[1], n[2]);
			for (int k = 0; k < 3; ++k)
				n[k] /= L;
			const double cp = fabs (n[0]) * q->hx + fabs (n[1]) * q->hy + fabs (n[2]) * q->hz;
			q->cuts[i][0] = n[0], q->cuts[i][1] = n[1], q->cuts[i][2] = n[2];
			q->cuts[i][3] = cp * (i == 0 ? Rr (&R, 0.62, 0.8) : Rr (&R, 0.6, 0.82));
		}
		q->chunk = true;
		q->wa = 4 + hmin * 0.2;
		for (int k = 0; k < 3; ++k)
		{
			q->bb[k] -= q->wa;
			q->bb[k + 3] += q->wa;
		}
		q->r = Maxd (q->r, 2);
		if (q->hx > 26 && Rf (&R) < 0.55)
		{
			const double side = Rsign (&R);
			const double ax[3] = {q->m[0], q->m[1], q->m[2]};
			const double f = Rr (&R, 0.35, 0.5), hx = q->hx * f, hy = q->hy * Rr (&R, 0.6, 0.9), hz = q->hz * Rr (&R, 0.5, 0.8);
			const double cx = q->cx + ax[0] * side * (q->hx + hx * 0.55), cy = q->cy + ax[1] * side * (q->hx + hx * 0.55);
			const double yaw = GAtan2 (ax[1], ax[0]) + Rr (&R, -0.5, 0.5);
			const double pitch = side * Rr (&R, 0.25, 0.55), roll = Rr (&R, -0.3, 0.3);
			const double stage = q->stage, k = q->k, z = q->cz - q->hz + hz * 0.8;
			double		 c[2][4] = {{0, 0, 1, hz * Rr (&R, 0.55, 0.8)}, {side * 0.7, Rr (&R, -0.5, 0.5), 0.6, (hx * 0.7 + hz * 0.6) * Rr (&R, 0.6, 0.8)}};
			gprim_t		*sh = Box (prims, (int)stage, cx, cy, z, hx, hy, hz, yaw, pitch, roll);
			q = &prims->v[qi]; // the list may have moved
			sh->mat = M_BLOCK, sh->k = k, sh->r = 2, sh->decor = true, sh->chunk = true, sh->ncuts = 2;
			for (int i = 0; i < 2; ++i)
			{
				const double L = Hyp3 (c[i][0], c[i][1], c[i][2]);
				sh->cuts[i][0] = c[i][0] / L, sh->cuts[i][1] = c[i][1] / L, sh->cuts[i][2] = c[i][2] / L, sh->cuts[i][3] = c[i][3];
			}
			sh->wa = 3 + Mind (hx, Mind (hy, hz)) * 0.14;
			for (int k2 = 0; k2 < 3; ++k2)
			{
				sh->bb[k2] -= sh->wa;
				sh->bb[k2 + 3] += sh->wa;
			}
		}
	}
}

/* ---------------- point lists ---------------- */

typedef struct
{
	double (*p)[3];
	int n, cap;
} gpts_t;

static void PtsPush (gpts_t *l, double x, double y, double z)
{
	if (l->n == l->cap)
	{
		l->cap = l->cap ? l->cap * 2 : 32;
		l->p = (double (*)[3])realloc (l->p, (size_t)l->cap * sizeof (*l->p));
	}
	l->p[l->n][0] = x, l->p[l->n][1] = y, l->p[l->n][2] = z;
	l->n++;
}
static void PtsFree (gpts_t *l)
{
	free (l->p);
	memset (l, 0, sizeof (*l));
}

// spine (walkway) segments; pairs of points
typedef struct
{
	double (*s)[6];
	int n, cap;
} gsegs_t;

static void SegPush (gsegs_t *l, const double *a, const double *b)
{
	if (l->n == l->cap)
	{
		l->cap = l->cap ? l->cap * 2 : 32;
		l->s = (double (*)[6])realloc (l->s, (size_t)l->cap * sizeof (*l->s));
	}
	memcpy (l->s[l->n], a, 3 * sizeof (double));
	memcpy (l->s[l->n] + 3, b, 3 * sizeof (double));
	l->n++;
}
static void SegChain (gsegs_t *l, const double (*pts)[3], int n)
{
	for (int i = 0; i + 1 < n; ++i)
		SegPush (l, pts[i], pts[i + 1]);
}
static void SegsToSpines (const gsegs_t *l, gprims_t *prims, int from)
{
	for (int i = from; i < l->n; ++i)
		Spine (prims, l->s[i], l->s[i] + 3);
}

/* ---------------- mission ---------------- */

enum
{
	A_ARENA,
	A_SPLIT,
	A_STRONGHOLD,
	A_RING,
	A_RIFT,
	A_BREAKDOWN,
	A_ATRIUM,
	A_ENTRANCE,
	A_EXTRACTION,
	A_POCKET,
	A_COUNT
};
static const struct
{
	double ax, ay, r0, r1, H;
} glacier_arch[A_COUNT] = {
	[A_ARENA] = {1.0, 0.82, 360, 430, 280}, [A_SPLIT] = {1.12, 0.72, 380, 440, 300},  [A_STRONGHOLD] = {1.0, 0.86, 360, 420, 290},
	[A_RING] = {1.0, 0.94, 380, 440, 240},	[A_RIFT] = {1.4, 0.4, 400, 470, 440},	  [A_BREAKDOWN] = {1.1, 0.9, 380, 440, 320},
	[A_ATRIUM] = {1.0, 1.0, 470, 530, 330}, [A_ENTRANCE] = {1.0, 0.9, 220, 250, 220}, [A_EXTRACTION] = {1.0, 1.0, 250, 280, 260},
	[A_POCKET] = {1.0, 0.8, 150, 185, 150},
};
static bool FightArch (int a)
{
	return a <= A_BREAKDOWN;
}

enum
{
	LM_ICEFALL,
	LM_CHANDELIER,
	LM_COLUMN,
	LM_POOL,
	LM_SERAC,
	LM_COUNT
};
enum
{
	R_ENTRANCE,
	R_HUB,
	R_GALLERY,
	R_EXTRACTION,
	R_POCKET
};
enum
{
	E_MAIN,
	E_LOOP,
	E_DROP,
	E_POCKET
};

#define GMAX_NODES	 12
#define GMAX_EDGES	 24
#define GMAX_PORTALS 16
#define GMAX_ROUTE	 16

typedef struct
{
	int	   edge, other, kind;
	bool   arrival;
	double phi, lvl, pos[3], dir[2], inner[3];
} gportal_t;

typedef struct
{
	int		  id, role, arche, tier, top_tier, lm_type;
	bool	  objective, placed;
	double	  R, ax, ay, H, reff, z0, balc, x, y, theta;
	gportal_t portals[GMAX_PORTALS];
	int		  nportals, view_portal;
} gnode_t;

typedef struct
{
	int a, b, kind, hub_level; // hub_level: 0 unset, 1 balcony, 2 floor
} gedge_t;

typedef struct
{
	gnode_t nodes[GMAX_NODES];
	gedge_t edges[GMAX_EDGES];
	int		route[GMAX_ROUTE];
	int		nnodes, nedges, nroute, braids;
} gmission_t;

typedef struct
{
	uint32_t seed, attempt;
	double	 warp, rough, facet, scallop;
	int		 galleries, loops, drops, pockets, tiers;
	bool	 shape, braids, decor, windows, rift_galleries, terraces, nooks, formations;
	double	 half[3]; // region half extents in the layout frame
	int		 turn;
} gparams_t;

static int AddNode (gmission_t *m, int role, int arche, int tier)
{
	gnode_t *n = &m->nodes[m->nnodes];
	memset (n, 0, sizeof (*n));
	n->id = m->nnodes++;
	n->role = role, n->arche = arche, n->tier = tier;
	return n->id;
}
static void AddEdge (gmission_t *m, int a, int b, int kind, int hub_level)
{
	gedge_t *e = &m->edges[m->nedges++];
	e->a = a, e->b = b, e->kind = kind, e->hub_level = hub_level;
}
static bool HasEdge (const gmission_t *m, int a, int b)
{
	for (int i = 0; i < m->nedges; ++i)
		if ((m->edges[i].a == a && m->edges[i].b == b) || (m->edges[i].a == b && m->edges[i].b == a))
			return true;
	return false;
}

static void RampTiers (gmission_t *m, grng_t *R, const int *list, int n, int t0, int t1)
{
	int t = t0;
	for (int i = 0; i < n; ++i)
	{
		const int left = n - 1 - i;
		if (i == n - 1)
			t = t1;
		else if (t1 - t > left)
			t++;
		else if (t < t1 && Rf (R) < (double)(t1 - t0) / (n > 1 ? n : 1))
			t++;
		m->nodes[list[i]].tier = t < t1 ? t : t1;
	}
}

// Main route visits the hub twice: entrance -> hub balcony -> G1..Gm -> hub floor -> G(m+1).. -> extraction.
static void BuildMission (gmission_t *m, const gparams_t *P, grng_t *R)
{
	memset (m, 0, sizeof (*m));
	const int ent = AddNode (m, R_ENTRANCE, A_ENTRANCE, 0);
	const int hub = AddNode (m, R_HUB, A_ATRIUM, 0);
	int		  bag[6], nbag = 0, gal[8], ngal = 0;
	for (int i = 0; i < P->galleries; ++i)
	{
		if (!nbag)
		{
			for (int k = 0; k < 6; ++k)
				bag[k] = k;
			nbag = 6;
			for (int j = nbag - 1; j > 0; --j)
			{
				const int k = Ri (R, 0, j), tmp = bag[j];
				bag[j] = bag[k], bag[k] = tmp;
			}
		}
		int a = bag[--nbag];
		if (nbag && ngal && a == m->nodes[gal[ngal - 1]].arche)
		{
			const int b = bag[--nbag];
			bag[nbag++] = a;
			a = b;
		}
		gal[ngal++] = AddNode (m, R_GALLERY, a, 0);
	}
	const int ext = AddNode (m, R_EXTRACTION, A_EXTRACTION, 0);
	const int G = ngal, split = G <= 1 ? G : G == 2 ? 2 : Ri (R, 2, G - 1);
	int		 *route = m->route, nr = 0;
	route[nr++] = ent, route[nr++] = hub;
	for (int i = 0; i < split; ++i)
		route[nr++] = gal[i];
	route[nr++] = hub;
	for (int i = split; i < G; ++i)
		route[nr++] = gal[i];
	route[nr++] = ext;
	m->nroute = nr;
	for (int i = 0; i + 1 < nr; ++i)
	{
		int lvl = 0;
		if (route[i] == hub)
			lvl = i == 1 ? 1 : 2;
		if (route[i + 1] == hub)
			lvl = i + 1 == 1 ? 1 : 2;
		AddEdge (m, route[i], route[i + 1], E_MAIN, lvl);
	}
	const int T = P->tiers > 1 ? P->tiers : 1, hub_top = 0, hub_bot = T - 1 < 1 ? T - 1 : 1;
	m->nodes[hub].tier = hub_bot, m->nodes[hub].top_tier = hub_top;
	RampTiers (m, R, gal, split, hub_top, hub_bot);
	int rest[9], nrest = 0;
	for (int i = split; i < G; ++i)
		rest[nrest++] = gal[i];
	rest[nrest++] = ext;
	RampTiers (m, R, rest, nrest, hub_bot, T - 1);
	// objectives: two galleries
	int order[8];
	memcpy (order, gal, sizeof (int) * G);
	for (int j = G - 1; j > 0; --j)
	{
		const int k = Ri (R, 0, j), tmp = order[j];
		order[j] = order[k], order[k] = tmp;
	}
	for (int i = 0; i < G && i < 2; ++i)
		m->nodes[order[i]].objective = true;
	// loops: parallel routes skipping one or two rooms of the route
	for (int l = 0; l < P->loops; ++l)
		for (int tries = 0; tries < 20; ++tries)
		{
			const int i = Ri (R, 0, nr - 3), j0 = i + Ri (R, 2, 3), j = j0 < nr - 1 ? j0 : nr - 1;
			const int a = route[i], b = route[j];
			if (a == b || HasEdge (m, a, b) || (i == 0 && j == nr - 1))
				continue;
			AddEdge (m, a, b, E_LOOP, 0);
			break;
		}
	// one-way drop shortcuts from a higher room to a later, lower one
	for (int l = 0; l < P->drops; ++l)
	{
		int cands[64][2], nc = 0;
		for (int i = 0; i < nr; ++i)
			for (int j = i + 2; j < nr; ++j)
				if (nc < 64 && m->nodes[route[j]].tier > m->nodes[route[i]].tier && route[i] != route[j] && !HasEdge (m, route[i], route[j]) && route[i] != hub)
					cands[nc][0] = route[i], cands[nc][1] = route[j], nc++;
		if (!nc)
			break;
		const int c = (int)floor (Rf (R) * nc);
		AddEdge (m, cands[c][0], cands[c][1], E_DROP, 0);
	}
	// supply pockets: dead ends off galleries
	for (int l = 0; l < P->pockets && G; ++l)
	{
		const int g = gal[(int)floor (Rf (R) * G)];
		const int p = AddNode (m, R_POCKET, A_POCKET, m->nodes[g].tier);
		AddEdge (m, g, p, E_POCKET, 0);
	}
}

// floor height where edge e meets room n (hub edges land on the balcony or the floor)
static double EdgeLevel (const gmission_t *m, const gnode_t *n, const gedge_t *e)
{
	if (n->role != R_HUB || n->balc == 0)
		return 0;
	const gnode_t *o = &m->nodes[e->a == n->id ? e->b : e->a];
	const int	   lvl = e->hub_level ? e->hub_level : o->tier <= n->top_tier ? 1 : 2;
	return lvl == 1 ? n->balc : 0;
}

static double RadiusAt (const gnode_t *n, double phi)
{
	const double a = phi - n->theta, rx = n->R * n->ax, ry = n->R * n->ay;
	return 1 / sqrt (Sq (GCos (a) / rx) + Sq (GSin (a) / ry));
}
static void ToWorld (const gnode_t *n, double u, double v, double *out)
{
	const double c = GCos (n->theta), s = GSin (n->theta);
	out[0] = n->x + u * c - v * s;
	out[1] = n->y + u * s + v * c;
}
static void ToLocal (const gnode_t *n, double x, double y, double *u, double *v)
{
	const double c = GCos (n->theta), s = GSin (n->theta), dx = x - n->x, dy = y - n->y;
	*u = dx * c + dy * s;
	*v = -dx * s + dy * c;
}

static double RestLen (const gmission_t *m, const gedge_t *e)
{
	const gnode_t *a = &m->nodes[e->a], *b = &m->nodes[e->b];
	const double   dz = fabs (a->z0 + EdgeLevel (m, a, e) - b->z0 - EdgeLevel (m, b, e));
	const double   min_run = e->kind == E_DROP ? 160 : dz * 2.1 + 120; // ~25 degree tunnels
	return a->reff + b->reff + Maxd (e->kind == E_LOOP ? 380 : 200, min_run);
}

// Force layout. The rooms also keep inside the region: half[] is the region's half size in this frame.
static void Layout (gmission_t *m, grng_t *R, const gparams_t *P)
{
	int hub = -1;
	for (int i = 0; i < m->nnodes; ++i)
	{
		gnode_t *n = &m->nodes[i];
		n->R = Rr (R, glacier_arch[n->arche].r0, glacier_arch[n->arche].r1);
		n->ax = glacier_arch[n->arche].ax, n->ay = glacier_arch[n->arche].ay, n->H = glacier_arch[n->arche].H;
		n->reff = n->R * Maxd (n->ax, n->ay);
		n->z0 = -n->tier * TIER_DZ;
		if (n->role == R_HUB)
		{
			hub = i;
			n->balc = (n->tier - n->top_tier) * TIER_DZ;
			n->H = glacier_arch[n->arche].H + n->balc + (n->balc > 0 && P->terraces ? 170 : 0);
		}
	}
	double	 ang = Rf (R) * G_TAU, x = 0, y = 0;
	gnode_t *prev = NULL;
	for (int i = 0; i < m->nroute; ++i)
	{
		gnode_t *n = &m->nodes[m->route[i]];
		if (n->placed)
		{
			prev = n;
			continue;
		}
		if (prev)
		{
			ang = prev->id == hub && i > 2 ? ang + G_PI * Rr (R, 0.5, 0.9) : ang + Rr (R, -0.9, 0.9);
			const double L = prev->reff + n->reff + 300;
			x = prev->x + GCos (ang) * L, y = prev->y + GSin (ang) * L;
		}
		n->x = x, n->y = y, n->placed = true;
		prev = n;
	}
	for (int i = 0; i < m->nnodes; ++i)
	{
		gnode_t *n = &m->nodes[i];
		if (n->placed)
			continue;
		const gnode_t *p = NULL;
		for (int k = 0; k < m->nedges && !p; ++k)
			if (m->edges[k].a == i || m->edges[k].b == i)
				p = &m->nodes[m->edges[k].a == i ? m->edges[k].b : m->edges[k].a];
		const double a = Rf (R) * G_TAU;
		n->x = p->x + GCos (a) * (p->reff + n->reff + 250), n->y = p->y + GSin (a) * (p->reff + n->reff + 250), n->placed = true;
	}
	const int N = m->nnodes;
	for (int it = 0; it < 500; ++it)
	{
		const double cool = 1 - it / 600.0;
		double		 fx[GMAX_NODES] = {0}, fy[GMAX_NODES] = {0};
		for (int k = 0; k < m->nedges; ++k)
		{
			const gedge_t *e = &m->edges[k];
			if (e->kind == E_DROP)
				continue;
			const gnode_t *a = &m->nodes[e->a], *b = &m->nodes[e->b];
			const double   dx = b->x - a->x, dy = b->y - a->y, d = Hyp2 (dx, dy) + 1e-6, r = RestLen (m, e);
			double		   f = 0;
			if (d < r)
				f = (d - r) * 0.5;
			else if (d > r * 1.25)
				f = (d - r * 1.25) * 0.12;
			fx[e->a] += f * dx / d, fy[e->a] += f * dy / d, fx[e->b] -= f * dx / d, fy[e->b] -= f * dy / d;
		}
		for (int i = 0; i < N; ++i)
			for (int j = i + 1; j < N; ++j)
			{
				const gnode_t *a = &m->nodes[i], *b = &m->nodes[j];
				const double   dx = b->x - a->x, dy = b->y - a->y, d = Hyp2 (dx, dy) + 1e-6, md = a->reff + b->reff + 180;
				if (d < md)
				{
					const double f = (md - d) * 0.5;
					fx[i] -= f * dx / d, fy[i] -= f * dy / d, fx[j] += f * dx / d, fy[j] += f * dy / d;
				}
			}
		// keep tunnels from passing through other rooms
		for (int k = 0; k < m->nedges; ++k)
		{
			const gedge_t *e = &m->edges[k];
			const gnode_t *a = &m->nodes[e->a], *b = &m->nodes[e->b];
			for (int i = 0; i < N; ++i)
			{
				if (i == e->a || i == e->b)
					continue;
				const gnode_t *n = &m->nodes[i];
				const double   dx = b->x - a->x, dy = b->y - a->y, l2 = dx * dx + dy * dy;
				const double   t = Clampd (((n->x - a->x) * dx + (n->y - a->y) * dy) / l2, 0, 1);
				const double   qx = n->x - (a->x + dx * t), qy = n->y - (a->y + dy * t), d = Hyp2 (qx, qy) + 1e-6, md = n->reff + 150;
				if (d < md)
				{
					const double f = (md - d) * 0.35;
					fx[i] += f * qx / d, fy[i] += f * qy / d;
					fx[e->a] -= f * qx / d * 0.5, fy[e->a] -= f * qy / d * 0.5, fx[e->b] -= f * qx / d * 0.5, fy[e->b] -= f * qy / d * 0.5;
				}
			}
		}
		if (hub >= 0) // gentle pull toward the hub so the rooms ring it
			for (int i = 0; i < N; ++i)
			{
				const gnode_t *n = &m->nodes[i], *h = &m->nodes[hub];
				if (i == hub || n->role == R_POCKET)
					continue;
				const double dx = h->x - n->x, dy = h->y - n->y, d = Hyp2 (dx, dy) + 1e-6, r = h->reff + n->reff + 420;
				if (d > r)
				{
					const double f = (d - r) * 0.06;
					fx[i] += f * dx / d, fy[i] += f * dy / d;
				}
			}
		// the region: centre the rooms' footprint, then push back anything that crosses its edge
		double lo[2] = {1e18, 1e18}, hi[2] = {-1e18, -1e18};
		for (int i = 0; i < N; ++i)
		{
			const gnode_t *n = &m->nodes[i];
			lo[0] = Mind (lo[0], n->x - n->reff), hi[0] = Maxd (hi[0], n->x + n->reff);
			lo[1] = Mind (lo[1], n->y - n->reff), hi[1] = Maxd (hi[1], n->y + n->reff);
		}
		const double cx = (lo[0] + hi[0]) / 2, cy = (lo[1] + hi[1]) / 2;
		for (int i = 0; i < N; ++i)
		{
			gnode_t		*n = &m->nodes[i];
			const double ex = P->half[0] - 200 - n->reff, ey = P->half[1] - 200 - n->reff;
			n->x -= cx, n->y -= cy;
			if (n->x > ex)
				fx[i] -= (n->x - ex) * 0.6;
			if (n->x < -ex)
				fx[i] += (-ex - n->x) * 0.6;
			if (n->y > ey)
				fy[i] -= (n->y - ey) * 0.6;
			if (n->y < -ey)
				fy[i] += (-ey - n->y) * 0.6;
		}
		for (int i = 0; i < N; ++i)
		{
			gnode_t		*n = &m->nodes[i];
			const double fl = Hyp2 (fx[i], fy[i]), mv = Mind (80, fl) * cool, l = fl + 1e-9;
			n->x += fx[i] / l * mv, n->y += fy[i] / l * mv;
		}
	}
	// orientation: long axis along the through-direction (predecessor -> successor)
	for (int i = 0; i < N; ++i)
	{
		gnode_t *n = &m->nodes[i];
		int		 nb[GMAX_EDGES], nnb = 0;
		for (int k = 0; k < m->nedges; ++k)
			if (m->edges[k].a == i || m->edges[k].b == i)
				nb[nnb++] = m->edges[k].a == i ? m->edges[k].b : m->edges[k].a;
		if (n->role == R_HUB)
			n->theta = 0;
		else if (nnb >= 2)
			n->theta = GAtan2 (m->nodes[nb[1]].y - m->nodes[nb[0]].y, m->nodes[nb[1]].x - m->nodes[nb[0]].x);
		else if (nnb == 1)
			n->theta = GAtan2 (m->nodes[nb[0]].y - n->y, m->nodes[nb[0]].x - n->x);
		else
			n->theta = 0;
	}
	// vertical: centre the rooms' span in the region
	double zlo = 1e18, zhi = -1e18;
	for (int i = 0; i < N; ++i)
	{
		zlo = Mind (zlo, m->nodes[i].z0 - 64);
		zhi = Maxd (zhi, m->nodes[i].z0 + m->nodes[i].H + 40);
	}
	double shift = -floor ((zlo + zhi) / 32) * 16;
	if (zhi + shift > P->half[2] - 48)
		shift = P->half[2] - 48 - zhi;
	if (zlo + shift < -P->half[2] + 48)
		shift = -P->half[2] + 48 - zlo;
	for (int i = 0; i < N; ++i)
		m->nodes[i].z0 += shift;
}

static void MakePortals (gmission_t *m)
{
	for (int i = 0; i < m->nnodes; ++i)
		m->nodes[i].nportals = 0;
	for (int ei = 0; ei < m->nedges; ++ei)
	{
		const gedge_t *e = &m->edges[ei];
		for (int side = 0; side < 2; ++side)
		{
			gnode_t		  *n = &m->nodes[side ? e->b : e->a];
			const gnode_t *o = &m->nodes[side ? e->a : e->b];
			if (n->nportals == GMAX_PORTALS)
				continue;
			gportal_t *p = &n->portals[n->nportals++];
			memset (p, 0, sizeof (*p));
			p->edge = ei, p->other = o->id, p->kind = e->kind;
			p->phi = GAtan2 (o->y - n->y, o->x - n->x);
			p->arrival = e->kind == E_DROP && side == 1;
			p->lvl = EdgeLevel (m, n, e);
		}
	}
	// spread portals apart angularly (only against portals on the same level)
	for (int i = 0; i < m->nnodes; ++i)
	{
		gnode_t *n = &m->nodes[i];
		double	 levels[GMAX_PORTALS];
		int		 nl = 0;
		for (int k = 0; k < n->nportals; ++k)
		{
			const double L = n->portals[k].lvl + (n->portals[k].arrival ? 112 : 0);
			bool		 seen = false;
			for (int j = 0; j < nl; ++j)
				seen |= levels[j] == L;
			if (!seen)
				levels[nl++] = L;
		}
		for (int li = 0; li < nl; ++li)
		{
			gportal_t *ps[GMAX_PORTALS];
			int		   np = 0;
			for (int k = 0; k < n->nportals; ++k)
				if (fabs (n->portals[k].lvl + (n->portals[k].arrival ? 112 : 0) - levels[li]) < 100)
					ps[np++] = &n->portals[k];
			if (np < 2)
				continue;
			for (int it = 0; it < 40; ++it)
			{
				for (int a = 1; a < np; ++a) // stable insertion sort by angle
					for (int b = a; b > 0 && ps[b - 1]->phi > ps[b]->phi; --b)
					{
						gportal_t *t = ps[b];
						ps[b] = ps[b - 1], ps[b - 1] = t;
					}
				for (int k = 0; k < np; ++k)
				{
					gportal_t *a = ps[k], *b = ps[(k + 1) % np];
					double	   d = b->phi - a->phi;
					if (k == np - 1)
						d += G_TAU;
					const double need = 220 / RadiusAt (n, a->phi);
					if (d < need)
					{
						const double push = (need - d) * 0.5;
						a->phi -= push, b->phi += push;
					}
				}
			}
		}
	}
	for (int i = 0; i < m->nnodes; ++i)
	{
		gnode_t *n = &m->nodes[i];
		for (int k = 0; k < n->nportals; ++k)
		{
			gportal_t	*p = &n->portals[k];
			const double r = RadiusAt (n, p->phi), zf = n->z0 + p->lvl + (p->arrival ? 112 : 0);
			const double shrink = p->arrival && p->lvl == 0 && n->role != R_HUB ? sqrt (Maxd (0.2, 1 - Sq ((112 + 0.1 * n->H) / (1.1 * n->H)))) : 1;
			const double rr = r * shrink - 20;
			p->pos[0] = n->x + GCos (p->phi) * rr, p->pos[1] = n->y + GSin (p->phi) * rr, p->pos[2] = zf;
			p->dir[0] = -GCos (p->phi), p->dir[1] = -GSin (p->phi);
			p->inner[0] = p->pos[0] + p->dir[0] * 72, p->inner[1] = p->pos[1] + p->dir[1] * 72, p->inner[2] = n->z0 + p->lvl;
		}
		int first = -1;
		for (int r = 0; r < m->nroute && first < 0; ++r)
			if (m->route[r] == i)
				first = r;
		int main_in = -1, any_in = -1;
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			if (main_in < 0 && p->kind == E_MAIN && !p->arrival && first > 0 && p->other == m->route[first - 1])
				main_in = k;
			if (any_in < 0 && !p->arrival)
				any_in = k;
		}
		n->view_portal = main_in >= 0 ? main_in : any_in >= 0 ? any_in : 0;
	}
}

static void PortalStand (const gnode_t *n, const gportal_t *p, double *out)
{
	if (p->arrival)
		out[0] = p->pos[0] + p->dir[0] * 80, out[1] = p->pos[1] + p->dir[1] * 80;
	else
		out[0] = p->inner[0], out[1] = p->inner[1];
	out[2] = n->z0 + p->lvl;
}

/* ---------------- rooms ---------------- */

typedef struct
{
	bool   has;
	double side, u0, top;
} gdeck_t;
typedef struct
{
	bool   has;
	double x, y, rp, top;
} gplateau_t;
typedef struct
{
	bool   has, ramp_hi;
	double side, top, v_in, v_out, lu0, lu1, hw, ramp_base[3], ramp_top[3];
} gledge_t;

typedef struct
{
	gsegs_t	   spines;
	gpts_t	   spots; // places formations keep clear of (cover, overlooks, pillars)
	double	   core[3], anchor[3];
	bool	   has_lm;
	double	   lm[3];
	gdeck_t	   deck;
	gplateau_t plateau;
	gledge_t   ledge;
	bool	   has_balcony, has_mound;
	double	   balc_rin, balc_a0, balc_span, balc_z, mound[4]; // mound: x, y, r, top
	int		   gallery_side;								   // rift: the long wall the gallery runs behind
} groom_t;

typedef struct
{
	const gmission_t *m;
	const gnode_t	 *n;
	const gparams_t	 *P;
	grng_t			 *R;
	gprims_t		 *prims;
	groom_t			 *b;
	double			  rx, ry, H, z0;
	double			  keep[4][4]; // sightlines kept clear of decor
	int				  nkeep;
	bool			  has_lm_spot;
	double			  lm_spot[2];
} groomctx_t;

static bool SpineClear (const gsegs_t *spines, double x, double y, double z, double r)
{
	for (int i = 0; i < spines->n; ++i)
	{
		const double *a = spines->s[i], *b = spines->s[i] + 3;
		if (Maxd (a[2], b[2]) < z - 100 || Mind (a[2], b[2]) > z + 100)
			continue;
		if (SegDist2D (x, y, a[0], a[1], b[0], b[1]) < r + SPINE_HW + 12)
			return false;
	}
	return true;
}
static bool InsideRoom (const groomctx_t *c, double x, double y, double f)
{
	double u, v;
	ToLocal (c->n, x, y, &u, &v);
	return Sq (u / c->rx) + Sq (v / c->ry) < f * f;
}
static bool PortalClear (const gnode_t *n, double x, double y, double r)
{
	for (int k = 0; k < n->nportals; ++k)
		if (Hyp2 (x - n->portals[k].inner[0], y - n->portals[k].inner[1]) <= r + 70)
			return false;
	return true;
}
static bool LinesClear (const groomctx_t *c, double x, double y, double r)
{
	for (int i = 0; i < c->nkeep; ++i)
		if (SegDist2D (x, y, c->keep[i][0], c->keep[i][1], c->keep[i][2], c->keep[i][3]) <= r + 30)
			return false;
	return !c->has_lm_spot || Hyp2 (x - c->lm_spot[0], y - c->lm_spot[1]) > r + 110;
}
static bool PlateauClear (const groomctx_t *c, double x, double y, double r)
{
	const gplateau_t *p = &c->b->plateau;
	return !p->has || Hyp2 (x - p->x, y - p->y) > p->rp + r + 24;
}
static bool LedgeBandClear (const groomctx_t *c, double x, double y, double r)
{
	const gledge_t *L = &c->b->ledge;
	if (!L->has)
		return true;
	double u, v;
	ToLocal (c->n, x, y, &u, &v);
	const double Lr = 112 / TAN27;
	return !(v * L->side > L->v_in * L->side - r - 40 && u > L->lu0 - Lr - r && u < L->lu1 + Lr + r);
}
static bool LedgeRampClear (const groomctx_t *c, double x, double y, double r)
{
	const gledge_t *L = &c->b->ledge;
	return !L->has || SegDist2D (x, y, L->ramp_base[0], L->ramp_base[1], L->ramp_top[0], L->ramp_top[1]) > L->hw + r + 60;
}
static bool FreeAt (const groomctx_t *c, double x, double y, double r, double z)
{
	return InsideRoom (c, x, y, 0.86) && SpineClear (&c->b->spines, x, y, z, r) && PortalClear (c->n, x, y, r) && LinesClear (c, x, y, r) &&
		   PlateauClear (c, x, y, r) && LedgeRampClear (c, x, y, r) && LedgeBandClear (c, x, y, r);
}
static bool PickFree (groomctx_t *c, double r, int tries, double f, double z, double *out)
{
	for (int i = 0; i < tries; ++i)
	{
		const double a = Rf (c->R) * G_TAU, d = sqrt (Rf (c->R)) * f;
		ToWorld (c->n, GCos (a) * c->rx * d, GSin (a) * c->ry * d, out);
		if (FreeAt (c, out[0], out[1], r, z))
			return true;
	}
	return false;
}
static void Spot (groom_t *b, double x, double y, double z)
{
	PtsPush (&b->spots, x, y, z);
}

static void PortalSpines (groomctx_t *c, const double *target)
{
	const gnode_t *n = c->n;
	for (int k = 0; k < n->nportals; ++k)
	{
		const gportal_t *p = &n->portals[k];
		if (p->arrival)
		{
			const double land[3] = {p->pos[0] + p->dir[0] * 80, p->pos[1] + p->dir[1] * 80, c->z0};
			SegPush (&c->b->spines, land, target);
		}
		else
		{
			const double pts[3][3] = {{p->pos[0], p->pos[1], c->z0}, {p->inner[0], p->inner[1], c->z0}, {target[0], target[1], target[2]}};
			SegChain (&c->b->spines, pts, 3);
		}
	}
}

static gprim_t RampMake (const groomctx_t *c, double x0, double y0, double ux, double uy, double h, double w, double over)
{
	return WedgeMake (x0, y0, c->z0, ux, uy, h / TAN27, h, w, over);
}
static bool RampClear (const groomctx_t *c, const gprim_t *q)
{
	const double a[2] = {q->ox, q->oy}, b[2] = {q->ox + q->ux * (q->L + q->over), q->oy + q->uy * (q->L + q->over)};
	for (int i = 0; i < c->b->spines.n; ++i)
	{
		const double *s0 = c->b->spines.s[i], *s1 = c->b->spines.s[i] + 3;
		if (Mind (s0[2], s1[2]) > c->z0 + 20)
			continue;
		if (SegSegDist2D (a, b, s0, s1) < q->w + SPINE_HW - 4)
			return false;
	}
	return true;
}

static bool PickLandmark (groomctx_t *c, bool with_spines, double *out)
{
	const gnode_t	*n = c->n;
	const gportal_t *vp = &n->portals[n->view_portal];
	const double	 away = n->nportals ? GAtan2 (n->y - vp->pos[1], n->x - vp->pos[0]) : Rf (c->R) * G_TAU;
	for (int i = 0; i < 50; ++i)
	{
		const double a = away + Rr (c->R, -0.9, 0.9), d = Rr (c->R, 0.3, 0.68);
		const double x = n->x + GCos (a) * RadiusAt (n, a) * d, y = n->y + GSin (a) * RadiusAt (n, a) * d;
		if (!InsideRoom (c, x, y, 0.8) || !PortalClear (n, x, y, 50))
			continue;
		if (!with_spines)
		{
			bool blocked = false;
			for (int k = 0; k < n->nportals && !blocked; ++k)
				blocked = SegDist2D (x, y, n->portals[k].inner[0], n->portals[k].inner[1], n->x, n->y) < 110;
			if (blocked)
				continue;
		}
		if (with_spines && (!SpineClear (&c->b->spines, x, y, c->z0, 60) || !PlateauClear (c, x, y, 50)))
			continue;
		out[0] = x, out[1] = y;
		return true;
	}
	return false;
}

static void Clear (gprim_t *q, int mat, double k, bool decor)
{
	q->mat = (uint8_t)mat, q->k = k, q->decor = decor;
}

// Frozen waterfall from the roof onto a mound.
static void IcefallAt (gprims_t *prims, grng_t *R, double x, double y, double ztop, double zbase, double spread, double ceil)
{
	double a[3] = {x, y, ceil + 50}, b[3] = {x, y, ztop + 4};
	Clear (Cone (prims, 1, a, b, 42, 70), M_CLEARICE, 30, true);
	b[2] = ceil - 50;
	Clear (Cone (prims, 1, a, b, 90, 44), M_CLEARICE, 30, true);
	const int	 nl = Ri (R, 4, 6);
	const double ph = Rf (R) * G_TAU;
	for (int i = 0; i < nl; ++i)
	{
		const double an = ph + (double)i / nl * G_TAU + Rr (R, -0.35, 0.35), L = spread * Rr (R, 0.7, 1.05);
		const double p0[3] = {x + GCos (an) * 24, y + GSin (an) * 24, ztop + 24}, p1[3] = {x + GCos (an) * L, y + GSin (an) * L, zbase + 4};
		const double r1 = Rr (R, 40, 54), r2 = Rr (R, 16, 24);
		Clear (Cone (prims, 1, p0, p1, r1, r2), M_CLEARICE, 22, true);
	}
	for (int i = 0; i < 4; ++i)
	{
		const double an = Rf (R) * G_TAU;
		const double p0[3] = {x + GCos (an) * 46, y + GSin (an) * 46, ceil - 10};
		const double p1[3] = {x + GCos (an) * 58, y + GSin (an) * 58, ztop + (ceil - ztop) * Rr (R, 0.2, 0.6)};
		Clear (Cone (prims, 1, p0, p1, 12, 18), M_CLEARICE, 12, true);
	}
}

static void BuildLandmark (const gnode_t *n, int type, grng_t *R, const double *p, gprims_t *prims, double z0, double ztop, double *pos)
{
	const double H = ztop - z0;
	pos[0] = p[0], pos[1] = p[1], pos[2] = z0 + 100;
	switch (type)
	{
	case LM_ICEFALL:
	{
		const double mr = Rr (R, 90, 120), mh = Rr (R, 50, 70), ry = mr * Rr (R, 0.8, 1);
		Clear (Ell (prims, 1, p[0], p[1], z0 + mh - 110, mr, ry, 110, Rf (R) * 6), M_GRAVEL, 40, true);
		IcefallAt (prims, R, p[0], p[1], z0 + mh, z0, mr, ztop);
		break;
	}
	case LM_CHANDELIER: // a hanging cluster of icicles with stubby ice stalagmites beneath
	{
		const double top = ztop + 30;
		const double a[3] = {p[0], p[1], top + 30}, b[3] = {p[0], p[1], z0 + 150};
		Clear (Cone (prims, 1, a, b, 70, 10), M_CLEARICE, 24, true);
		const int k = Ri (R, 9, 14);
		for (int i = 0; i < k; ++i)
		{
			const double an = Rf (R) * G_TAU, d = Rr (R, 20, 95), x = p[0] + GCos (an) * d, y = p[1] + GSin (an) * d;
			const double tip = Maxd (z0 + 118, top - Rr (R, 60, 200) * (1 - d / 140));
			const double c0[3] = {x, y, top + 20}, c1[3] = {x, y, tip};
			Clear (Cone (prims, 1, c0, c1, Rr (R, 12, 22), 2), M_CLEARICE, 6, true);
			if (Rf (R) < 0.45)
			{
				const double s0[3] = {x, y, z0 - 8}, s1[3] = {x, y, z0 + Rr (R, 26, 60)};
				Clear (Cone (prims, 1, s0, s1, Rr (R, 12, 18), 3), M_CLEARICE, 6, true);
			}
		}
		break;
	}
	case LM_COLUMN: // floor-to-roof ice column, fluted, flared at both ends
	{
		const double a[3] = {p[0], p[1], z0 - 20}, b[3] = {p[0], p[1], z0 + H * 0.5}, c[3] = {p[0], p[1], ztop + 60};
		Clear (Cone (prims, 1, a, b, 92, 46), M_CLEARICE, 30, true);
		Clear (Cone (prims, 1, c, b, 110, 46), M_CLEARICE, 30, true);
		for (int i = 0; i < 6; ++i)
		{
			const double an = i / 6.0 * G_TAU + Rf (R);
			const double f0[3] = {p[0] + GCos (an) * 52, p[1] + GSin (an) * 52, ztop + 20},
						 f1[3] = {p[0] + GCos (an) * 60, p[1] + GSin (an) * 60, z0 + Rr (R, 10, 60)};
			Clear (Cone (prims, 1, f0, f1, 16, 20), M_CLEARICE, 14, true);
		}
		break;
	}
	case LM_POOL: // a scooped basin frozen flat, with a ring of ice stalagmites
	{
		const double rx2 = Rr (R, 110, 150), ry2 = Rr (R, 80, 110), yaw = Rf (R) * 6;
		Clear (Ell (prims, 0, p[0], p[1], z0 + 2, rx2 + 24, ry2 + 24, 30, yaw), M_GRAVEL, 24, false);
		gprim_t *q = Box (prims, 2, p[0], p[1], z0 - 27, rx2, ry2, 19, yaw, 0, 0);
		q->mat = M_POOL, q->r = 16, q->decor = true;
		for (int i = 0; i < 5; ++i)
		{
			const double an = Rf (R) * G_TAU, x = p[0] + GCos (an) * (rx2 + 20), y = p[1] + GSin (an) * (ry2 + 20);
			const double s0[3] = {x, y, z0 - 8}, s1[3] = {x, y, z0 + Rr (R, 30, 70)};
			Clear (Cone (prims, 1, s0, s1, Rr (R, 12, 20), 3), M_CLEARICE, 6, true);
		}
		break;
	}
	case LM_SERAC: // a toppled serac: a huge tilted ice block with icicles along its overhang
	{
		const double yaw = Rf (R) * 6;
		gprim_t		*q = Box (prims, 1, p[0], p[1], z0 + 80, 130, 56, 36, yaw, 0.5, Rr (R, -0.15, 0.15));
		q->mat = M_BLOCK, q->k = 8, q->r = 6, q->decor = true;
		for (int i = 0; i < 5; ++i)
		{
			const double t = Rr (R, -100, 100), x = p[0] + GCos (yaw) * t, y = p[1] + GSin (yaw) * t;
			const double s0[3] = {x, y, z0 + 150 - t * 0.3}, s1[3] = {x, y, z0 + 100 - t * 0.3};
			Clear (Cone (prims, 1, s0, s1, 10, 2), M_CLEARICE, 0, true);
		}
		break;
	}
	}
	(void)n;
}

static void SetNoisy (gprim_t *q, double floor, double amp, double famp, double k)
{
	q->has_floor = true, q->floor = floor;
	Noisy (q, amp, famp, k, 1, 1);
}

static void BuildAtrium (groomctx_t *c);

// Each archetype builds its room from primitives in world (layout-frame) coordinates.
static void BuildRoom (groomctx_t *c)
{
	const gnode_t	*n = c->n;
	const gparams_t *P = c->P;
	grng_t			*R = c->R;
	gprims_t		*prims = c->prims;
	groom_t			*b = c->b;
	const double	 rx = c->rx, ry = c->ry, H = c->H, z0 = c->z0;
	const double	 wall_amp = 14 * P->rough, floor_amp = 16 * P->rough;
	const bool		 decor = P->decor;
	b->core[0] = n->x, b->core[1] = n->y, b->core[2] = z0;
	memcpy (b->anchor, b->core, sizeof (b->core));

	SetNoisy (Ell (prims, 0, n->x, n->y, z0 - 0.1 * H, rx, ry, 1.1 * H, n->theta), z0, wall_amp, floor_amp, 40);
	if (n->arche != A_RIFT && n->arche != A_RING && n->arche != A_POCKET && n->arche != A_ENTRANCE)
	{
		const int nl = Ri (R, 1, 2);
		for (int i = 0; i < nl; ++i)
		{
			const double a = Rf (R) * G_TAU;
			double		 w[2];
			ToWorld (n, GCos (a) * rx * 0.55, GSin (a) * ry * 0.55, w);
			const double lr = n->R * Rr (R, 0.42, 0.58), ly = lr * Rr (R, 0.7, 1), lz = H * Rr (R, 0.75, 1.0), th = Rf (R) * 6;
			SetNoisy (Ell (prims, 0, w[0], w[1], z0 - 0.1 * H, lr, ly, lz, th), z0, wall_amp, floor_amp, 60);
		}
	}

	// landmark spot: across the room from the main entrance, with its sightline kept clear of decor
	const gportal_t *vp = &n->portals[n->view_portal];
	const bool		 lm_room = n->arche != A_ENTRANCE && n->arche != A_EXTRACTION && n->arche != A_POCKET && decor;
	if (lm_room && (c->has_lm_spot = PickLandmark (c, false, c->lm_spot)))
	{
		const double k[4] = {vp->inner[0], vp->inner[1], c->lm_spot[0], c->lm_spot[1]};
		memcpy (c->keep[c->nkeep++], k, sizeof (k));
	}

	switch (n->arche)
	{
	case A_SPLIT:
	{
		double pu = -1, pv;
		ToLocal (n, vp->pos[0], vp->pos[1], &pu, &pv);
		const double side = (pu > 0 ? -1 : 1) * (Rf (R) < 0.15 ? -1 : 1);
		const double u0 = side * rx * Rr (R, -0.08, 0.12), ufar = side * (rx + 60);
		double		 w[2];
		ToWorld (n, (u0 + ufar) / 2, 0, w);
		b->deck.has = true, b->deck.side = side, b->deck.u0 = u0, b->deck.top = z0 + 112;
		gprim_t *deck = Box (prims, 2, w[0], w[1], z0 + 96, fabs (ufar - u0) / 2, ry + 60, 16, n->theta, 0, 0);
		deck->mat = M_FILL, deck->structural = true;
		const double L = 112 / TAN27;
		ToWorld (n, u0 - side * Mind (L + 70, rx * 0.9 + u0 * side), 0, b->core);
		b->core[2] = z0;
		memcpy (b->anchor, b->core, sizeof (b->core));
		PortalSpines (c, b->core);
		// two ramps rising toward the deck front
		const double ux = GCos (n->theta) * side, uy = GSin (n->theta) * side;
		struct
		{
			gprim_t q;
			double	v, top[3], on[3], chk[2];
		} cands[54], ups[2];
		int nc = 0, nup = 0;
		for (int i = 0; i < 18; ++i)
		{
			const double v = (-0.85 + 0.1 * i) * ry;
			double		 bxy[2], t2[2], o2[2];
			ToWorld (n, u0 - side * L, v, bxy);
			ToWorld (n, u0, v, t2);
			ToWorld (n, u0 + side * 90, v, o2);
			cands[nc].q = RampMake (c, bxy[0], bxy[1], ux, uy, 112, 36, 40);
			cands[nc].v = v;
			cands[nc].top[0] = t2[0], cands[nc].top[1] = t2[1], cands[nc].top[2] = z0 + 112;
			cands[nc].on[0] = o2[0], cands[nc].on[1] = o2[1], cands[nc].on[2] = z0 + 112;
			cands[nc].chk[0] = bxy[0], cands[nc].chk[1] = bxy[1];
			nc++;
			for (int dir = 1; dir >= -1; dir -= 2)
			{
				double cxy[2];
				ToWorld (n, u0 - side * 36, v, cxy);
				const double vx = -GSin (n->theta) * dir, vy = GCos (n->theta) * dir, vt = v + dir * L;
				ToWorld (n, u0 - side * 36, vt, t2);
				ToWorld (n, u0 + side * 90, vt, o2);
				cands[nc].q = RampMake (c, cxy[0], cxy[1], vx, vy, 112, 36, 10);
				cands[nc].v = v + dir * L / 2;
				cands[nc].top[0] = t2[0], cands[nc].top[1] = t2[1], cands[nc].top[2] = z0 + 112;
				cands[nc].on[0] = o2[0], cands[nc].on[1] = o2[1], cands[nc].on[2] = z0 + 112;
				cands[nc].chk[0] = t2[0], cands[nc].chk[1] = t2[1];
				nc++;
			}
		}
		for (int i = nc - 1; i > 0; --i)
		{
			const int j = Ri (R, 0, i);
			if (j != i)
			{
				ups[0] = cands[i];
				cands[i] = cands[j];
				cands[j] = ups[0];
			}
		}
		for (int i = 0; i < nc && nup < 2; ++i)
		{
			if (!InsideRoom (c, cands[i].q.ox, cands[i].q.oy, 0.93) || !InsideRoom (c, cands[i].chk[0], cands[i].chk[1], 0.93))
				continue;
			if (nup && fabs (ups[0].v - cands[i].v) < 120)
				continue;
			if (!RampClear (c, &cands[i].q) || !LinesClear (c, cands[i].q.ox, cands[i].q.oy, 20))
				continue;
			cands[i].q.structural = true;
			ups[nup++] = cands[i];
		}
		for (int i = 0; i < nup; ++i)
		{
			PrimPush (prims, &ups[i].q);
			const double pts[3][3] = {
				{ups[i].q.ox, ups[i].q.oy, z0}, {ups[i].top[0], ups[i].top[1], ups[i].top[2]}, {ups[i].on[0], ups[i].on[1], ups[i].on[2]}};
			SegChain (&b->spines, pts, 3);
		}
		if (decor) // parapet blocks on the deck edge
			for (int i = 0; i < 3; ++i)
			{
				const double v = Rr (R, -0.7, 0.7) * ry;
				bool		 near_ramp = false;
				for (int k = 0; k < nup; ++k)
					near_ramp |= fabs (ups[k].v - v) < 90;
				if (near_ramp)
					continue;
				ToWorld (n, u0 + side * 14, v, w);
				gprim_t *q = Box (prims, 2, w[0], w[1], z0 + 128, 12, Rr (R, 26, 40), 16, n->theta, 0, 0);
				q->mat = M_FILL, q->decor = true;
			}
		if (decor) // ice pillars under the deck front
			for (int i = 0; i < 3; ++i)
			{
				const double v = Rr (R, -0.6, 0.6) * ry;
				ToWorld (n, u0 + side * 40, v, w);
				if (SpineClear (&b->spines, w[0], w[1], z0, 30) && PortalClear (n, w[0], w[1], 30) && LinesClear (c, w[0], w[1], 30))
				{
					const double a[3] = {w[0], w[1], z0 - 10}, e[3] = {w[0], w[1], z0 + 100};
					Clear (Cone (prims, 1, a, e, 30, 24), M_CLEARICE, 12, true);
				}
			}
		ToWorld (n, u0 + side * 60, 0, w);
		Spot (b, w[0], w[1], z0 + 112);
		break;
	}
	case A_STRONGHOLD:
	{
		PortalSpines (c, b->core);
		// plateau in the widest angular gap between portals
		double angs[GMAX_PORTALS];
		int	   na = 0;
		for (int k = 0; k < n->nportals; ++k)
		{
			int j = na++;
			for (; j > 0 && angs[j - 1] > n->portals[k].phi; --j)
				angs[j] = angs[j - 1];
			angs[j] = n->portals[k].phi;
		}
		double best = Rf (R) * G_TAU, gap = 0;
		for (int i = 0; i < na; ++i)
		{
			const double a = angs[i], e = i + 1 < na ? angs[i + 1] : angs[0] + G_TAU;
			if (e - a > gap)
				gap = e - a, best = (a + e) / 2;
		}
		best += Rr (R, -0.25, 0.25);
		static const double heights[4] = {80, 96, 96, 112};
		const double		hp = heights[(int)floor (Rf (R) * 4)];
		double				rp = n->R * Rr (R, 0.27, 0.33), dist = RadiusAt (n, best) * Rr (R, 0.4, 0.5), px = 0, py = 0;
		bool				ok = false;
		for (int i = 0; i < 14 && !ok; ++i)
		{
			px = n->x + GCos (best) * dist, py = n->y + GSin (best) * dist;
			ok = SpineClear (&b->spines, px, py, z0, rp + 10);
			if (!ok)
				rp *= 0.93, dist *= 1.03;
		}
		b->plateau.has = true, b->plateau.x = px, b->plateau.y = py, b->plateau.rp = rp, b->plateau.top = z0 + hp;
		gprim_t *cyl = Cyl (prims, 2, px, py, z0 + hp / 2 - 20, rp, hp / 2 + 20);
		cyl->r = 10, cyl->structural = true;
		// ramps tangent to the plateau edge, rising toward it
		int			 nr = 0, nused = 0;
		double		 used[24];
		const int	 want = Rf (R) < 0.5 ? 1 : 2;
		const double L = hp / TAN27, a0 = Rf (R) * G_TAU;
		for (int i = 0; i < 24 && nr < want; ++i)
		{
			const double a = a0 + i * G_TAU / 24;
			for (int tdir = 1; tdir >= -1; tdir -= 2)
			{
				bool close = false;
				for (int k = 0; k < nused; ++k)
					close |= fabs (GAtan2 (GSin (used[k] - a), GCos (used[k] - a))) < 1.2;
				if (close)
					break;
				const double ex = px + GCos (a) * (rp - 10), ey = py + GSin (a) * (rp - 10);
				const double tx = -GSin (a) * tdir, ty = GCos (a) * tdir;
				const double bx = ex - tx * L + GCos (a) * 26, by = ey - ty * L + GSin (a) * 26;
				gprim_t		 q = RampMake (c, bx, by, tx, ty, hp, 32, 30);
				if (!InsideRoom (c, bx, by, 0.9) || !InsideRoom (c, ex + GCos (a) * 40, ey + GSin (a) * 40, 0.92) || !RampClear (c, &q))
					continue;
				used[nused++] = a;
				q.structural = true;
				PrimPush (prims, &q);
				nr++;
				const double pts[3][3] = {{bx, by, z0}, {ex, ey, z0 + hp}, {px, py, z0 + hp}};
				SegChain (&b->spines, pts, 3);
				break;
			}
		}
		if (decor) // low cover on top, toward the room centre
			for (int i = 0; i < 3; ++i)
			{
				const double a = GAtan2 (n->y - py, n->x - px) + Rr (R, -1.1, 1.1), d = rp - 34;
				const double x = px + GCos (a) * d, y = py + GSin (a) * d;
				if (SpineClear (&b->spines, x, y, z0 + hp, 30))
				{
					gprim_t *q = Box (prims, 2, x, y, z0 + hp + 18, 30, 14, 20, a + G_PI / 2, 0, 0);
					q->mat = M_FILL, q->decor = true;
				}
			}
		Spot (b, px, py, z0 + hp);
		break;
	}
	case A_RING:
	{
		const double rc = n->R * Rr (R, 0.38, 0.46), rm = (rc + Mind (rx, ry)) / 2;
		gprim_t		*core = Cyl (prims, 1, n->x, n->y, z0 + H / 2, rc, H / 2 + 80);
		core->mat = M_CLEARICE, core->r = 30, core->k = 50, core->structural = true;
		double ring[15][3];
		for (int i = 0; i <= 14; ++i)
		{
			const double a = i / 14.0 * G_TAU, r = rm * RadiusAt (n, a) / n->R;
			ring[i][0] = n->x + GCos (a) * r, ring[i][1] = n->y + GSin (a) * r, ring[i][2] = z0;
		}
		SegChain (&b->spines, ring, 15);
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			const double	 a = GAtan2 (p->pos[1] - n->y, p->pos[0] - n->x), r = rm * RadiusAt (n, a) / n->R;
			const double	 tgt[3] = {n->x + GCos (a) * r, n->y + GSin (a) * r, z0};
			if (k == n->view_portal)
				memcpy (b->anchor, tgt, sizeof (tgt));
			if (p->arrival)
			{
				const double land[3] = {p->pos[0] + p->dir[0] * 80, p->pos[1] + p->dir[1] * 80, z0};
				SegPush (&b->spines, land, tgt);
			}
			else
			{
				const double pts[3][3] = {{p->pos[0], p->pos[1], z0}, {p->inner[0], p->inner[1], z0}, {tgt[0], tgt[1], tgt[2]}};
				SegChain (&b->spines, pts, 3);
			}
		}
		if (Rf (R) < 0.5) // a cut through the core
		{
			const double a = Rf (R) * G_PI, r = rm * 1.05;
			const double p0[3] = {n->x + GCos (a) * r, n->y + GSin (a) * r, z0}, p1[3] = {n->x - GCos (a) * r, n->y - GSin (a) * r, z0};
			const double t0[3] = {p0[0], p0[1], z0 + 40}, t1[3] = {p1[0], p1[1], z0 + 40};
			gprim_t		*q = Tube (prims, t0, t1, z0, z0, 64);
			q->stage = 3, q->k = 0, q->structural = true;
			SegPush (&b->spines, p0, p1);
		}
		if (decor) // cover hugging the outer wall side of the ring
			for (int i = 0; i < 4; ++i)
			{
				const double a = Rf (R) * G_TAU, r = (rm + SPINE_HW + 46) * RadiusAt (n, a) / n->R;
				const double x = n->x + GCos (a) * r, y = n->y + GSin (a) * r;
				if (SpineClear (&b->spines, x, y, z0, 26) && PortalClear (n, x, y, 30) && InsideRoom (c, x, y, 0.95) && LinesClear (c, x, y, 34))
				{
					gprim_t *q = Box (prims, 1, x, y, z0 + 20, 34, 22, 30, a + G_PI / 2 + Rr (R, -0.3, 0.3), 0, 0);
					q->mat = M_BLOCK, q->k = 6, q->decor = true;
				}
			}
		break;
	}
	case A_RIFT:
	{
		// the ledge goes on the long wall with fewer entrances; walkways run in the channel on the other side
		int pos = 0, neg = 0;
		for (int k = 0; k < n->nportals; ++k)
		{
			double u, v;
			ToLocal (n, n->portals[k].pos[0], n->portals[k].pos[1], &u, &v);
			if (v > ry * 0.3)
				pos++;
			else if (v < -ry * 0.3)
				neg++;
		}
		const double side = pos == neg ? Rsign (R) : pos < neg ? 1 : -1, vchan = -side * ry * 0.4;
		ToWorld (n, 0, vchan, b->core);
		b->core[2] = z0;
		memcpy (b->anchor, b->core, sizeof (b->core));
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			double			 pu, pv, pts[4][3], w[2];
			int				 np = 0;
			ToLocal (n, p->inner[0], p->inner[1], &pu, &pv);
			if (p->arrival)
				pts[np][0] = p->pos[0] + p->dir[0] * 80, pts[np][1] = p->pos[1] + p->dir[1] * 80, pts[np++][2] = z0;
			else
			{
				pts[np][0] = p->pos[0], pts[np][1] = p->pos[1], pts[np++][2] = z0;
				pts[np][0] = p->inner[0], pts[np][1] = p->inner[1], pts[np++][2] = z0;
			}
			if (Signd (pv) == side && fabs (pv) > ry * 0.2)
				ToWorld (n, pu, vchan, w); // ledge-side entrance: cross to the channel
			else
				ToWorld (n, pu * 0.85, vchan, w);
			pts[np][0] = w[0], pts[np][1] = w[1], pts[np++][2] = z0;
			memcpy (pts[np++], b->core, sizeof (b->core));
			SegChain (&b->spines, pts, np);
		}
		// ledge band along one long wall: the longest run clear of walkways
		const double v_in = side * ry * 0.12, v_out = side * (ry + 50), vmid = (v_in + v_out) / 2, hw = fabs (v_out - v_in) / 2;
		const double L = 112 / TAN27;
		int			 nus = 0, bs = -1, bl = 0, cs = -1;
		double		 us[256];
		bool		 ok_u[256];
		for (double u = -rx * 0.85; u <= rx * 0.85 && nus < 256; u += 16)
		{
			double w1[2], w2[2];
			ToWorld (n, u, v_in + side * 10, w1);
			ToWorld (n, u, vmid, w2);
			us[nus] = u;
			ok_u[nus++] = SpineClear (&b->spines, w1[0], w1[1], z0, 4) && SpineClear (&b->spines, w2[0], w2[1], z0, 4);
		}
		for (int i = 0; i <= nus; ++i)
		{
			if (i < nus && ok_u[i])
			{
				if (cs < 0)
					cs = i;
			}
			else if (cs >= 0)
			{
				if (i - cs > bl)
					bl = i - cs, bs = cs;
				cs = -1;
			}
		}
		if (bl * 16 >= L + 220)
		{
			const double ua = us[bs], ub = us[bs + bl - 1];
			const bool	 ramp_hi = Rf (R) < 0.5;
			const double lu0 = ramp_hi ? ua : ua + L, lu1 = ramp_hi ? ub - L : ub;
			double		 w[2];
			ToWorld (n, (lu0 + lu1) / 2, vmid, w);
			gprim_t *shelf = Box (prims, 2, w[0], w[1], z0 + 112 - 76, (lu1 - lu0) / 2, hw, 76, n->theta, 0, 0);
			shelf->mat = M_FILL, shelf->structural = true;
			const double dir = ramp_hi ? -1 : 1;
			double		 bxy[2], top[2];
			ToWorld (n, ramp_hi ? lu1 + L : lu0 - L, vmid, bxy);
			gprim_t q = RampMake (c, bxy[0], bxy[1], GCos (n->theta) * dir, GSin (n->theta) * dir, 112, hw, 30);
			q.structural = true;
			PrimPush (prims, &q);
			ToWorld (n, ramp_hi ? lu1 : lu0, vmid, top);
			const double pts[3][3] = {{bxy[0], bxy[1], z0}, {top[0], top[1], z0 + 112}, {w[0], w[1], z0 + 112}};
			SegChain (&b->spines, pts, 3);
			gledge_t *lg = &b->ledge;
			lg->has = true, lg->ramp_hi = ramp_hi, lg->side = side, lg->top = z0 + 112, lg->v_in = v_in, lg->v_out = v_out, lg->lu0 = lu0, lg->lu1 = lu1,
			lg->hw = hw;
			memcpy (lg->ramp_base, pts[0], sizeof (pts[0]));
			memcpy (lg->ramp_top, pts[1], sizeof (pts[1]));
			Spot (b, w[0], w[1], z0 + 112);
		}
		b->gallery_side = (int)side;
		if (decor)
			for (int i = 0; i < 3; ++i)
			{
				double p[2];
				if (!PickFree (c, 36, 40, 0.8, z0, p))
					continue;
				const double hx = Rr (R, 30, 50), hy = Rr (R, 22, 34), yaw = Rf (R) * 6;
				gprim_t		*q = Box (prims, 1, p[0], p[1], z0 + 24, hx, hy, 30, yaw, 0, 0);
				q->mat = M_BLOCK, q->k = 6, q->decor = true;
			}
		break;
	}
	case A_BREAKDOWN:
		PortalSpines (c, b->core);
		if (decor)
		{
			const int nb = Ri (R, 8, 15);
			for (int i = 0; i < nb; ++i)
			{
				const double hx = Rr (R, 30, 95), hy = Rr (R, 26, 70), hz = Rr (R, 22, 60);
				double		 p[2];
				if (!PickFree (c, Maxd (hx, hy) * 1.05, 40, 0.88, z0, p))
					continue;
				const double yaw = Rf (R) * 6, pitch = Rr (R, -0.35, 0.35), roll = Rr (R, -0.3, 0.3);
				gprim_t		*q = Box (prims, 1, p[0], p[1], z0 + hz * 0.45, hx, hy, hz, yaw, pitch, roll);
				q->mat = M_BLOCK, q->k = 10, q->r = 4, q->decor = true;
			}
			for (int i = 0; i < 2; ++i) // gentle rubble mounds
			{
				double p[2];
				if (!PickFree (c, 130, 30, 0.75, z0, p))
					continue;
				const double ex = Rr (R, 130, 190), ey = Rr (R, 110, 160), ez = Rr (R, 66, 86), th = Rf (R) * 6;
				gprim_t		*q = Ell (prims, 1, p[0], p[1], z0 - 24, ex, ey, ez, th);
				q->mat = M_BLOCK, q->k = 50, q->decor = true, q->mound = true;
			}
		}
		break;
	case A_ARENA:
		PortalSpines (c, b->core);
		if (decor)
		{
			const int np = Ri (R, 3, 6);
			for (int i = 0; i < np; ++i)
			{
				const double r = Rr (R, 26, 46);
				double		 p[2];
				if (!PickFree (c, r * 1.4 + 10, 50, 0.78, z0, p))
					continue;
				const double a[3] = {p[0], p[1], z0 - 30}, e[3] = {p[0], p[1], z0 + H + 60};
				Clear (Cone (prims, 1, a, e, r * 1.45, r), M_CLEARICE, 24, true);
				Spot (b, p[0], p[1], z0);
			}
		}
		break;
	case A_ENTRANCE:
	{
		PortalSpines (c, b->core);
		const double a[3] = {n->x, n->y, z0 + H * 0.55}, e[3] = {n->x + 30, n->y - 20, z0 + H + 520};
		gprim_t		*q = Cone (prims, 0, a, e, 110, 80);
		Noisy (q, wall_amp, 0, 40, 1, 1);
		q->shaft = true;
		break;
	}
	case A_EXTRACTION:
	{
		PortalSpines (c, b->core);
		const double a[3] = {n->x, n->y, z0 + H * 0.5}, e[3] = {n->x - 20, n->y + 40, z0 + H + 560};
		Noisy (Cone (prims, 0, a, e, 120, 70), wall_amp, 0, 40, 1, 1);
		break;
	}
	default:
		PortalSpines (c, b->core);
	}

	if (decor && FightArch (n->arche)) // cover near each floor-level portal, flanking the approach
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			if (p->arrival || p->kind == E_POCKET)
				continue;
			for (int t = 0; t < 10; ++t)
			{
				const double fwd = Rr (R, 130, 200), sg = Rsign (R), lat = sg * Rr (R, 85, 130);
				const double x = p->inner[0] + p->dir[0] * fwd - p->dir[1] * lat, y = p->inner[1] + p->dir[1] * fwd + p->dir[0] * lat;
				if (!InsideRoom (c, x, y, 0.92) || !SpineClear (&b->spines, x, y, z0, 40) || !LinesClear (c, x, y, 36))
					continue;
				if (b->plateau.has && Hyp2 (x - b->plateau.x, y - b->plateau.y) < b->plateau.rp + 60)
					continue;
				const double hx = Rr (R, 30, 38), hy = Rr (R, 20, 30), yaw = GAtan2 (p->dir[1], p->dir[0]) + G_PI / 2 + Rr (R, -0.4, 0.4);
				gprim_t		*q = Box (prims, 1, x, y, z0 + 22, hx, hy, 30, yaw, 0, 0);
				q->mat = M_BLOCK, q->k = 6, q->decor = true;
				Spot (b, x, y, z0);
				break;
			}
		}

	// glacial topology the formations pass can read: a talus cone of ice debris (it becomes a frozen waterfall) and a
	// scoured meltwater hollow (it becomes a frozen pool)
	if (decor && FightArch (n->arche))
	{
		for (int pass = 0; pass < 2; ++pass)
		{
			if (Rf (R) >= (pass ? 0.6 : 0.65))
				continue;
			const double r = pass ? 110 : Rr (R, 100, 130), need = pass ? 110 : r * 0.9;
			double		 p[2];
			bool		 found = false;
			for (int i = 0; i < 6 && !found; ++i)
			{
				if (!PickFree (c, need, 30, 0.72, z0, p))
					continue;
				found = true;
				if (b->ledge.has)
				{
					double u, v;
					ToLocal (n, p[0], p[1], &u, &v);
					const gledge_t *lg = &b->ledge;
					const double	Lr = 112 / TAN27;
					found = !(v * lg->side > lg->v_in * lg->side - need - 20 && u > lg->lu0 - Lr - need && u < lg->lu1 + Lr + need);
				}
			}
			if (!found)
				continue;
			if (!pass)
			{
				const double ey = r * Rr (R, 0.8, 1), ez = Rr (R, 125, 145), th = Rf (R) * 6;
				gprim_t		*q = Ell (prims, 1, p[0], p[1], z0 - 70, r, ey, ez, th);
				q->mat = M_GRAVEL, q->k = 50, q->decor = true, q->mound = true;
			}
			else
			{
				const double ex = Rr (R, 100, 130), ey = Rr (R, 80, 110), th = Rf (R) * 6;
				gprim_t		*q = Ell (prims, 0, p[0], p[1], z0 + 2, ex, ey, 28, th);
				q->mat = M_GRAVEL, q->k = 24;
			}
		}
	}

	// landmark
	if (n->arche == A_ENTRANCE)
	{
		const double a[3] = {n->x + 30, n->y - 20, z0 + H + 470}, e[3] = {n->x + 30, n->y - 20, z0 + H + 560};
		Clear (Cone (prims, 1, a, e, 150, 150), M_BEACON, 0, false);
		b->has_lm = true, b->lm[0] = n->x, b->lm[1] = n->y, b->lm[2] = z0 + H;
	}
	else if (n->arche == A_EXTRACTION)
	{
		double p[2];
		if (!PickFree (c, 50, 60, 0.6, z0, p))
			p[0] = n->x + 60, p[1] = n->y;
		const double a[3] = {p[0], p[1], z0 - 20}, e[3] = {p[0], p[1], z0 + 150};
		Clear (Cone (prims, 1, a, e, 34, 16), M_BEACON, 10, false);
		b->has_lm = true, b->lm[0] = p[0], b->lm[1] = p[1], b->lm[2] = z0 + 120;
	}
	else if (n->arche != A_POCKET && decor)
	{
		double *s = c->lm_spot;
		if (c->has_lm_spot && !(SpineClear (&b->spines, s[0], s[1], z0, 60) && PlateauClear (c, s[0], s[1], 50) && LedgeRampClear (c, s[0], s[1], 90) &&
								LedgeBandClear (c, s[0], s[1], 90)))
			c->has_lm_spot = PickLandmark (c, true, s);
		if (c->has_lm_spot && !LedgeBandClear (c, s[0], s[1], 90))
			c->has_lm_spot = PickFree (c, 90, 60, 0.8, z0, s);
		if (!c->has_lm_spot)
			c->has_lm_spot = PickFree (c, 70, 60, 0.8, z0, s);
	}
	if (n->arche != A_ENTRANCE && n->arche != A_EXTRACTION && n->arche != A_POCKET && decor && c->has_lm_spot) // else no room off the walkways
	{
		const double *s = c->lm_spot;
		double		  zb = z0; // stand the landmark on the deck or ledge if it falls there
		double		  u, v;
		ToLocal (n, s[0], s[1], &u, &v);
		if (b->deck.has && u * b->deck.side > b->deck.u0 * b->deck.side + 30)
			zb = b->deck.top;
		if (b->ledge.has && v * b->ledge.side > b->ledge.v_in * b->ledge.side - 40 && u > b->ledge.lu0 - 60 && u < b->ledge.lu1 + 60)
			zb = b->ledge.top;
		b->has_lm = true;
		BuildLandmark (n, n->lm_type, R, s, prims, zb, z0 + H, b->lm);
	}
	if (n->arche == A_POCKET)
		b->has_lm = true, b->lm[0] = n->x, b->lm[1] = n->y, b->lm[2] = z0 + 24;

	SegsToSpines (&b->spines, prims, 0);
}

/* ---------------- hub: moulin atrium ---------------- */

// Vertical-walled ice hall two tiers tall. A balcony shelf at the upper tier carries the route's first visit; the route
// comes back in at the floor. A frozen waterfall falls from a moulin shaft onto a debris mound in the middle, and a
// helix hallway wound round the outside of the hall joins floor, balcony and a mezzanine above it.

static double Wrap (double a)
{
	return a - floor (a / G_TAU) * G_TAU;
}
static bool AngIn (double a, double a0, double span, double pad)
{
	return Wrap (a - a0 + pad) <= span + 2 * pad;
}
static double AngDist (double x, double y)
{
	return fabs (GAtan2 (GSin (x - y), GCos (x - y)));
}
static void P2 (const gnode_t *n, double a, double r, double z, double *out)
{
	out[0] = n->x + GCos (a) * r, out[1] = n->y + GSin (a) * r, out[2] = z;
}

typedef struct
{
	double a0, span, zB, rb, ringR;
	bool   ok;
	double th0, sweep;
} ghelix_t;

#define HELIX_MAXPTS 24

static void HelixBase (gprim_t *q, double rough)
{
	Noisy (q, 6 * rough, 4 * rough, 30, 1.5, 0.8);
}

static void AtriumHelix (groomctx_t *c, ghelix_t *h)
{
	const gnode_t *n = c->n;
	grng_t		  *R = c->R;
	const double   RR = n->R, z0 = n->z0, zB = h->zB, zU = zB + 168, rw = 70, rh = 64, rough = c->P->rough;
	const double   room = G_TAU - h->span;
	struct
	{
		int	   cost;
		double e1, s1, e2, s2, sw1, sw2, msp, cc, A, ph;
		int	   kk;
	} best = {-1};
	for (int t = 0; t < 16; ++t)
	{
		const bool	 low_hi = (t & 1) == 0;
		const double e1 = low_hi ? h->a0 + h->span : h->a0, s1 = low_hi ? 1 : -1, e2 = low_hi ? h->a0 : h->a0 + h->span, s2 = -s1;
		const double sw1 = Rr (R, 1.25, 2.0), sw2 = Rr (R, 1.2, 1.7), msp = Rr (R, 0.7, 1.0);
		if (sw1 + sw2 + msp > room + 1.2)
			continue; // the high end may pass over the low start, but not too far
		const double cc = Rr (R, 100, 128), A = Rr (R, 55, 85), ph = Rf (R) * G_TAU;
		const int	 kk = Ri (R, 2, 3);
		int			 cost = 0;
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			if (p->lvl > 0 && !p->arrival)
				continue;
			for (int i = 0; i <= 22; ++i)
			{
				const double u = 0.12 + 0.04 * i;
				if (AngDist (e1 + s1 * sw1 * (1 - u), p->phi) < 0.27)
				{
					cost++;
					break;
				}
			}
			if (AngDist (e2 + s2 * sw2 * 0.02, p->phi) < 0.25)
				cost++; // nothing right under the upper leg's start
		}
		if (best.cost < 0 || cost < best.cost)
		{
			best.cost = cost, best.e1 = e1, best.s1 = s1, best.e2 = e2, best.s2 = s2, best.sw1 = sw1, best.sw2 = sw2, best.msp = msp;
			best.cc = cc, best.A = A, best.ph = ph, best.kk = kk;
		}
		if (!cost)
			break;
	}
	h->ok = false;
	if (best.cost != 0)
		return;
	h->ok = true;

	double legs[2][HELIX_MAXPTS][5];
	int	   nleg[2];
	for (int l = 0; l < 2; ++l)
	{
		const double a_start = l ? best.e2 : best.e1 + best.s1 * best.sw1, dir = l ? best.s2 : -best.s1, sw = l ? best.sw2 : best.sw1;
		const double zA = l ? zB : z0, zC = l ? zU : zB;
		const int	 N = (int)ceil (sw / 0.11);
		for (int i = 0; i <= N; ++i)
		{
			const double u = (double)i / N, a = a_start + dir * sw * u, r = RR + best.cc + best.A * GSin (best.kk * a + best.ph);
			const double f = u - 0.6 * GSin (4 * G_PI * u) / (4 * G_PI);
			double		*q = legs[l][i];
			q[0] = n->x + GCos (a) * r, q[1] = n->y + GSin (a) * r, q[2] = zA + (zC - zA) * f, q[3] = r, q[4] = a;
		}
		for (int i = 0; i < N; ++i)
		{
			const double *A = legs[l][i], *B = legs[l][i + 1];
			const double  ta[3] = {A[0], A[1], A[2] + 46}, tb[3] = {B[0], B[1], B[2] + 46};
			HelixBase (OTubeF (c->prims, ta, tb, A[2], B[2], rw, rh), rough);
			SegPush (&c->b->spines, A, B);
		}
		nleg[l] = N + 1;
	}
	const struct
	{
		const double *p;
		double		  rin, z;
	} doors[4] = {
		{legs[0][0], h->ringR, z0},
		{legs[0][nleg[0] - 1], h->rb, zB},
		{legs[1][0], h->rb, zB},
		{legs[1][nleg[1] - 1], RR - 60, zU},
	};
	for (int i = 0; i < 4; ++i)
	{
		double q[3];
		P2 (n, doors[i].p[4], doors[i].rin, doors[i].z, q);
		const double ta[3] = {q[0], q[1], doors[i].z + 46}, tb[3] = {doors[i].p[0], doors[i].p[1], doors[i].z + 46};
		HelixBase (OTubeF (c->prims, ta, tb, doors[i].z, doors[i].z, rw - 4, rh), rough);
		SegPush (&c->b->spines, q, doors[i].p);
	}
	// mezzanine shelf carrying on past the upper leg's arrival
	const double *pu = legs[1][nleg[1] - 1];
	const double  ma0 = best.s2 > 0 ? pu[4] - 0.12 : pu[4] - best.msp, mspan = best.msp + 0.12;
	gprim_t		 *shelf = Arc (c->prims, 2, n->x, n->y, RR - 118, RR + 70, ma0, mspan, zU, zU, zU - 56, zU - 56);
	shelf->mat = M_ICE, shelf->structural = true;
	const int NS = (int)Maxd (3, ceil (mspan / 0.18));
	double	  prev[3], q[3];
	for (int i = 0; i <= NS; ++i)
	{
		P2 (n, ma0 + mspan * i / NS, RR - 58, zU, q);
		if (i)
			SegPush (&c->b->spines, prev, q);
		memcpy (prev, q, sizeof (q));
	}
	// windows where a leg runs just behind the wall
	int nw = 0;
	for (int l = 0; l < 2; ++l)
	{
		int last = -9;
		for (int i = 3; i < nleg[l] - 3 && nw < 4; ++i)
		{
			const double *p = legs[l][i], gap = p[3] - rw - RR;
			if (gap < 10 || gap > 95 || i - last < 6)
				continue;
			double w[3];
			P2 (n, p[4], RR - 40, p[2] + 58, w);
			const double e[3] = {p[0], p[1], p[2] + 58};
			gprim_t		*o = OTube (c->prims, w, e, 42, 26);
			o->k = 16, o->scal = 1.2, o->facet = 0.6;
			nw++, last = i;
		}
	}
	P2 (n, ma0 + mspan / 2, RR - 58, zU, q);
	Spot (c->b, q[0], q[1], q[2]);
	h->th0 = legs[0][0][4], h->sweep = best.sw1;
}

static void BuildAtrium (groomctx_t *c)
{
	const gnode_t	*n = c->n;
	const gparams_t *P = c->P;
	grng_t			*R = c->R;
	gprims_t		*prims = c->prims;
	groom_t			*b = c->b;
	const double	 z0 = n->z0, RR = n->R, H = n->H, balc = n->balc, zB = z0 + balc, rough = P->rough;
	const bool		 decor = P->decor;
	double			 q[3], q2[3];
	b->core[0] = n->x, b->core[1] = n->y, b->core[2] = z0;

	gprim_t *cav = Cyl (prims, 0, n->x, n->y, z0 + H / 2 - 30, RR, H / 2 + 30);
	cav->r = 120, cav->mat = M_ICE, cav->has_floor = true, cav->floor = z0;
	Noisy (cav, 10 * rough, 16 * rough, 40, 1.3, 1.1);

	// balcony span: the complement of the largest gap between upper portals
	double a0 = Rf (R) * G_TAU, span = 1.2;
	double angs[GMAX_PORTALS];
	int	   na = 0;
	for (int k = 0; k < n->nportals; ++k)
		if (n->portals[k].lvl > 0 && !n->portals[k].arrival)
		{
			const double a = Wrap (n->portals[k].phi);
			int			 j = na++;
			for (; j > 0 && angs[j - 1] > a; --j)
				angs[j] = angs[j - 1];
			angs[j] = a;
		}
	if (balc > 0 && na)
	{
		int	   gi = 0;
		double gap = -1;
		for (int i = 0; i < na; ++i)
		{
			const double g = i + 1 < na ? angs[i + 1] - angs[i] : angs[0] + G_TAU - angs[i];
			if (g > gap)
				gap = g, gi = i;
		}
		const double first = angs[(gi + 1) % na], pad = 0.32;
		span = na > 1 ? G_TAU - gap : 0;
		a0 = first - pad, span += 2 * pad;
		if (span < 1.25)
			a0 -= (1.25 - span) / 2, span = 1.25;
	}
	const double bw = Rr (R, 132, 160), rin = RR - bw, rb = RR - bw / 2 - 6, ringR = RR * 0.56;
	bool		 has_ramp = false;
	double		 ramp_s0 = 0, ramp_sweep = 0;
	if (balc > 0)
	{
		gprim_t *shelf = Arc (prims, 2, n->x, n->y, rin, RR + 90, a0, span, zB, zB, zB - 56, zB - 56);
		shelf->mat = M_ICE, shelf->structural = true;
		// walkway along the balcony and in from each upper portal
		const int NS = (int)Maxd (3, ceil (span / 0.18));
		for (int i = 0; i < NS; ++i)
		{
			P2 (n, a0 + span * i / NS, rb, zB, q);
			P2 (n, a0 + span * (i + 1) / NS, rb, zB, q2);
			SegPush (&b->spines, q, q2);
		}
		for (int k = 0; k < n->nportals; ++k)
		{
			const gportal_t *p = &n->portals[k];
			if (p->lvl > 0 && !p->arrival)
			{
				double pts[3][3] = {{p->pos[0], p->pos[1], zB}, {p->inner[0], p->inner[1], zB}};
				P2 (n, p->phi, rb, zB, pts[2]);
				SegChain (&b->spines, (const double (*)[3])pts, 3);
			}
		}
		const double run = balc / TAN27 + 30, rr = RR - 58, sweep = run / rr;
		// terraces: a mezzanine above the balcony, reached by a helix hallway wound round the outside of the hall
		if (P->terraces)
		{
			ghelix_t h = {a0, span, zB, rb, ringR};
			AtriumHelix (c, &h);
			if (h.ok)
				has_ramp = true, ramp_s0 = h.th0, ramp_sweep = h.sweep;
		}
		if (!has_ramp && Rf (R) < 0.75) // otherwise maybe a spiral ramp down the wall from one end of the balcony
		{
			const bool lo_first = Rf (R) < 0.5;
			for (int e = 0; e < 2 && !has_ramp; ++e)
			{
				const int	 end = lo_first ? 1 - e : e;
				const double s0 = end ? a0 + span : a0 - sweep;
				bool		 blocked = false;
				for (int k = 0; k < n->nportals && !blocked; ++k)
				{
					const gportal_t *p = &n->portals[k];
					const bool		 upper = p->lvl > 0 && !p->arrival;
					blocked = AngIn (p->phi, s0, sweep, upper ? 0.25 : 0.3);
				}
				if (blocked)
					continue;
				const double zt0 = end ? zB : z0, zt1 = end ? z0 : zB;
				gprim_t		*rq = Arc (prims, 2, n->x, n->y, RR - 116, RR + 90, s0, sweep, zt0, zt1, z0 - 40, z0 - 40);
				rq->mat = M_ICE, rq->structural = true;
				double pts[8][3];
				for (int i = 0; i <= 6; ++i)
				{
					const double t = end ? i / 6.0 : 1 - i / 6.0; // pts run from the balcony down to the floor
					P2 (n, s0 + sweep * t, rr, zt0 + (zt1 - zt0) * t, pts[i]);
				}
				P2 (n, GAtan2 (pts[6][1] - n->y, pts[6][0] - n->x), ringR, z0, pts[7]);
				SegChain (&b->spines, (const double (*)[3])pts, 8);
				has_ramp = true, ramp_s0 = s0, ramp_sweep = sweep;
			}
		}
		if (decor) // parapet blocks along the balcony edge, with gaps
			for (double a = a0 + 0.12; a < a0 + span - 0.12; a += Rr (R, 0.16, 0.3))
			{
				if (Rf (R) < 0.35)
					continue;
				P2 (n, a, rin + 12, 0, q);
				const double hy = Rr (R, 24, 40), hz = 14 + Rr (R, 0, 8);
				gprim_t		*pq = Box (prims, 2, q[0], q[1], zB + 14, 12, hy, hz, a, 0, 0);
				pq->mat = M_ICE, pq->decor = true;
			}
		if (decor) // clear-ice columns under the balcony front
			for (int i = 0; i < 3; ++i)
			{
				const double a = a0 + span * (0.15 + 0.7 * Rf (R));
				bool		 near_door = false;
				for (int k = 0; k < n->nportals; ++k)
				{
					const gportal_t *p = &n->portals[k];
					near_door |= (!(p->lvl > 0) || p->arrival) && AngDist (p->phi, a) < 0.35;
				}
				if (near_door)
					continue;
				P2 (n, a, rin + 34, 0, q);
				const double ea[3] = {q[0], q[1], z0 - 10}, eb[3] = {q[0], q[1], zB - 30};
				const double r1 = Rr (R, 30, 40), r2 = Rr (R, 22, 30);
				Clear (Cone (prims, 1, ea, eb, r1, r2), M_CLEARICE, 30, true);
			}
		P2 (n, a0 + span / 2, rb, zB, q);
		Spot (b, q[0], q[1], q[2]);
		b->has_balcony = true, b->balc_rin = rin, b->balc_a0 = a0, b->balc_span = span, b->balc_z = zB;
	}
	// floor: ring walkway round the central mound, spokes in from the floor portals
	for (int i = 0; i < 18; ++i)
	{
		P2 (n, i / 18.0 * G_TAU, ringR, z0, q);
		P2 (n, (i + 1) / 18.0 * G_TAU, ringR, z0, q2);
		SegPush (&b->spines, q, q2);
	}
	bool approach = false;
	for (int k = 0; k < n->nportals; ++k)
	{
		const gportal_t *p = &n->portals[k];
		if (p->lvl > 0 && !p->arrival)
			continue;
		P2 (n, p->phi, ringR, z0, q);
		if (!approach)
			approach = true, memcpy (b->anchor, q, sizeof (q));
		if (p->arrival)
		{
			double land[3];
			PortalStand (n, p, land);
			SegPush (&b->spines, land, q);
		}
		else
		{
			double pts[3][3] = {{p->pos[0], p->pos[1], z0}, {p->inner[0], p->inner[1], z0}};
			memcpy (pts[2], q, sizeof (q));
			SegChain (&b->spines, (const double (*)[3])pts, 3);
		}
	}
	if (!approach)
	{
		P2 (n, 0, ringR, z0, q);
		memcpy (b->anchor, q, sizeof (q));
	}
	// wall lobes at floor level, away from the balcony and the ramp: break up the circle
	for (int i = 0; i < 3; ++i)
	{
		const double a = Rf (R) * G_TAU;
		if (balc > 0 && AngIn (a, a0, span, 0.5))
			continue;
		if (has_ramp && AngIn (a, ramp_s0, ramp_sweep, 0.4))
			continue;
		P2 (n, a, RR * 0.96, 0, q);
		const double lr = Rr (R, 150, 210), ly = lr * Rr (R, 0.6, 0.9), lz = Rr (R, 140, 190);
		gprim_t		*l = Ell (prims, 0, q[0], q[1], z0 + 40, lr, ly, lz, a);
		SetNoisy (l, z0, 10 * rough, 16 * rough, 70);
		l->scal = 1.4, l->has_ceil = true, l->ceil = z0 + 150;
	}
	// moulin: debris mound, shaft in the ceiling, frozen fall
	const double ma = Rf (R) * G_TAU, mo = Rr (R, 0, 0.1) * RR;
	const double cx = n->x + GCos (ma) * mo, cy = n->y + GSin (ma) * mo;
	const double rm = Mind (ringR - SPINE_HW - 70, RR * 0.3), mtop = z0 + Rr (R, 60, 84);
	{
		const double my = rm * Rr (R, 0.8, 0.95), th = Rf (R) * G_TAU;
		gprim_t		*mq = Ell (prims, 1, cx, cy, mtop - 120, rm, my, 120, th);
		mq->mat = M_GRAVEL, mq->k = 50, mq->structural = true;
	}
	const double ceilz = z0 + H;
	{
		const double sa[3] = {cx, cy, ceilz - 80};
		const double dx = Rr (R, -40, 40), dy = Rr (R, -40, 40);
		const double sb[3] = {cx + dx, cy + dy, ceilz + 700};
		gprim_t		*sh = Cone (prims, 0, sa, sb, 96, 70);
		Noisy (sh, 8 * rough, 0, 60, 1.6, 1);
		sh->shaft = true;
	}
	if (decor)
	{
		const double fa[3] = {cx, cy, ceilz + 60}, fb[3] = {cx, cy, mtop + 6};
		Clear (Cone (prims, 1, fa, fb, 50, 84), M_CLEARICE, 34, true);
		const int	 nl = Ri (R, 5, 7);
		const double ph = Rf (R) * G_TAU;
		for (int i = 0; i < nl; ++i) // draped lobes running down the mound
		{
			const double a = ph + (double)i / nl * G_TAU + Rr (R, -0.3, 0.3), L = rm * Rr (R, 0.75, 1.05);
			const double la[3] = {cx + GCos (a) * 30, cy + GSin (a) * 30, mtop + 30}, lb[3] = {cx + GCos (a) * L, cy + GSin (a) * L, z0 + 4};
			const double r1 = Rr (R, 48, 64), r2 = Rr (R, 20, 30);
			Clear (Cone (prims, 1, la, lb, r1, r2), M_CLEARICE, 26, true);
		}
		for (int i = 0; i < 6; ++i) // flutes on the column
		{
			const double a = Rf (R) * G_TAU, h0 = Rr (R, 0.35, 0.8);
			const double la[3] = {cx + GCos (a) * 58, cy + GSin (a) * 58, ceilz - 20};
			const double lb[3] = {cx + GCos (a) * 74, cy + GSin (a) * 74, mtop + (ceilz - mtop) * (1 - h0)};
			Clear (Cone (prims, 1, la, lb, 14, 22), M_CLEARICE, 14, true);
		}
		b->has_lm = true, b->lm[0] = cx, b->lm[1] = cy, b->lm[2] = z0 + Maxd (150, balc * 0.6 + 60);
		// ice blocks on the floor between the ring and the wall, off the walkways
		int nb = 0;
		for (int t = 0; t < 60 && nb < 6; ++t)
		{
			const double a = Rf (R) * G_TAU, d = Rf (R) < 0.6 ? Rr (R, ringR + 70, RR - 60) : Rr (R, rm + 40, ringR - 50);
			P2 (n, a, d, 0, q);
			const double hx = Rr (R, 30, 70), hy = Rr (R, 24, 50), hz = Rr (R, 24, 46), r = Maxd (hx, hy);
			bool		 free = PortalClear (n, q[0], q[1], r);
			for (int i = 0; i < b->spines.n && free; ++i)
			{
				const double *s0 = b->spines.s[i], *s1 = b->spines.s[i] + 3;
				free = Maxd (s0[2], s1[2]) > z0 + 40 || SegDist2D (q[0], q[1], s0[0], s0[1], s1[0], s1[1]) > r + SPINE_HW + 12;
			}
			if (!free)
				continue;
			const double yaw = Rf (R) * G_TAU, pitch = Rr (R, -0.3, 0.3), roll = Rr (R, -0.25, 0.25);
			gprim_t		*bq = Box (prims, 1, q[0], q[1], z0 + hz * 0.45, hx, hy, hz, yaw, pitch, roll);
			bq->mat = M_BLOCK, bq->k = 8, bq->r = 4, bq->decor = true;
			Spot (b, q[0], q[1], z0);
			nb++;
		}
	}
	Spot (b, cx, cy, mtop);
	b->has_mound = true, b->mound[0] = cx, b->mound[1] = cy, b->mound[2] = rm, b->mound[3] = mtop;
	SegsToSpines (&b->spines, prims, 0);
}

/* ---------------- tunnels ---------------- */

typedef struct
{
	gpts_t	path, upper; // upper: a braid's second strand
	gsegs_t spines;
	gpts_t	ambush; // closets off a braid
} gtunnel_t;

typedef struct
{
	gpts_t *v;
	int		n, cap;
} gtaken_t; // polylines already laid, for keeping later tunnels apart

static void TakenPush (gtaken_t *t, const gpts_t *pts)
{
	if (t->n == t->cap)
	{
		t->cap = t->cap ? t->cap * 2 : 16;
		t->v = (gpts_t *)realloc (t->v, (size_t)t->cap * sizeof (*t->v));
	}
	gpts_t *d = &t->v[t->n++];
	memset (d, 0, sizeof (*d));
	for (int i = 0; i < pts->n; ++i)
		PtsPush (d, pts->p[i][0], pts->p[i][1], pts->p[i][2]);
}
static bool NearTaken (const gtaken_t *t, double x, double y, double d)
{
	for (int k = 0; k < t->n; ++k)
		for (int i = 0; i + 1 < t->v[k].n; ++i)
			if (SegDist2D (x, y, t->v[k].p[i][0], t->v[k].p[i][1], t->v[k].p[i + 1][0], t->v[k].p[i + 1][1]) < d)
				return true;
	return false;
}
static bool InOtherRoom (const gmission_t *m, int a, int b, double x, double y, double pad)
{
	for (int i = 0; i < m->nnodes; ++i)
		if (i != a && i != b && Hyp2 (x - m->nodes[i].x, y - m->nodes[i].y) < m->nodes[i].reff + pad)
			return true;
	return false;
}
static const gportal_t *EdgePortal (const gnode_t *n, int edge)
{
	for (int k = 0; k < n->nportals; ++k)
		if (n->portals[k].edge == edge)
			return &n->portals[k];
	return &n->portals[0];
}

static const struct
{
	int n;
	struct
	{
		double rw, rh, h;
	} s[2];
} glacier_profiles[] = {
	{1, {{1.0, 0.92, 0.62}}},					   // round
	{2, {{0.88, 0.78, 1.28}, {0.52, 0.95, 0.42}}}, // keyhole
	{1, {{0.6, 1.45, 0.95}}},					   // canyon
	{1, {{1.38, 0.66, 0.4}}},					   // low
};
enum
{
	PR_ROUND,
	PR_KEYHOLE,
	PR_CANYON,
	PR_LOW
};

static void TunnelBase (gprim_t *q, double rough)
{
	Noisy (q, 8 * rough, 5 * rough, 30, 1.6, 0.7);
}

static void AddSect (gprims_t *prims, const double *A, const double *B, double r, int pr, double rough)
{
	for (int i = 0; i < glacier_profiles[pr].n; ++i)
	{
		const double rw = glacier_profiles[pr].s[i].rw, rh = glacier_profiles[pr].s[i].rh, h = glacier_profiles[pr].s[i].h;
		const double a[3] = {A[0], A[1], A[2] + h * r}, b[3] = {B[0], B[1], B[2] + h * r};
		TunnelBase (OTubeF (prims, a, b, A[2], B[2], rw * r, rh * r), rough);
	}
}

typedef struct
{
	const gportal_t *pa, *pb;
	double			 s0[2], t0[2], za, zb, r, rough, stub;
} gbraidctx_t;

// Braid: two strands weave from portal to portal. They share a wide mouth at each end, split sideways, and cross in the
// middle with the upper strand bridging over the lower one. The upper strand climbs and descends by ice stairs. Slots
// in the rib between them give overlooks and one-way drops from the upper strand; ambush closets open off the outer
// walls.
static bool
BraidPrims (const gmission_t *m, const gedge_t *e, const gparams_t *P, grng_t *R, gtaken_t *taken, const gbraidctx_t *c, gprims_t *prims, gtunnel_t *tn)
{
	const gportal_t *pa = c->pa, *pb = c->pb;
	const double	 s1[2] = {c->s0[0] - pa->dir[0] * c->stub, c->s0[1] - pa->dir[1] * c->stub};
	const double	 t1[2] = {c->t0[0] - pb->dir[0] * c->stub, c->t0[1] - pb->dir[1] * c->stub};
	const double	 L = Hyp2 (t1[0] - s1[0], t1[1] - s1[1]);
	if (L < 640)
		return false;
	const double fx = (t1[0] - s1[0]) / L, fy = (t1[1] - s1[1]) / L, lx = -fy, ly = fx;
	const double W = Rr (R, 105, 140), Hs = Ri (R, 10, 11) * 16, sg = Rsign (R);
	const double sr = Hs * 1.1 / L, u0 = 0.1, u1 = u0 + sr, u3 = 0.9, u2 = u3 - sr;
	if (u1 + 0.06 > u2)
		return false;
	const double za = c->za, zb = c->zb, rough = c->rough;
#define BASEZ(u) (za + (zb - za) * Clampd (((u) - 0.12) / 0.76, 0, 1))
#define OFF(u)	 (W * GSin (G_TAU * (u)) * Mind (1, GSin (G_PI * (u)) * 1.6))
#define UPZ(u)	 ((u) <= u0 || (u) >= u3 ? 0 : (u) < u1 ? Hs * ((u) - u0) / sr : (u) > u2 ? Hs * (u3 - (u)) / sr : Hs)
	const int N = (int)Maxd (10, ceil (L / 70));
	gpts_t	  lower = {0}, upper = {0};
	for (int i = 0; i <= N; ++i)
	{
		const double u = (double)i / N, cx = s1[0] + fx * L * u, cy = s1[1] + fy * L * u, o = OFF (u) * sg, z = BASEZ (u);
		PtsPush (&lower, cx + lx * o, cy + ly * o, z);
		PtsPush (&upper, cx - lx * o, cy - ly * o, z + UPZ (u));
	}
	for (int s = 0; s < 2; ++s)
	{
		const gpts_t *l = s ? &upper : &lower;
		for (int i = 0; i < l->n; ++i)
			if (InOtherRoom (m, e->a, e->b, l->p[i][0], l->p[i][1], 120) || NearTaken (taken, l->p[i][0], l->p[i][1], 150))
			{
				PtsFree (&lower);
				PtsFree (&upper);
				return false;
			}
	}
#define BRAIDBASE(q) Noisy ((q), 7 * rough, 4 * rough, 28, 1.6, 0.8)
	// mouths: portal stubs into a wide hall where the strands meet
	for (int i = 0; i < 2; ++i)
	{
		const double A[3] = {i ? t1[0] : c->s0[0], i ? t1[1] : c->s0[1], i ? zb : za};
		const double B[3] = {i ? c->t0[0] : s1[0], i ? c->t0[1] : s1[1], i ? zb : za};
		const double a[3] = {A[0], A[1], A[2] + 52}, b[3] = {B[0], B[1], B[2] + 52};
		BRAIDBASE (OTubeF (prims, a, b, A[2], B[2], c->r, 78));
		SegPush (&tn->spines, A, B);
	}
	const double rw = 66, rh = 62;
	for (int i = 0; i < N; ++i)
	{
		const double *A = lower.p[i], *B = lower.p[i + 1];
		const double  a[3] = {A[0], A[1], A[2] + 46}, b[3] = {B[0], B[1], B[2] + 46};
		BRAIDBASE (OTubeF (prims, a, b, A[2], B[2], rw + 6, rh));
		SegPush (&tn->spines, A, B);
		const double *C = upper.p[i], *D = upper.p[i + 1], ua = (double)i / N, ub = (double)(i + 1) / N;
		const bool	  stairs = (ua < u1 && ub > u0) || (ua < u3 && ub > u2);
		// on stairs the tube floor sits below the steps, which are filled in as ice blocks
		const double  c3[3] = {C[0], C[1], C[2] + 46}, d3[3] = {D[0], D[1], D[2] + 46};
		BRAIDBASE (OTubeF (prims, c3, d3, C[2] - (stairs ? 24 : 0), D[2] - (stairs ? 24 : 0), rw, rh));
		if (!stairs)
			SegPush (&tn->spines, C, D);
	}
	// ice stairs, 16 units a step
	for (int st = 0; st < 2; ++st)
	{
		const double uA = st ? u2 : u0, uB = st ? u3 : u1;
		const bool	 up = !st;
		const int	 n = (int)GRound (Hs / 16);
		for (int k = 0; k < n; ++k)
		{
			const double u = uA + (uB - uA) * (k + 0.5) / n, cx = s1[0] + fx * L * u, cy = s1[1] + fy * L * u, o = -OFF (u) * sg;
			const double h = up ? (k + 1) * 16 : (n - k) * 16, z = BASEZ (u) + h;
			gprim_t		*q = Box (prims, 2, cx + lx * o, cy + ly * o, z - 90, (uB - uA) * L / n / 2 + 1, rw * 0.92, 90, GAtan2 (fy, fx), 0, 0);
			q->mat = M_FILL, q->r = 2;
		}
	}
	// slots in the rib: look down from the upper strand into the lower; the low sill makes them one-way drops
	static const double slot_u[2] = {0.3, 0.7};
	for (int s = 0; s < 2; ++s)
	{
		if (Rf (R) < 0.25)
			continue;
		const int	  i = (int)GRound (slot_u[s] * N);
		const double *U = upper.p[i], *Lw = lower.p[i], mx = (U[0] + Lw[0]) / 2, my = (U[1] + Lw[1]) / 2;
		const double  a[3] = {U[0], U[1], U[2] + 40}, b[3] = {Lw[0], Lw[1], U[2] + 40}, a2[3] = {mx, my, U[2] + 40}, b2[3] = {Lw[0], Lw[1], Lw[2] + 70};
		Noisy (OTube (prims, a, b, 44, 40), 4 * rough, 0, 18, 1.4, 0.8);
		Noisy (OTube (prims, a2, b2, 40, 52), 4 * rough, 0, 20, 1.4, 0.8);
	}
	// ambush closets off the outer walls
	static const struct
	{
		int	   upper;
		double u, sgn;
	} closets[3] = {{0, 0.25, 1}, {1, 0.75, 1}, {0, 0.6, -1}};
	for (int s = 0; s < 3; ++s)
	{
		if (Rf (R) < 0.3)
			continue;
		const gpts_t *pts = closets[s].upper ? &upper : &lower;
		const int	  i = (int)GRound (closets[s].u * N), j = i + 1 < pts->n ? i + 1 : pts->n - 1;
		const double *p = pts->p[i], *q2 = pts->p[j], sgn = closets[s].sgn * sg;
		const double  dx = q2[0] - p[0], dy = q2[1] - p[1], l = Hyp2 (dx, dy) ? Hyp2 (dx, dy) : 1;
		const double  q[3] = {p[0] - dy / l * sgn * (rw + 50), p[1] + dx / l * sgn * (rw + 50), p[2]};
		if (InOtherRoom (m, e->a, e->b, q[0], q[1], 80) || NearTaken (taken, q[0], q[1], 120))
			continue;
		const double ar = Rr (R, 60, 80);
		gprim_t		*cq = Ell (prims, 0, q[0], q[1], q[2] + 40, ar, ar * 0.8, 100, GAtan2 (q[1] - p[1], q[0] - p[0]));
		BRAIDBASE (cq);
		cq->k = 36, cq->has_floor = true, cq->floor = q[2], cq->has_ceil = true, cq->ceil = q[2] + 112;
		PtsPush (&tn->ambush, q[0], q[1], q[2]);
	}
#undef BASEZ
#undef OFF
#undef UPZ
#undef BRAIDBASE
	SegsToSpines (&tn->spines, prims, 0);
	TakenPush (taken, &lower);
	TakenPush (taken, &upper);
	PtsPush (&tn->path, c->s0[0], c->s0[1], za);
	for (int i = 0; i < lower.n; ++i)
		PtsPush (&tn->path, lower.p[i][0], lower.p[i][1], lower.p[i][2]);
	PtsPush (&tn->path, c->t0[0], c->t0[1], zb);
	tn->upper = upper;
	PtsFree (&lower);
	return true;
}

static void TunnelPrims (gmission_t *m, int ei, const gparams_t *P, grng_t *R, gtaken_t *taken, gprims_t *prims, gtunnel_t *tn)
{
	const gedge_t	*e = &m->edges[ei];
	const gnode_t	*a = &m->nodes[e->a], *b = &m->nodes[e->b];
	const gportal_t *pa = EdgePortal (a, ei), *pb = EdgePortal (b, ei);
	const double	 r = e->kind == E_MAIN ? 84 : e->kind == E_LOOP ? 76 : 68, rough = P->rough;
	const bool		 shape = P->shape;
	const double	 s0[2] = {pa->pos[0] + pa->dir[0] * 40, pa->pos[1] + pa->dir[1] * 40}, t0[2] = {pb->pos[0] + pb->dir[0] * 40, pb->pos[1] + pb->dir[1] * 40};
	const double	 za = pa->pos[2], zb = pb->pos[2];
	double			 D = Hyp2 (t0[0] - s0[0], t0[1] - s0[1]);
	if (D == 0)
		D = 1;
	const double fx = (t0[0] - s0[0]) / D, fy = (t0[1] - s0[1]) / D, lx = -fy, ly = fx;
	const double stub = Mind (90, D * 0.15);
	memset (tn, 0, sizeof (*tn));

	// braid: a long main tunnel becomes two intertwined strands, a hall/hallway hybrid
	if (shape && e->kind == E_MAIN && P->braids && D > 780 && m->braids < 2 && Rf (R) < 0.6)
	{
		const gbraidctx_t bc = {pa, pb, {s0[0], s0[1]}, {t0[0], t0[1]}, za, zb, r, rough, stub};
		if (BraidPrims (m, e, P, R, taken, &bc, prims, tn))
		{
			m->braids++;
			return;
		}
	}

	// plan: stubs straight out of each portal, then a zigzag
	const double s1[2] = {s0[0] - pa->dir[0] * stub, s0[1] - pa->dir[1] * stub}, t1[2] = {t0[0] - pb->dir[0] * stub, t0[1] - pb->dir[1] * stub};
	double		 plan[8][2] = {{s0[0], s0[1]}, {s1[0], s1[1]}};
	int			 np = 2, bends[4], nbends = 0;
	const int	 nbend = !shape ? 0 : e->kind == E_POCKET ? Ri (R, 0, 1) : D < 520 ? Ri (R, 0, 1) : D < 950 ? Ri (R, 1, 2) : Ri (R, 2, 3);
	if (nbend)
	{
		double sign = Rsign (R);
		for (int i = 0; i < nbend; ++i)
		{
			const double f = (i + 1.0) / (nbend + 1) + Rr (R, -0.08, 0.08);
			const double bx = s1[0] + (t1[0] - s1[0]) * f, by = s1[1] + (t1[1] - s1[1]) * f;
			const double mags[3] = {Rr (R, 140, 300), 110, 70};
			bool		 ok = false;
			for (int mi = 0; mi < 3 && !ok; ++mi)
				for (int si = 0; si < 2 && !ok; ++si)
				{
					const double sg = si ? -sign : sign, off = Mind (mags[mi], D * 0.3) * sg, x = bx + lx * off, y = by + ly * off;
					if (!InOtherRoom (m, e->a, e->b, x, y, 160) && !NearTaken (taken, x, y, 200))
					{
						plan[np][0] = x, plan[np][1] = y;
						bends[nbends++] = np++;
						sign = -sg, ok = true;
					}
				}
		}
	}
	plan[np][0] = t1[0], plan[np][1] = t1[1], np++;
	plan[np][0] = t0[0], plan[np][1] = t0[1], np++;
	double cum[8] = {0};
	for (int i = 1; i < np; ++i)
		cum[i] = cum[i - 1] + Hyp2 (plan[i][0] - plan[i - 1][0], plan[i][1] - plan[i - 1][1]);
	const double tot = cum[np - 1];

	// floor profile: knots (d, z)
	const double dz = zb - za, lo = 70, hi = tot - 70, avail = hi - lo, need = fabs (dz) / TAN26;
	double		 knots[16][2];
	int			 nk = 0;
#define KNOT(d, z) (knots[nk][0] = (d), knots[nk][1] = (z), nk++)
	if (!shape || avail <= need + 40)
	{
		KNOT (0, za);
		KNOT (lo, za);
		KNOT (hi, zb);
		KNOT (tot, zb);
	}
	else
	{
		const int	 nr = fabs (dz) > 120 && avail > need + 260 ? 2 : 1; // split the climb in two with a landing
		const double part = nr == 2 ? 0.5 : 1, flat = avail - need;
		double		 gaps[3], gs = 0;
		for (int i = 0; i <= nr; ++i)
			gaps[i] = Rr (R, 0.4, 1), gs += gaps[i];
		KNOT (0, za);
		KNOT (lo, za);
		double d = lo, z = za;
		for (int i = 0; i < nr; ++i)
		{
			d += flat * gaps[i] / gs;
			KNOT (d, z);
			d += need * part, z += dz * part;
			KNOT (d, z);
		}
		KNOT (tot, zb);
		// vertical dogleg on a long level-ish run: a hump (rarely a dip) in the longest flat
		if (fabs (dz) < 60 && avail > 520 && Rf (R) < 0.7)
		{
			int	   bi = 1;
			double bl = 0;
			for (int i = 1; i + 1 < nk; ++i)
			{
				const double l = knots[i + 1][0] - knots[i][0];
				if (fabs (knots[i + 1][1] - knots[i][1]) < 1 && l > bl)
					bl = l, bi = i;
			}
			const double hh = (Rf (R) < 0.75 ? 1 : -1) * Rr (R, 64, 104), rr = fabs (hh) / TAN26, top = Rr (R, 40, 120);
			if (bl > 2 * rr + top + 80)
			{
				const double c = knots[bi][0] + bl / 2, kz = knots[bi][1];
				const double ins[4][2] = {{c - top / 2 - rr, kz}, {c - top / 2, kz + hh}, {c + top / 2, kz + hh}, {c + top / 2 + rr, kz}};
				memmove (knots[bi + 5], knots[bi + 1], (size_t)(nk - bi - 1) * sizeof (knots[0]));
				memcpy (knots[bi + 1], ins, sizeof (ins));
				nk += 4;
			}
		}
	}
#undef KNOT

	// sample into segments: break at plan corners and floor knots, at most 170 long
	double ds[32], ds2[128];
	int	   nds = 0, nds2 = 0;
	for (int i = 0; i < np; ++i)
		if (cum[i] >= 0 && cum[i] <= tot)
			ds[nds++] = cum[i];
	for (int i = 0; i < nk; ++i)
		if (knots[i][0] >= 0 && knots[i][0] <= tot)
			ds[nds++] = knots[i][0];
	for (int i = 1; i < nds; ++i) // insertion sort
		for (int j = i; j > 0 && ds[j - 1] > ds[j]; --j)
		{
			const double t = ds[j];
			ds[j] = ds[j - 1], ds[j - 1] = t;
		}
	for (int i = 0; i < nds; ++i)
	{
		if (nds2 && ds[i] - ds2[nds2 - 1] < 10)
			continue;
		if (nds2)
		{
			const double g = ds[i] - ds2[nds2 - 1];
			const int	 k = (int)ceil (g / 170);
			for (int j = 1; j < k && nds2 < 127; ++j)
			{
				const double next = ds2[nds2 - 1] + (ds[i] - ds2[nds2 - 1]) / (k - j + 1);
				ds2[nds2++] = next;
			}
		}
		if (nds2 < 128)
			ds2[nds2++] = ds[i];
	}
	for (int i = 0; i < nds2; ++i)
	{
		const double d = ds2[i];
		int			 k = 1;
		while (k < np - 1 && cum[k] < d)
			++k;
		const double f = Clampd ((d - cum[k - 1]) / Maxd (1e-6, cum[k] - cum[k - 1]), 0, 1);
		double		 z = zb;
		for (int j = 1; j < nk; ++j)
			if (d <= knots[j][0] + 1e-6)
			{
				z = knots[j - 1][1] + (knots[j][1] - knots[j - 1][1]) * Clampd ((d - knots[j - 1][0]) / Maxd (1e-6, knots[j][0] - knots[j - 1][0]), 0, 1);
				break;
			}
		PtsPush (&tn->path, plan[k - 1][0] + (plan[k][0] - plan[k - 1][0]) * f, plan[k - 1][1] + (plan[k][1] - plan[k - 1][1]) * f, z);
	}
	double (*pts)[3] = tn->path.p;
	const int npts = tn->path.n;

	// profile per tunnel
	static const double weights[4][4] = {
		// round, keyhole, canyon, low
		[E_MAIN] = {3, 4, 2, 1.5},
		[E_LOOP] = {3, 1, 1, 3},
		[E_DROP] = {1, 0, 3, 0},
		[E_POCKET] = {2, 0, 0, 1},
	};
	int prof = PR_ROUND;
	if (shape)
	{
		const double *w = weights[e->kind];
		double		  x = Rf (R) * (w[0] + w[1] + w[2] + w[3]);
		for (int i = 0; i < 4; ++i)
			if (w[i] > 0 && (x -= w[i]) <= 0)
			{
				prof = i;
				break;
			}
	}

	// pillared chamber on one long, flat, straight segment of a main or loop tunnel
	int chamber_seg = -1;
	if (shape && (e->kind == E_MAIN || e->kind == E_LOOP) && Rf (R) < 0.55)
	{
		int	   best = -1;
		double bl = 0;
		for (int i = 1; i + 2 < npts; ++i)
		{
			const double l = Hyp2 (pts[i + 1][0] - pts[i][0], pts[i + 1][1] - pts[i][1]);
			if (fabs (pts[i + 1][2] - pts[i][2]) < 2 && l > bl)
				bl = l, best = i;
		}
		if (best > 0 && bl >= 150)
			chamber_seg = best;
	}
	for (int i = 0; i + 1 < npts; ++i)
	{
		const double *A = pts[i], *B = pts[i + 1], run = Hyp2 (B[0] - A[0], B[1] - A[1]);
		if (i == chamber_seg)
		{
			// widen, stand an ice pillar a little off the centreline, and swing the walkway round the other side
			const double ux = (B[0] - A[0]) / run, uy = (B[1] - A[1]) / run, nx = -uy, ny = ux, sd = Rsign (R), ext = 70;
			const double a2[3] = {A[0] - ux * ext, A[1] - uy * ext, A[2] + 0.5 * r}, b2[3] = {B[0] + ux * ext, B[1] + uy * ext, B[2] + 0.5 * r};
			gprim_t		*wq = OTubeF (prims, a2, b2, A[2], B[2], 2.0 * r, 1.25 * r);
			TunnelBase (wq, rough);
			wq->k = 50, wq->facet = 1.0;
			AddSect (prims, A, B, r, prof, rough);
			const double mx = (A[0] + B[0]) / 2, my = (A[1] + B[1]) / 2, z = A[2], pr = Rr (R, 34, 50);
			if (P->decor)
			{
				const double ca[3] = {mx - nx * sd * 40, my - ny * sd * 40, z - 20}, cb[3] = {ca[0], ca[1], z + 2.6 * r};
				Clear (Cone (prims, 1, ca, cb, pr * 1.35, pr), M_CLEARICE, 30, true);
			}
			const double M1[3] = {mx + nx * sd * (pr + 60) - ux * run * 0.25, my + ny * sd * (pr + 60) - uy * run * 0.25, z};
			const double M2[3] = {mx + nx * sd * (pr + 60) + ux * run * 0.25, my + ny * sd * (pr + 60) + uy * run * 0.25, z};
			SegPush (&tn->spines, A, M1);
			SegPush (&tn->spines, M1, M2);
			SegPush (&tn->spines, M2, B);
			continue;
		}
		AddSect (prims, A, B, r, i == 0 || i == npts - 2 ? PR_ROUND : prof, rough);
		SegPush (&tn->spines, A, B);
	}
	// alcoves on the outside of bends
	if (shape && P->nooks)
		for (int k = 0; k < nbends; ++k)
		{
			if (Rf (R) < 0.35)
				continue;
			const int	  bi = bends[k];
			const double *P0 = plan[bi - 1], *P1 = plan[bi], *Q2 = plan[bi + 1];
			const double  u1x = P1[0] - P0[0], u1y = P1[1] - P0[1], u2x = Q2[0] - P1[0], u2y = Q2[1] - P1[1], l1 = Hyp2 (u1x, u1y), l2 = Hyp2 (u2x, u2y);
			const double  ox = u1x / l1 - u2x / l2, oy = u1y / l1 - u2y / l2, ol = Hyp2 (ox, oy) ? Hyp2 (ox, oy) : 1;
			double		  z = zb;
			for (int j = 1; j < nk; ++j)
				if (cum[bi] <= knots[j][0] + 1e-6)
				{
					z = knots[j - 1][1] +
						(knots[j][1] - knots[j - 1][1]) * Clampd ((cum[bi] - knots[j - 1][0]) / Maxd (1e-6, knots[j][0] - knots[j - 1][0]), 0, 1);
					break;
				}
			const double ar = Rr (R, 80, 110), x = P1[0] + ox / ol * (r * 0.9 + ar * 0.4), y = P1[1] + oy / ol * (r * 0.9 + ar * 0.4);
			if (InOtherRoom (m, e->a, e->b, x, y, 120))
				continue;
			const double raised = Rf (R) < 0.3 ? 16 : 0;
			gprim_t		*q = Ell (prims, 0, x, y, z + raised + 30, ar, ar * 0.8, 110, GAtan2 (oy, ox));
			TunnelBase (q, rough);
			q->k = 40, q->amp = 6 * rough, q->has_floor = true, q->floor = z + raised, q->has_ceil = true, q->ceil = z + raised + 110;
		}
	// ice blocks against the walls on wide sections
	if (shape && P->decor)
	{
		double wide = 0;
		for (int i = 0; i < glacier_profiles[prof].n; ++i)
			if (glacier_profiles[prof].s[i].h < 0.9)
				wide = Maxd (wide, glacier_profiles[prof].s[i].rw);
		const double room = wide * r - SPINE_HW - 10;
		for (int i = 1; i + 2 < npts; ++i)
		{
			if (i == chamber_seg || Rf (R) < 0.55 || room < 30)
				continue;
			const double *A = pts[i], *B = pts[i + 1], run = Hyp2 (B[0] - A[0], B[1] - A[1]);
			if (run < 60)
				continue;
			const double ux = (B[0] - A[0]) / run, uy = (B[1] - A[1]) / run, t = Rr (R, 0.3, 0.7), sd = Rsign (R);
			const double hy = Mind (room * 0.5, Rr (R, 18, 30)), off = SPINE_HW + 8 + hy;
			const double x = A[0] + (B[0] - A[0]) * t - uy * sd * off, y = A[1] + (B[1] - A[1]) * t + ux * sd * off;
			const double hx = Rr (R, 30, 50), hz = Rr (R, 22, 34), yaw = GAtan2 (uy, ux) + Rr (R, -0.25, 0.25), pitch = Rr (R, -0.2, 0.2);
			gprim_t		*q = Box (prims, 1, x, y, A[2] + (B[2] - A[2]) * t + 18, hx, hy, hz, yaw, pitch, 0);
			q->mat = M_BLOCK, q->k = 8, q->r = 4, q->decor = true;
		}
	}
	// dead-end spur with a small chamber
	if (shape && P->nooks && (e->kind == E_MAIN || e->kind == E_LOOP) && npts > 4 && Rf (R) < 0.45)
		for (int tries = 0; tries < 6; ++tries)
		{
			const int	  i = Ri (R, 1, npts - 3);
			const double *A = pts[i], *B = pts[i + 1];
			if (i == chamber_seg || fabs (B[2] - A[2]) > 2)
				continue;
			const double run = Hyp2 (B[0] - A[0], B[1] - A[1]), ux = (B[0] - A[0]) / run, uy = (B[1] - A[1]) / run, sd = Rsign (R);
			const double mm[3] = {(A[0] + B[0]) / 2, (A[1] + B[1]) / 2, A[2]};
			const double len = Rr (R, 170, 280), ang = GAtan2 (ux * sd, -uy * sd) + Rr (R, -0.5, 0.5);
			const double end[3] = {mm[0] + GCos (ang) * len, mm[1] + GSin (ang) * len, A[2]};
			const double cr = Rr (R, 100, 130);
			bool		 bad = InOtherRoom (m, e->a, e->b, end[0], end[1], cr + 120) || NearTaken (taken, end[0], end[1], cr + 140);
			for (int j = 0; j < npts && !bad; ++j)
				bad = Hyp2 (pts[j][0] - end[0], pts[j][1] - end[1]) < cr + r + 40;
			if (bad)
				continue;
			const double ta[3] = {mm[0], mm[1], mm[2] + 0.55 * 64}, tb[3] = {end[0], end[1], end[2] + 0.55 * 64};
			TunnelBase (OTubeF (prims, ta, tb, mm[2], end[2], 64, 60), rough);
			const double ey = cr * Rr (R, 0.75, 0.95);
			gprim_t		*q = Ell (prims, 0, end[0], end[1], end[2] + 40, cr, ey, 130, ang);
			TunnelBase (q, rough);
			q->k = 40, q->has_floor = true, q->floor = end[2], q->has_ceil = true, q->ceil = end[2] + 140;
			SegPush (&tn->spines, mm, end);
			break;
		}
	SegsToSpines (&tn->spines, prims, 0);
	TakenPush (taken, &tn->path);
}

/* ---------------- rift gallery ---------------- */

// x^0.7 for x in [0, 1] from square roots only, so every platform rounds it the same way
static double Pow07 (double x)
{
	if (x <= 0)
		return 0;
	// 0.7 = 0.10110011001100... in binary
	static const int bits[] = {1, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1};
	double			 s = x, out = 1;
	for (int i = 0; i < 16; ++i)
	{
		s = sqrt (s);
		if (bits[i])
			out *= s;
	}
	return out;
}

// Rift gallery: a hallway carved outside the rift's far long wall. It climbs from the rift floor at one tip, runs a
// tier up with its centreline wandering in and out of the wall line, so stretches of it are a ledge open to the rift
// and stretches are a sealed corridor with windows, then breaks back into the rift as a drop.
static void RiftGallery (const gnode_t *n, grng_t *R, groom_t *b, double rough, const gtunnel_t *tunnels, int ntunnels, gprims_t *prims)
{
	const double rx = n->R * n->ax, ry = n->R * n->ay, z0 = n->z0, side = b->gallery_side;
	const double rw = 64, rh = 60, climb = 176 / TAN32, lim = rx * 0.82;
	struct
	{
		double gs, zb, dir, ua, v_in, pad;
	} plans[3] = {{-side, z0, 1, -lim, ry * 0.45, 0}, {-side, z0, -1, lim, ry * 0.45, 0}};
	int nplans = 2;
	if (b->ledge.has)
	{
		const gledge_t *lg = &b->ledge;
		const double	dir = lg->ramp_hi ? 1 : -1;
		plans[2].gs = side, plans[2].zb = lg->top, plans[2].dir = dir, plans[2].ua = dir > 0 ? lg->lu0 : lg->lu1;
		plans[2].v_in = fabs (lg->v_in + lg->v_out) / 2, plans[2].pad = 50;
		nplans = 3;
	}
	// tunnel segments outside this room: the gallery must pass over or around them
	struct
	{
		const double *A, *B;
		double		  lo, hi;
	}  *segs = NULL;
	int nsegs = 0, capsegs = 0;
	for (int t = 0; t < ntunnels; ++t)
		for (int s = 0; s < 2; ++s)
		{
			const gpts_t *l = s ? &tunnels[t].upper : &tunnels[t].path;
			for (int i = 0; i + 1 < l->n; ++i)
			{
				const double *A = l->p[i], *B = l->p[i + 1];
				double		  ua, va, ub, vb;
				ToLocal (n, A[0], A[1], &ua, &va);
				ToLocal (n, B[0], B[1], &ub, &vb);
				if (Sq (ua / rx) + Sq (va / ry) < 1.05 && Sq (ub / rx) + Sq (vb / ry) < 1.05)
					continue;
				if (nsegs == capsegs)
				{
					capsegs = capsegs ? capsegs * 2 : 64;
					segs = realloc (segs, (size_t)capsegs * sizeof (*segs));
				}
				segs[nsegs].A = A, segs[nsegs].B = B, segs[nsegs].lo = Mind (A[2], B[2]), segs[nsegs].hi = Maxd (A[2], B[2]);
				nsegs++;
			}
		}
	double (*best)[4] = NULL, (*cur)[4] = NULL;
	int	   best_cost = -1, bestN = 0;
	double best_gs = 0, best_zg = 0;
	for (int tr = 0; tr < 12 && best_cost != 0; ++tr)
	{
		const int	 pi = tr % nplans;
		const double gs = plans[pi].gs, zb = plans[pi].zb, dir = plans[pi].dir, ua = plans[pi].ua, v_in = plans[pi].v_in, pad = plans[pi].pad;
		const double ub = dir * lim, span = (ub - ua) * dir, zg = zb + 176;
		if (span < climb + 300)
			continue;
		const double cc = Rr (R, 58, 80), A = Rr (R, 40, 60), kk = G_TAU / Rr (R, 360, 520), ph = Rf (R) * 6.28;
		const int	 N = (int)Maxd (12, ceil (span / 48));
		int			 cost = 0;
		cur = malloc ((size_t)(N + 1) * sizeof (*cur));
		for (int i = 0; i <= N; ++i)
		{
			const double d = (double)i / N * span, u = ua + dir * d;
			const double e = Pow07 (Mind (Clampd (d / 80, 0, 1), Clampd ((span - d) / 160, 0, 1))); // 0 inside the rift at both ends
			const double wall = ry * sqrt (Maxd (0, 1 - Sq (u / rx)));
			const double v_out = wall + pad + cc + A * GSin (kk * d + ph), v = gs * (v_in * (1 - e) + v_out * e);
			const double z = d < 70 ? zb : d < 70 + climb ? zb + 176 * ((d - 70) / climb) : zg;
			double		 w[2];
			ToWorld (n, u, v, w);
			cur[i][0] = w[0], cur[i][1] = w[1], cur[i][2] = z, cur[i][3] = v_out - wall - pad;
			if (e > 0.5)
				for (int s = 0; s < nsegs; ++s)
				{
					if (SegDist2D (w[0], w[1], segs[s].A[0], segs[s].A[1], segs[s].B[0], segs[s].B[1]) > 150)
						continue;
					if (segs[s].hi + 118 < z || segs[s].lo > z + 140)
						continue;
					if (fabs (segs[s].lo - z) < 20 && fabs (segs[s].hi - z) < 20)
						continue; // a level junction
					cost++;
					break;
				}
		}
		if (best_cost < 0 || cost < best_cost)
		{
			free (best);
			best = cur, best_cost = cost, bestN = N, best_gs = gs, best_zg = zg;
		}
		else
			free (cur);
	}
	free (segs);
	if (best_cost != 0)
	{
		free (best);
		return;
	}
	const int	 N = bestN;
	const double gs = best_gs, zg = best_zg;
	for (int i = 0; i < N; ++i)
	{
		const double *a = best[i], *c = best[i + 1];
		const double  ta[3] = {a[0], a[1], a[2] + 44}, tb[3] = {c[0], c[1], c[2] + 44};
		Noisy (OTubeF (prims, ta, tb, a[2], c[2], rw, rh), 6 * rough, 3 * rough, 26, 1.5, 0.8);
	}
	for (int i = 0; i + 1 < N; ++i)
		Spine (prims, best[i], best[i + 1]);
	// windows where the wall between gallery and rift is thin but intact
	int	   nw = 0;
	double lastw[2] = {0, 0};
	for (int i = 2; i < N - 1 && nw < 4; ++i)
	{
		const double *p = best[i], gap = p[3] - rw;
		if (p[2] < zg - 1 || gap < 12 || gap > 90)
			continue;
		if (nw && Hyp2 (p[0] - lastw[0], p[1] - lastw[1]) < 150)
			continue;
		double pu, pv, q[2];
		ToLocal (n, p[0], p[1], &pu, &pv);
		ToWorld (n, pu, pv - gs * (gap + rw + 40), q);
		const double ta[3] = {p[0], p[1], zg + 52}, tb[3] = {q[0], q[1], zg + 52};
		Noisy (OTube (prims, ta, tb, 40, 24), 3 * rough, 0, 16, 1.4, 0.8);
		lastw[0] = p[0], lastw[1] = p[1], nw++;
	}
	const double *mid = best[(int)floor (N * 0.65)];
	Spot (b, mid[0], mid[1], zg);
	free (best);
}

/* ---------------- windows into the hub ---------------- */

// Short horizontal openings from nearby rooms and tunnels through the ice wall, with the sill above step height so they
// are for looking (and shooting), not walking. Places on the route keep catching sight of the atrium and the icefall.
static bool WinTunnelClear (const gtunnel_t *tunnels, int ntunnels, const double *A, const double *B, double z, int skip)
{
	for (int t = 0; t < ntunnels; ++t)
	{
		if (t == skip)
			continue;
		const gpts_t *l = &tunnels[t].path;
		for (int i = 0; i + 1 < l->n; ++i)
		{
			if (Mind (l->p[i][2], l->p[i + 1][2]) > z + 150 || Maxd (l->p[i][2], l->p[i + 1][2]) < z - 170)
				continue;
			if (SegSegDist2D (A, B, l->p[i], l->p[i + 1]) < 120)
				return false;
		}
	}
	return true;
}
static bool WinRoomClear (const gmission_t *m, const double *A, const double *B, double z, int ex0, int ex1)
{
	for (int i = 0; i < m->nnodes; ++i)
	{
		const gnode_t *n = &m->nodes[i];
		if (i == ex0 || i == ex1 || z > n->z0 + n->H + 40 || z < n->z0 - 140)
			continue;
		if (SegDist2D (n->x, n->y, A[0], A[1], B[0], B[1]) <= n->reff + 50)
			return false;
	}
	return true;
}
static bool WinPortalClear (const gnode_t *n, double x, double y, double z, double r)
{
	for (int k = 0; k < n->nportals; ++k)
		if (fabs (n->portals[k].pos[2] - z) <= 130 && Hyp2 (n->portals[k].pos[0] - x, n->portals[k].pos[1] - y) <= r)
			return false;
	return true;
}

typedef struct
{
	double gap, A[2], B[2], z;
} gwincand_t;

static void WindowPrims (const gmission_t *m, const gtunnel_t *tunnels, const gparams_t *P, grng_t *R, gprims_t *prims)
{
	int hi = -1;
	for (int i = 0; i < m->nnodes && hi < 0; ++i)
		if (m->nodes[i].role == R_HUB)
			hi = i;
	if (hi < 0 || !P->windows)
		return;
	const gnode_t *hub = &m->nodes[hi];
	const double   zlo = hub->z0 + 30, zhi = hub->z0 + hub->H - 130;
	gwincand_t	   cands[GMAX_NODES + GMAX_EDGES];
	int			   nc = 0;
	for (int ni = 0; ni < m->nnodes; ++ni)
	{
		const gnode_t *n = &m->nodes[ni];
		if (ni == hi || n->role == R_POCKET)
			continue;
		const double dx = hub->x - n->x, dy = hub->y - n->y, d = Hyp2 (dx, dy), ux = dx / d, uy = dy / d, lx = -uy, ly = ux;
		const double rn = RadiusAt (n, GAtan2 (uy, ux)), gap = d - rn - hub->R;
		if (gap > 640 || gap < 40)
			continue;
		const double z = n->z0 + Rr (R, 76, 92);
		if (z < zlo || z > zhi)
			continue;
		// try parallel offsets so the window misses the tunnel that joins the two rooms
		static const double fs[7] = {0, 0.25, -0.25, 0.45, -0.45, 0.65, -0.65};
		for (int fi = 0; fi < 7; ++fi)
		{
			const double off = fs[fi] * Mind (rn, hub->R), ax = n->x + lx * off, ay = n->y + ly * off;
			const double ra = sqrt (Maxd (0, rn * rn - off * off)), rh2 = sqrt (Maxd (0, hub->R * hub->R - off * off));
			const double A[2] = {ax + ux * (ra - 70), ay + uy * (ra - 70)}, B[2] = {hub->x + lx * off - ux * (rh2 - 50), hub->y + ly * off - uy * (rh2 - 50)};
			if (!WinPortalClear (n, A[0], A[1], n->z0, 150) || !WinPortalClear (hub, B[0] - ux * 50, B[1] - uy * 50, z - 60, 120))
				continue;
			if (!WinRoomClear (m, A, B, z, ni, hi) || !WinTunnelClear (tunnels, m->nedges, A, B, z, -1))
				continue;
			cands[nc].gap = gap + fabs (fs[fi]) * 120, cands[nc].z = z;
			memcpy (cands[nc].A, A, sizeof (A));
			memcpy (cands[nc].B, B, sizeof (B));
			nc++;
			break;
		}
	}
	for (int ti = 0; ti < m->nedges; ++ti) // a tunnel running past the hub
	{
		const gedge_t *e = &m->edges[ti];
		if (e->a == hi || e->b == hi || e->kind == E_POCKET)
			continue;
		const gpts_t *l = &tunnels[ti].path;
		bool		  have = false;
		for (int i = 2; i + 2 < l->n; ++i)
		{
			const double *p = l->p[i], dx = hub->x - p[0], dy = hub->y - p[1], d = Hyp2 (dx, dy), gap = d - hub->R;
			const double  z = p[2] + Rr (R, 72, 84);
			if (gap < 110 || gap > 360 || z < zlo || z > zhi)
				continue;
			const double ux = dx / d, uy = dy / d, A[2] = {p[0] + ux * 40, p[1] + uy * 40}, B[2] = {hub->x - ux * (hub->R - 50), hub->y - uy * (hub->R - 50)};
			if (!WinRoomClear (m, A, B, z, hi, hi) || !WinTunnelClear (tunnels, m->nedges, A, B, z, ti) ||
				!WinPortalClear (hub, B[0] - ux * 50, B[1] - uy * 50, z - 60, 150))
				continue;
			if (!have || gap < cands[nc].gap)
			{
				have = true;
				cands[nc].gap = gap, cands[nc].z = z;
				memcpy (cands[nc].A, A, sizeof (A));
				memcpy (cands[nc].B, B, sizeof (B));
			}
		}
		if (have)
			nc++;
	}
	for (int i = 1; i < nc; ++i) // stable sort by gap
		for (int j = i; j > 0 && cands[j - 1].gap > cands[j].gap; --j)
		{
			const gwincand_t t = cands[j];
			cands[j] = cands[j - 1], cands[j - 1] = t;
		}
	double to[3][3];
	int	   nw = 0;
	for (int i = 0; i < nc && nw < 3; ++i)
	{
		bool close = false;
		for (int k = 0; k < nw; ++k)
			close |= Hyp2 (to[k][0] - cands[i].B[0], to[k][1] - cands[i].B[1]) < 260 && fabs (to[k][2] - cands[i].z) < 120;
		if (close)
			continue;
		const double rw = Rr (R, 56, 80), rh = Rr (R, 40, 52);
		const double a[3] = {cands[i].A[0], cands[i].A[1], cands[i].z + rh}, b[3] = {cands[i].B[0], cands[i].B[1], cands[i].z + rh};
		gprim_t		*q = OTube (prims, a, b, rw, rh);
		q->k = 20, q->scal = 1.2, q->facet = 0.8;
		to[nw][0] = cands[i].B[0], to[nw][1] = cands[i].B[1], to[nw][2] = cands[i].z, nw++;
	}
}

/* ---------------- field ---------------- */

#define GCELL 16.0
#define GBS	  8 // block edge, samples

typedef struct
{
	double	 ox, oy, oz;
	int		 nx, ny, nz, bx, by, bz;
	float	*f;
	uint8_t *mat;
} ggrid_t;

typedef struct // prim indices per block, compressed rows
{
	int *start, *idx;
} gblocks_t;

static void BlockLists (const ggrid_t *G, const gprims_t *prims, double warp_amp, gblocks_t *out)
{
	const int nb = G->bx * G->by * G->bz;
	out->start = (int *)calloc ((size_t)nb + 1, sizeof (int));
	for (int pass = 0; pass < 2; ++pass)
	{
		int *fill = NULL;
		if (pass)
		{
			for (int i = 0; i < nb; ++i)
				out->start[i + 1] += out->start[i];
			out->idx = (int *)malloc ((size_t)Maxd (1, out->start[nb]) * sizeof (int));
			fill = (int *)malloc ((size_t)nb * sizeof (int));
			memcpy (fill, out->start, (size_t)nb * sizeof (int));
		}
		for (int qi = 0; qi < prims->n; ++qi)
		{
			const gprim_t *q = &prims->v[qi];
			const double   m = q->k + (q->noisy ? q->amp + q->famp + warp_amp : 0) + 2 * GCELL + 24;
			const double   span = GCELL * GBS;
			const int	   i0 = (int)Maxd (0, floor ((q->bb[0] - m - G->ox) / span)), i1 = (int)Mind (G->bx - 1, floor ((q->bb[3] + m - G->ox) / span));
			const int	   j0 = (int)Maxd (0, floor ((q->bb[1] - m - G->oy) / span)), j1 = (int)Mind (G->by - 1, floor ((q->bb[4] + m - G->oy) / span));
			const int	   k0 = (int)Maxd (0, floor ((q->bb[2] - m - G->oz) / span)), k1 = (int)Mind (G->bz - 1, floor ((q->bb[5] + m - G->oz) / span));
			for (int k = k0; k <= k1; ++k)
				for (int j = j0; j <= j1; ++j)
					for (int i = i0; i <= i1; ++i)
					{
						const int id = i + G->bx * (j + G->by * k);
						if (pass)
							out->idx[fill[id]++] = qi;
						else
							out->start[id + 1]++;
					}
		}
		free (fill);
	}
}
static void BlocksFree (gblocks_t *b)
{
	free (b->start);
	free (b->idx);
	memset (b, 0, sizeof (*b));
}

typedef struct // fracture planes by Voronoi cell id
{
	uint32_t *keys;
	double (*planes)[7];
	uint8_t *used;
	int		 cap, n;
} gplanes_t;

static double *PlaneSlot (gplanes_t *h, uint32_t key, bool *fresh)
{
	if ((h->n + 1) * 2 > h->cap)
	{
		gplanes_t g = {0};
		g.cap = h->cap ? h->cap * 2 : 4096;
		g.keys = (uint32_t *)calloc ((size_t)g.cap, sizeof (uint32_t));
		g.planes = (double (*)[7])malloc ((size_t)g.cap * sizeof (*g.planes));
		g.used = (uint8_t *)calloc ((size_t)g.cap, 1);
		for (int i = 0; i < h->cap; ++i)
			if (h->used[i])
			{
				uint32_t s = (h->keys[i] * 2654435761u) & (uint32_t)(g.cap - 1);
				while (g.used[s])
					s = (s + 1) & (uint32_t)(g.cap - 1);
				g.used[s] = 1, g.keys[s] = h->keys[i];
				memcpy (g.planes[s], h->planes[i], sizeof (g.planes[s]));
			}
		g.n = h->n;
		free (h->keys);
		free (h->planes);
		free (h->used);
		*h = g;
	}
	uint32_t s = (key * 2654435761u) & (uint32_t)(h->cap - 1);
	while (h->used[s] && h->keys[s] != key)
		s = (s + 1) & (uint32_t)(h->cap - 1);
	*fresh = !h->used[s];
	if (*fresh)
		h->used[s] = 1, h->keys[s] = key, h->n++;
	return h->planes[s];
}

static double GridAt (const ggrid_t *G, const float *v0, double x, double y, double z) // trilinear
{
	const double gx = (x - G->ox) / GCELL, gy = (y - G->oy) / GCELL, gz = (z - G->oz) / GCELL;
	const int	 i = (int)floor (gx), j = (int)floor (gy), k = (int)floor (gz);
	if (i < 0 || j < 0 || k < 0 || i >= G->nx - 1 || j >= G->ny - 1 || k >= G->nz - 1)
		return -FAR;
	const double fx = gx - i, fy = gy - j, fz = gz - k;
	const size_t sx = 1, sy = (size_t)G->nx, sz = (size_t)G->nx * G->ny, b = i + sy * (j + (size_t)G->ny * k);
	const double c00 = v0[b] + (v0[b + sx] - v0[b]) * fx, c10 = v0[b + sy] + (v0[b + sy + sx] - v0[b + sy]) * fx;
	const double c01 = v0[b + sz] + (v0[b + sz + sx] - v0[b + sz]) * fx, c11 = v0[b + sz + sy] + (v0[b + sz + sy + sx] - v0[b + sz + sy]) * fx;
	const double c0 = c00 + (c10 - c00) * fy, c1 = c01 + (c11 - c01) * fy;
	return c0 + (c1 - c0) * fz;
}

// Field in three passes.
// A: stage-0 air (smooth union of noisy cavities, floor cuts, flat ceilings). Records which samples sit under a floor.
// B: fracture facets: each anisotropic Voronoi cell replaces the surface by a jittered tangent plane, with the change
//    clamped, so walls break into flat panels with sharp creases that dual contouring keeps.
// C: meltwater scallops on walls and ceilings (Voronoi F1 dimples, cusped ridges), then stages 1-4 on top.
static void EvalField (ggrid_t *G, const gprims_t *prims, const gparams_t *P, const gnoise_t *g)
{
	const bool	 noise = P->rough > 0;
	const double warp_amp = noise ? 30 * P->warp : 0;
	const bool	 facet_on = noise && P->facet > 0, scal_on = noise && P->scallop > 0;
	double		 max_amp = 0;
	for (int i = 0; i < prims->n; ++i)
		if (prims->v[i].noisy)
			max_amp = Maxd (max_amp, prims->v[i].amp + prims->v[i].famp);
	gblocks_t L;
	BlockLists (G, prims, warp_amp, &L);
	const double margin = max_amp + warp_amp + 64;
	const size_t N = (size_t)G->nx * G->ny * G->nz;
	uint8_t		*floor_bit = (uint8_t *)calloc (N, 1), *facw = (uint8_t *)calloc (N, 1), *scw = (uint8_t *)calloc (N, 1);

	// pass A
	for (int BK = 0; BK < G->bz; ++BK)
		for (int BJ = 0; BJ < G->by; ++BJ)
			for (int BI = 0; BI < G->bx; ++BI)
			{
				const int  bid = BI + G->bx * (BJ + G->by * BK);
				const int *lst = L.idx + L.start[bid], nl = L.start[bid + 1] - L.start[bid];
				for (int k = BK * GBS; k < G->nz && k < BK * GBS + GBS; ++k)
					for (int j = BJ * GBS; j < G->ny && j < BJ * GBS + GBS; ++j)
						for (int i = BI * GBS; i < G->nx && i < BI * GBS + GBS; ++i)
						{
							const size_t idx = i + (size_t)G->nx * (j + (size_t)G->ny * k);
							double		 v = -FAR;
							int			 m = M_ICE;
							const double p[3] = {G->ox + i * GCELL, G->oy + j * GCELL, G->oz + k * GCELL};
							double		 dmin = 1e9;
							for (int a = 0; a < nl; ++a)
							{
								const gprim_t *q = &prims->v[lst[a]];
								if (q->stage != 0)
									continue;
								double d = PrimSd (g, p, q);
								if (q->has_ceil)
									d = Maxd (d, p[2] - q->ceil);
								if (q->has_floor)
									d = Maxd (d, q->floor - p[2]);
								if (q->has_fab)
									d = Maxd (d, TubeFloor (p, q) - p[2]);
								if (d < dmin)
									dmin = d;
							}
							if (dmin < 1e8)
							{
								if (fabs (dmin) > margin)
									v = Clampd (-dmin, -FAR, FAR);
								else
								{
									double n1 = 0, w[3] = {0, 0, 0};
									if (noise)
									{
										n1 = Fbm (g, p[0], p[1], p[2]);
										if (warp_amp > 0)
										{
											const double s = 1.0 / 420;
											w[0] = VNoise (g, p[0] * s + 5.2, p[1] * s, p[2] * s) * warp_amp;
											w[1] = VNoise (g, p[0] * s, p[1] * s + 9.1, p[2] * s) * warp_amp;
											w[2] = VNoise (g, p[0] * s, p[1] * s, p[2] * s + 2.7) * warp_amp * 0.35;
										}
									}
									const double pw[3] = {p[0] + w[0], p[1] + w[1], p[2] + w[2]};
									// mostly dips: basins, no humps across walkways
									const double nf =
										noise ? Mind (0.2, VNoise (g, p[0] / 150, p[1] / 150, 3.3) * 0.8 + VNoise (g, p[0] / 56, p[1] / 56, 7.1) * 0.35 - 0.15)
											  : 0;
									double		   best = -1e9;
									const gprim_t *bq = NULL;
									bool		   bfloor = false;
									for (int a = 0; a < nl; ++a)
									{
										const gprim_t *q = &prims->v[lst[a]];
										if (q->stage != 0)
											continue;
										double dw = PrimSd (g, q->noisy ? pw : p, q) + (q->noisy ? q->amp * n1 : 0);
										if (q->has_ceil)
											dw = SMax (dw, p[2] - q->ceil - (q->noisy ? q->amp * 0.4 * n1 : 0), 56);
										double df = -1e9;
										if (q->has_floor)
											df = q->floor + q->famp * nf - p[2];
										if (q->has_fab)
											df = Maxd (df, TubeFloor (p, q) + q->famp * nf - p[2]);
										const double d = Maxd (dw, df);
										if (-d > best)
											best = -d, bq = q, bfloor = df > dw;
										v = SMax (v, -d, q->k);
									}
									if (bq)
									{
										if (bfloor)
										{
											floor_bit[idx] = 1;
											if (v < 0 && v > -56)
												m = M_GRAVEL;
										}
										facw[idx] = (uint8_t)GRound (Clampd (bq->facet, 0, 2) * 127);
										scw[idx] = (uint8_t)GRound (Clampd (bq->scal, 0, 2) * 127);
									}
								}
							}
							G->f[idx] = (float)Clampd (v, -FAR, FAR);
							G->mat[idx] = (uint8_t)m;
						}
			}

	// pass B: fracture facets
	if (facet_on)
	{
		float		*v0 = (float *)malloc (N * sizeof (float));
		const size_t sx = 1, sy = (size_t)G->nx, sz = (size_t)G->nx * G->ny;
		const double A0 = 15 * P->facet;
		gplanes_t	 planes = {0};
		memcpy (v0, G->f, N * sizeof (float));
		for (int k = 1; k < G->nz - 1; ++k)
			for (int j = 1; j < G->ny - 1; ++j)
				for (int i = 1; i < G->nx - 1; ++i)
				{
					const size_t idx = i + sy * (j + (size_t)G->ny * k);
					const double v = v0[idx];
					if (v > 30 || v < -30 || !facw[idx] || floor_bit[idx])
						continue;
					const double gx = v0[idx + sx] - v0[idx - sx], gy = v0[idx + sy] - v0[idx - sy], gz = v0[idx + sz] - v0[idx - sz];
					const double gl = Hyp3 (gx, gy, gz) ? Hyp3 (gx, gy, gz) : 1, up = gz / gl;
					double		 w = facw[idx] / 127.0;
					const bool	 lo = up > 0.25; // near floors facets may only add ice, never cut trenches
					if (up > 0.25)
						w *= Clampd ((0.8 - up) / 0.55, 0, 1);
					if (w <= 0.01)
						continue;
					const double x = G->ox + i * GCELL, y = G->oy + j * GCELL, z = G->oz + k * GCELL;
					gvor_t		 vr;
					Voronoi (g, x, y, z, 132, 132, 84, 911, &vr);
					bool	fresh;
					double *pl = PlaneSlot (&planes, vr.id, &fresh);
					if (fresh)
					{
						const double   s0 = vr.sx, s1 = vr.sy, s2 = vr.sz, h = 10;
						double		   nX = GridAt (G, v0, s0 + h, s1, s2) - GridAt (G, v0, s0 - h, s1, s2);
						double		   nY = GridAt (G, v0, s0, s1 + h, s2) - GridAt (G, v0, s0, s1 - h, s2);
						double		   nZ = GridAt (G, v0, s0, s1, s2 + h) - GridAt (G, v0, s0, s1, s2 - h);
						const uint32_t hh = vr.id;
						const double   jx = ((hh & 255) / 255.0 - 0.5) * 0.7, jy = (((hh >> 8) & 255) / 255.0 - 0.5) * 0.7,
									 jz = (((hh >> 16) & 255) / 255.0 - 0.5) * 0.5;
						double nl = Hyp3 (nX, nY, nZ) ? Hyp3 (nX, nY, nZ) : 1;
						nX = nX / nl + jx, nY = nY / nl + jy, nZ = nZ / nl + jz;
						nl = Hyp3 (nX, nY, nZ) ? Hyp3 (nX, nY, nZ) : 1;
						const double plane[7] = {s0, s1, s2, nX / nl, nY / nl, nZ / nl, GridAt (G, v0, s0, s1, s2) + ((hh >> 24) / 255.0 - 0.5) * 10};
						memcpy (pl, plane, sizeof (plane));
					}
					const double pv = pl[6] + (x - pl[0]) * pl[3] + (y - pl[1]) * pl[4] + (z - pl[2]) * pl[5];
					const double A = A0 * w;
					G->f[idx] = (float)(v + Clampd (pv - v, -A, lo ? 0 : A));
				}
		free (v0);
		free (planes.keys);
		free (planes.planes);
		free (planes.used);
	}

	// pass C: scallops, then stages 1-4
	const double sc_a = 9 * P->scallop;
	for (int BK = 0; BK < G->bz; ++BK)
		for (int BJ = 0; BJ < G->by; ++BJ)
			for (int BI = 0; BI < G->bx; ++BI)
			{
				const int  bid = BI + G->bx * (BJ + G->by * BK);
				const int *lst = L.idx + L.start[bid], nl = L.start[bid + 1] - L.start[bid];
				if (!nl)
					continue;
				for (int k = BK * GBS; k < G->nz && k < BK * GBS + GBS; ++k)
					for (int j = BJ * GBS; j < G->ny && j < BJ * GBS + GBS; ++j)
						for (int i = BI * GBS; i < G->nx && i < BI * GBS + GBS; ++i)
						{
							const size_t idx = i + (size_t)G->nx * (j + (size_t)G->ny * k);
							double		 v = G->f[idx];
							int			 m = G->mat[idx];
							const double p[3] = {G->ox + i * GCELL, G->oy + j * GCELL, G->oz + k * GCELL};
							if (scal_on && v > -24 && v < 24 && scw[idx] && !floor_bit[idx])
							{
								gvor_t vr;
								Voronoi (g, p[0], p[1], p[2], 70, 70, 52, 313, &vr);
								const double s = 1 - Mind (1, vr.f1 * vr.f1 * 1.6); // dimple depth, cusps where cells meet
								v += sc_a * (scw[idx] / 127.0) * (s - 0.45);
							}
							for (int a = 0; a < nl; ++a)
							{
								const gprim_t *q = &prims->v[lst[a]];
								const int	   st = q->stage;
								if (!st)
									continue;
								const double d = PrimSd (g, p, q);
								if (st == 1)
								{
									if (d < v + q->k)
									{
										const double nv = SMin (v, d, q->k);
										if (d < v)
											m = q->mat;
										v = nv;
									}
								}
								else if (st == 2)
								{
									if (d < v)
										v = d, m = q->mat;
								}
								else if (-d > v)
									v = -d;
							}
							G->f[idx] = (float)Clampd (v, -FAR, FAR);
							G->mat[idx] = (uint8_t)m;
						}
			}
	free (floor_bit);
	free (facw);
	free (scw);
	BlocksFree (&L);
}

// Formation prims go on top of the finished field: decor ice and pools, then the late air and walkways again so
// nothing they add closes a walkway.
static void EvalExtra (ggrid_t *G, const gprims_t *prims, const gprims_t *extra, const gnoise_t *g)
{
	if (!extra->n)
		return;
	gblocks_t L, X;
	BlockLists (G, prims, 0, &L);
	BlockLists (G, extra, 0, &X);
	for (int bid = 0; bid < G->bx * G->by * G->bz; ++bid)
	{
		const int nx = X.start[bid + 1] - X.start[bid];
		if (!nx)
			continue;
		const int BI = bid % G->bx, BJ = (bid / G->bx) % G->by, BK = bid / (G->bx * G->by);
		for (int k = BK * GBS; k < G->nz && k < BK * GBS + GBS; ++k)
			for (int j = BJ * GBS; j < G->ny && j < BJ * GBS + GBS; ++j)
				for (int i = BI * GBS; i < G->nx && i < BI * GBS + GBS; ++i)
				{
					const size_t idx = i + (size_t)G->nx * (j + (size_t)G->ny * k);
					double		 v = G->f[idx];
					int			 m = G->mat[idx];
					const double p[3] = {G->ox + i * GCELL, G->oy + j * GCELL, G->oz + k * GCELL};
					for (int a = X.start[bid]; a < X.start[bid + 1]; ++a)
					{
						const gprim_t *q = &extra->v[X.idx[a]];
						const double   d = PrimSd (g, p, q);
						if (q->stage == 1)
						{
							if (d < v + q->k)
							{
								const double nv = SMin (v, d, q->k);
								if (d < v)
									m = q->mat;
								v = nv;
							}
						}
						else if (d < v)
							v = d, m = q->mat;
					}
					for (int a = L.start[bid]; a < L.start[bid + 1]; ++a)
					{
						const gprim_t *q = &prims->v[L.idx[a]];
						if (q->stage < 3)
							continue;
						const double d = PrimSd (g, p, q);
						if (-d > v)
							v = -d;
					}
					G->f[idx] = (float)Clampd (v, -FAR, FAR);
					G->mat[idx] = (uint8_t)m;
				}
	}
	BlocksFree (&L);
	BlocksFree (&X);
}

/* ---------------- formations ---------------- */

typedef struct
{
	double key;
	int	   i;
	double v[6];
} gcand_t;
static int CandDesc (const void *a, const void *b)
{
	const gcand_t *x = (const gcand_t *)a, *y = (const gcand_t *)b;
	if (x->key != y->key)
		return x->key > y->key ? -1 : 1;
	return x->i - y->i;
}
static int CandAsc (const void *a, const void *b)
{
	const gcand_t *x = (const gcand_t *)a, *y = (const gcand_t *)b;
	if (x->key != y->key)
		return x->key < y->key ? -1 : 1;
	return x->i - y->i;
}

typedef struct
{
	const gnode_t *n;
	const groom_t *b;
	double		   placed[16][3];
	int			   nplaced;
} gformctx_t;

static bool FormFree (const gformctx_t *c, double x, double y, double z, double r)
{
	const gnode_t *n = c->n;
	const groom_t *b = c->b;
	for (int i = 0; i < b->spines.n; ++i)
	{
		const double *a = b->spines.s[i], *e = b->spines.s[i] + 3;
		if (fabs (Mind (a[2], e[2]) - z) < 90 && SegDist2D (x, y, a[0], a[1], e[0], e[1]) < r + SPINE_HW + 20)
			return false;
	}
	for (int k = 0; k < n->nportals; ++k)
		if (Hyp2 (x - n->portals[k].inner[0], y - n->portals[k].inner[1]) < r + 110 || Hyp2 (x - n->portals[k].pos[0], y - n->portals[k].pos[1]) < r + 110)
			return false;
	for (int i = 0; i < b->spots.n; ++i)
		if (Hyp2 (x - b->spots.p[i][0], y - b->spots.p[i][1]) < r + 50 && fabs (b->spots.p[i][2] - z) < 100)
			return false;
	if (b->has_lm && Hyp2 (x - b->lm[0], y - b->lm[1]) < r + 150)
		return false;
	if (b->plateau.has && Hyp2 (x - b->plateau.x, y - b->plateau.y) < b->plateau.rp + r + 40)
		return false;
	if (b->has_mound && Hyp2 (x - b->mound[0], y - b->mound[1]) < b->mound[2] + r + 60)
		return false;
	if (b->ledge.has) // the ledge band and its ramp read as a mound; leave them alone
	{
		const gledge_t *lg = &b->ledge;
		r = Maxd (r, 120);
		if (SegDist2D (x, y, lg->ramp_base[0], lg->ramp_base[1], lg->ramp_top[0], lg->ramp_top[1]) < lg->hw + r + 80)
			return false;
		double u, v;
		ToLocal (n, x, y, &u, &v);
		const double Lr = 112 / TAN27;
		if (v * lg->side > lg->v_in * lg->side - r - 70 && u > lg->lu0 - Lr - r - 60 && u < lg->lu1 + Lr + r + 60)
			return false;
	}
	if (b->has_balcony && Hyp2 (x - n->x, y - n->y) > b->balc_rin - r - 40 && z > n->z0 + 60)
		return false;
	for (int i = 0; i < c->nplaced; ++i)
		if (Hyp2 (x - c->placed[i][0], y - c->placed[i][1]) < r + c->placed[i][2] + 60)
			return false;
	return true;
}

// Reads the room's floor and roof heights off the field and grows glacial formations where the topology calls for
// them: icefalls over mounds, frozen pools in basins, icicle clusters under high roofs, hourglass columns in bays.
static void Formations (const gnode_t *n, groom_t *b, const ggrid_t *G, const gparams_t *P, grng_t *R, gprims_t *out)
{
	if (n->arche == A_ENTRANCE || n->arche == A_EXTRACTION || n->arche == A_POCKET)
		return;
	const double rx = n->R * n->ax, ry = n->R * n->ay, m = Maxd (rx, ry) + 32;
	const int	 i0 = (int)Maxd (1, floor ((n->x - m - G->ox) / GCELL)), i1 = (int)Mind (G->nx - 2, ceil ((n->x + m - G->ox) / GCELL));
	const int	 j0 = (int)Maxd (1, floor ((n->y - m - G->oy) / GCELL)), j1 = (int)Mind (G->ny - 2, ceil ((n->y + m - G->oy) / GCELL));
	if (i1 < i0 || j1 < j0)
		return;
	const int	 W = i1 - i0 + 1, H = j1 - j0 + 1;
	double		*F = (double *)malloc ((size_t)W * H * sizeof (double)), *C = (double *)malloc ((size_t)W * H * sizeof (double));
	double		*S = (double *)calloc ((size_t)W * H, sizeof (double));
	bool		*has = (bool *)calloc ((size_t)W * H, sizeof (bool));
	int			*cells = (int *)malloc ((size_t)W * H * sizeof (int)), ncells = 0;
	const size_t sz = (size_t)G->nx * G->ny;
	for (int j = 0; j < H; ++j)
		for (int i = 0; i < W; ++i)
		{
			const int	 gi = i0 + i, gj = j0 + j;
			const double x = G->ox + gi * GCELL, y = G->oy + gj * GCELL;
			double		 u, v;
			ToLocal (n, x, y, &u, &v);
			const double s = Hyp2 (u / rx, v / ry);
			if (s > 0.95)
				continue;
			const size_t col = gi + (size_t)G->nx * gj;
			for (int k = 1; k < G->nz; ++k)
			{
				const double a = G->f[col + sz * (k - 1)], c = G->f[col + sz * k];
				if (a < 0 && c >= 0)
				{
					const double zf = G->oz + (k - 1) * GCELL + GCELL * (-a) / (c - a);
					if (zf < n->z0 - 80)
						continue;
					double zc = G->oz + (G->nz - 1) * GCELL;
					for (int k2 = k + 1; k2 < G->nz; ++k2)
					{
						const double c1 = G->f[col + sz * k2];
						if (c1 < 0)
						{
							const double c0 = G->f[col + sz * (k2 - 1)];
							zc = G->oz + (k2 - 1) * GCELL + GCELL * c0 / (c0 - c1);
							break;
						}
					}
					F[i + W * j] = zf, C[i + W * j] = zc, S[i + W * j] = s, has[i + W * j] = true;
					cells[ncells++] = i + W * j;
					break;
				}
			}
		}
#define FAT(x, y, out)                                                                                            \
	do                                                                                                            \
	{                                                                                                             \
		const int ii_ = (int)GRound (((x) - G->ox) / GCELL) - i0, jj_ = (int)GRound (((y) - G->oy) / GCELL) - j0; \
		(out) = ii_ >= 0 && jj_ >= 0 && ii_ < W && jj_ < H && has[ii_ + W * jj_];                                 \
		if (out)                                                                                                  \
			ring_z = F[ii_ + W * jj_];                                                                            \
	} while (0)
	double ring_z;
	double rv[16];
	int	   nrv;
#define RING(x, y, r0, r1)                                                    \
	do                                                                        \
	{                                                                         \
		nrv = 0;                                                              \
		for (int k_ = 0; k_ < 16; ++k_)                                       \
		{                                                                     \
			const double a_ = k_ / 16.0 * G_TAU, r_ = (k_ & 1) ? (r1) : (r0); \
			bool		 ok_;                                                 \
			FAT ((x) + GCos (a_) * r_, (y) + GSin (a_) * r_, ok_);            \
			if (ok_)                                                          \
				rv[nrv++] = ring_z;                                           \
		}                                                                     \
	} while (0)
#define CX(c) (G->ox + (i0 + (c) % W) * GCELL)
#define CY(c) (G->oy + (j0 + (c) / W) * GCELL)
	gformctx_t fc = {n, b};
	gcand_t	  *cands = (gcand_t *)malloc ((size_t)Maxd (1, ncells) * sizeof (gcand_t));
	int		   nc;
	bool	   have_icefall = false;

	// 1. mounds -> icefalls (not in the atrium, which has its own)
	if (n->role != R_HUB && P->decor)
	{
		nc = 0;
		for (int t = 0; t < ncells; t += 2)
		{
			const int	 c = cells[t];
			const double x = CX (c), y = CY (c), z = F[c];
			if (C[c] - z < 150 || S[c] > 0.75)
				continue;
			RING (x, y, 128, 192);
			if (nrv < 10)
				continue;
			for (int a = 1; a < nrv; ++a)
				for (int e = a; e > 0 && rv[e - 1] > rv[e]; --e)
				{
					const double tmp = rv[e];
					rv[e] = rv[e - 1], rv[e - 1] = tmp;
				}
			const double med = rv[nrv >> 1], prom = z - med;
			if (prom < 36 || prom > 150)
				continue;
			RING (x, y, 64, 64);
			int low = 0;
			for (int a = 0; a < nrv; ++a)
				low += rv[a] < z - 12;
			if (low < nrv * 0.75)
				continue; // rounded top, not a deck
			const gcand_t cd = {prom, nc, {x, y, z, med, C[c]}};
			cands[nc++] = cd;
		}
		qsort (cands, (size_t)nc, sizeof (*cands), CandDesc);
		for (int a = 0; a < nc && !have_icefall; ++a)
		{
			const double *q = cands[a].v;
			if (!FormFree (&fc, q[0], q[1], q[2], 36))
				continue;
			IcefallAt (out, R, q[0], q[1], q[2], q[3], 150, q[4]);
			fc.placed[fc.nplaced][0] = q[0], fc.placed[fc.nplaced][1] = q[1], fc.placed[fc.nplaced++][2] = 110;
			have_icefall = true;
		}
	}
	// 2. basins -> frozen pools
	{
		nc = 0;
		for (int t = 0; t < ncells; t += 2)
		{
			const int	 c = cells[t];
			const double x = CX (c), y = CY (c), z = F[c];
			if (S[c] > 0.85)
				continue;
			RING (x, y, 128, 168);
			if (nrv < 12)
				continue;
			double rim = rv[0];
			for (int a = 1; a < nrv; ++a)
				rim = Mind (rim, rv[a]);
			const double depth = rim - z;
			if (depth < 10)
				continue;
			const gcand_t cd = {depth, nc, {x, y, z, rim}};
			cands[nc++] = cd;
		}
		qsort (cands, (size_t)nc, sizeof (*cands), CandDesc);
		int npool = 0;
		for (int a = 0; a < nc && npool < 2; ++a)
		{
			const double *q = cands[a].v;
			if (!FormFree (&fc, q[0], q[1], q[2], 40))
				continue;
			gprim_t *pool = Cyl (out, 2, q[0], q[1], q[3] - 1 - 20, 150, 20);
			pool->mat = M_POOL, pool->r = 0, pool->k = 0;
			fc.placed[fc.nplaced][0] = q[0], fc.placed[fc.nplaced][1] = q[1], fc.placed[fc.nplaced++][2] = 90;
			npool++;
		}
	}
	// 3. high roofs -> icicle clusters, with ice stalagmites under some
	{
		nc = 0;
		for (int t = 0; t < ncells; ++t)
		{
			const int c = cells[t];
			if (C[c] - F[c] > 230 && S[c] < 0.8)
			{
				const gcand_t cd = {C[c] - F[c] + Rf (R) * 40, nc, {(double)c}};
				cands[nc++] = cd;
			}
		}
		qsort (cands, (size_t)nc, sizeof (*cands), CandDesc);
		int k = 0;
		for (int a = 0; a < nc && k < 3; ++a)
		{
			const int	 c = (int)cands[a].v[0];
			const double x = CX (c), y = CY (c), z = F[c], cz = C[c];
			bool		 near = false;
			for (int e = 0; e < fc.nplaced; ++e)
				near |= Hyp2 (x - fc.placed[e][0], y - fc.placed[e][1]) < 220;
			if (near)
				continue;
			const int ni = Ri (R, 6, 10);
			for (int e = 0; e < ni; ++e)
			{
				const double an = Rf (R) * G_TAU, d = Rr (R, 0, 70), px = x + GCos (an) * d, py = y + GSin (an) * d;
				const double L = Mind (cz - z - 130, Rr (R, 40, 130) * (1 - d / 110));
				if (L < 24)
					continue;
				const double ca[3] = {px, py, cz + 24}, cb[3] = {px, py, cz - L};
				Clear (Cone (out, 1, ca, cb, Rr (R, 9, 16), 2), M_CLEARICE, 6, true);
				if (Rf (R) < 0.35 && FormFree (&fc, px, py, z, 16))
				{
					const double sa[3] = {px, py, z - 10}, sb[3] = {px, py, z + Rr (R, 18, 44)};
					Clear (Cone (out, 1, sa, sb, Rr (R, 16, 22), 6), M_CLEARICE, 6, true);
				}
			}
			if (fc.nplaced < 16)
				fc.placed[fc.nplaced][0] = x, fc.placed[fc.nplaced][1] = y, fc.placed[fc.nplaced++][2] = 80;
			k++;
		}
	}
	// 4. low-roofed bays near walls -> hourglass ice columns (cover)
	{
		nc = 0;
		for (int t = 0; t < ncells; ++t)
		{
			const int	 c = cells[t];
			const double h = C[c] - F[c];
			if (h > 110 && h < 260 && S[c] > 0.55 && S[c] < 0.85)
			{
				const gcand_t cd = {Rf (R), nc, {(double)c}};
				cands[nc++] = cd;
			}
		}
		qsort (cands, (size_t)nc, sizeof (*cands), CandAsc);
		int k = 0;
		for (int a = 0; a < nc && k < 2; ++a)
		{
			const int	 c = (int)cands[a].v[0];
			const double x = CX (c), y = CY (c), z = F[c], cz = C[c];
			if (!FormFree (&fc, x, y, z, 40))
				continue;
			const double mid = z + (cz - z) * Rr (R, 0.4, 0.6), w = Rr (R, 18, 26);
			const double a0[3] = {x, y, z - 20}, a1[3] = {x, y, mid}, b0[3] = {x, y, cz + 30};
			Clear (Cone (out, 1, a0, a1, Rr (R, 40, 52), w), M_CLEARICE, 20, true);
			Clear (Cone (out, 1, b0, a1, Rr (R, 46, 60), w), M_CLEARICE, 20, true);
			if (fc.nplaced < 16)
				fc.placed[fc.nplaced][0] = x, fc.placed[fc.nplaced][1] = y, fc.placed[fc.nplaced++][2] = 52;
			Spot (b, x, y, z);
			k++;
		}
	}
#undef FAT
#undef RING
#undef CX
#undef CY
	free (cands);
	free (F);
	free (C);
	free (S);
	free (has);
	free (cells);
}

/* ---------------- driver ---------------- */

typedef struct
{
	gparams_t  P;
	gmission_t m;
	groom_t	   rooms[GMAX_NODES];
	int		   anchor_node[KARST_CAMPAIGN_ANCHORS];
	double	   anchors[KARST_CAMPAIGN_ANCHORS][3];
	gprims_t   room_prims; // attempt-invariant
} gcave_t;

static void Params (const terrain_t *t, const int relief[RELIEF_PARAM_COUNT], unsigned features, gparams_t *P)
{
	if (!relief)
		relief = terrain_relief_defaults;
	memset (P, 0, sizeof (*P));
	P->seed = t->seed;
	P->warp = relief[RELIEF_WARP] / 100.0;
	P->rough = relief[RELIEF_ROUGHNESS] / 100.0;
	P->facet = relief[RELIEF_FRACTURES] ? 1 : 0;
	P->scallop = relief[RELIEF_ICE] ? 1 : 0;
	P->galleries = 3, P->pockets = 1, P->tiers = 3;
	P->loops = P->drops = (features & KARST_FULL_GRAPH) ? 1 : 0;
	P->windows = (features & KARST_FULL_GRAPH) != 0;
	P->rift_galleries = P->terraces = (features & KARST_FULL_GALLERIES) != 0;
	P->shape = (features & KARST_FULL_BENDS) != 0;
	P->nooks = (features & KARST_FULL_POCKETS) != 0;
	P->decor = P->formations = (features & KARST_FULL_COVER) != 0;
	P->braids = (features & KARST_FULL_BYPASSES) != 0;
	P->turn = (int)((t->seed - 1u) & 3);
	for (int a = 0; a < 3; ++a)
		P->half[a] = t->size[a] * TERRAIN_CHUNK_UNITS / 2.0;
	if (P->turn & 1)
	{
		const double h = P->half[0];
		P->half[0] = P->half[1], P->half[1] = h;
	}
}

static void CaveFree (gcave_t *c)
{
	for (int i = 0; i < GMAX_NODES; ++i)
	{
		free (c->rooms[i].spines.s);
		PtsFree (&c->rooms[i].spots);
	}
	free (c->room_prims.v);
	free (c);
}

// Mission, layout and rooms: everything that does not depend on the retry.
static gcave_t *CaveLayout (const terrain_t *t, const int relief[RELIEF_PARAM_COUNT], unsigned features)
{
	gcave_t *c = (gcave_t *)calloc (1, sizeof (gcave_t));
	Params (t, relief, features, &c->P);
	gmission_t *m = &c->m;
	grng_t		R = Rng (Hash32 (c->P.seed, 1)), LR = Rng (Hash32 (c->P.seed, 2)), MR = Rng (Hash32 (c->P.seed, 3));
	BuildMission (m, &c->P, &R);
	Layout (m, &LR, &c->P);
	MakePortals (m);
	const int lmi = Ri (&MR, 0, 4);
	for (int i = 0; i < m->nnodes; ++i)
		m->nodes[i].lm_type = (lmi + i * 2) % 5;
	for (int i = 0; i < m->nnodes; ++i)
	{
		const gnode_t *n = &m->nodes[i];
		grng_t		   RR = Rng (Hash32 (Hash32 (c->P.seed, 1000 + n->id), 0));
		groomctx_t	   ctx = {0};
		ctx.m = m, ctx.n = n, ctx.P = &c->P, ctx.R = &RR, ctx.prims = &c->room_prims, ctx.b = &c->rooms[i];
		ctx.rx = n->R * n->ax, ctx.ry = n->R * n->ay, ctx.H = n->H, ctx.z0 = n->z0;
		if (n->arche == A_ATRIUM)
			BuildAtrium (&ctx);
		else
			BuildRoom (&ctx);
	}

	// Anchors sit on the room's walkways, nearest its core: walkways are kept clear of landmarks, blocks and
	// formations, so there is always floor under them. The atrium's anchor is already its approach landing.
	for (int i = 0; i < m->nnodes; ++i)
	{
		groom_t		 *b = &c->rooms[i];
		const double *q = b->anchor;
		double		  best = 1e18, pt[3];
		if (m->nodes[i].role == R_HUB)
			continue;
		for (int k = 0; k < b->spines.n; ++k)
		{
			const double *a = b->spines.s[k], *e = b->spines.s[k] + 3;
			const double  dx = e[0] - a[0], dy = e[1] - a[1], l2 = dx * dx + dy * dy;
			const double  tt = l2 > 0 ? Clampd (((q[0] - a[0]) * dx + (q[1] - a[1]) * dy) / l2, 0, 1) : 0;
			const double  x = a[0] + dx * tt, y = a[1] + dy * tt, z = a[2] + (e[2] - a[2]) * tt;
			const double  d = Hyp2 (x - q[0], y - q[1]) + 2 * fabs (z - q[2]);
			if (d < best)
				best = d, pt[0] = x, pt[1] = y, pt[2] = z;
		}
		if (best < 1e17)
			memcpy (b->anchor, pt, sizeof (pt));
	}

	// anchors
	int lower = -1, upper = -1, junction = -1;
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
		c->anchor_node[i] = -1;
	for (int i = 0; i < m->nnodes; ++i)
	{
		const gnode_t *n = &m->nodes[i];
		if (n->role == R_ENTRANCE)
			c->anchor_node[KARST_START] = i;
		else if (n->role == R_HUB)
			c->anchor_node[KARST_APPROACH] = i;
		else if (n->role == R_EXTRACTION)
			c->anchor_node[KARST_EXIT] = i;
		else if (n->role == R_POCKET && c->anchor_node[KARST_SUPPLY] < 0)
			c->anchor_node[KARST_SUPPLY] = i;
		else if (n->role == R_GALLERY)
		{
			if (n->objective)
			{
				if (lower < 0 || n->z0 < m->nodes[lower].z0)
				{
					if (lower >= 0 && upper < 0)
						upper = lower;
					lower = i;
				}
				else if (upper < 0)
					upper = i;
			}
			else if (junction < 0)
				junction = i;
		}
	}
	// fall back to any gallery so every anchor names a room
	for (int i = 0; i < m->nnodes; ++i)
		if (m->nodes[i].role == R_GALLERY)
		{
			if (lower < 0)
				lower = i;
			else if (upper < 0 && i != lower)
				upper = i;
			else if (junction < 0 && i != lower && i != upper)
				junction = i;
		}
	if (upper < 0)
		upper = lower;
	if (junction < 0)
		junction = upper;
	c->anchor_node[KARST_LOWER] = lower;
	c->anchor_node[KARST_UPPER] = c->anchor_node[KARST_RIM] = upper;
	c->anchor_node[KARST_JUNCTION] = junction;
	if (c->anchor_node[KARST_SUPPLY] < 0)
		c->anchor_node[KARST_SUPPLY] = lower;
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
	{
		const int k = c->anchor_node[i] >= 0 ? c->anchor_node[i] : 0;
		memcpy (c->anchors[i], c->rooms[k].anchor, sizeof (c->anchors[i]));
	}
	return c;
}

static void GridFrom (const gprims_t *prims, const gcave_t *cv, ggrid_t *G)
{
	double bb[6] = {1e18, 1e18, 1e18, -1e18, -1e18, -1e18};
	for (int i = 0; i < prims->n; ++i)
	{
		const gprim_t *q = &prims->v[i];
		if (q->shaft)
			continue;
		for (int a = 0; a < 3; ++a)
			bb[a] = Mind (bb[a], q->bb[a]), bb[a + 3] = Maxd (bb[a + 3], q->bb[a + 3]);
	}
	bb[0] -= 64, bb[1] -= 64, bb[2] -= 64, bb[3] += 64, bb[4] += 64;
	const gnode_t *ent = &cv->m.nodes[cv->anchor_node[KARST_START] >= 0 ? cv->anchor_node[KARST_START] : 0];
	bb[5] = Maxd (bb[5], ent->z0 + ent->H + 420);
	// keep the outermost lattice samples solid
	for (int a = 0; a < 3; ++a)
	{
		bb[a] = Maxd (bb[a], -cv->P.half[a] + GCELL);
		bb[a + 3] = Mind (bb[a + 3], cv->P.half[a] - 2 * GCELL);
	}
	G->ox = floor (bb[0] / GCELL) * GCELL, G->oy = floor (bb[1] / GCELL) * GCELL, G->oz = floor (bb[2] / GCELL) * GCELL;
	G->nx = (int)Maxd (2, floor ((bb[3] - G->ox) / GCELL) + 1);
	G->ny = (int)Maxd (2, floor ((bb[4] - G->oy) / GCELL) + 1);
	G->nz = (int)Maxd (2, floor ((bb[5] - G->oz) / GCELL) + 1);
	G->bx = (G->nx + GBS - 1) / GBS, G->by = (G->ny + GBS - 1) / GBS, G->bz = (G->nz + GBS - 1) / GBS;
	const size_t N = (size_t)G->nx * G->ny * G->nz;
	G->f = (float *)malloc (N * sizeof (float));
	G->mat = (uint8_t *)malloc (N);
}

static void LatticeOf (const terrain_t *t, int turn, double gx, double gy, double gz, int out[3])
{
	const int x = (int)GRound (gx), y = (int)GRound (gy);
	const int rotated[4][2] = {{x, y}, {-y, x}, {-x, -y}, {y, -x}};
	const int p[3] = {rotated[turn][0], rotated[turn][1], (int)GRound (gz)};
	for (int a = 0; a < 3; ++a)
		out[a] = (p[a] + t->size[a] * TERRAIN_CHUNK_UNITS / 2) / TERRAIN_CELL;
}

static void Stamp (terrain_t *t, const ggrid_t *G, int turn)
{
	for (int k = 0; k < G->nz; ++k)
		for (int j = 0; j < G->ny; ++j)
			for (int i = 0; i < G->nx; ++i)
			{
				const size_t idx = i + (size_t)G->nx * (j + (size_t)G->ny * k);
				const double v = G->f[idx];
				if (v <= -63.25)
					continue;
				int l[3];
				LatticeOf (t, turn, G->ox + i * GCELL, G->oy + j * GCELL, G->oz + k * GCELL, l);
				const int sdf = (int)Clampd (GRound (2 * v), -TERRAIN_SDF_MAX, TERRAIN_SDF_MAX);
				Terrain_SetSample (t, l[0], l[1], l[2], sdf, glacier_material[G->mat[idx]]);
			}
}

static void ResetTerrain (terrain_t *t)
{
	const int count = t->size[0] * t->size[1] * t->size[2];
	for (int i = 0; i < count; ++i)
	{
		free (t->chunks[i].sdf);
		free (t->chunks[i].mat);
		t->chunks[i].sdf = NULL;
		t->chunks[i].mat = NULL;
		t->chunks[i].uniform_sdf = -TERRAIN_SDF_MAX;
		t->chunks[i].dirty = 1;
	}
}

static void AnchorPoint (const terrain_t *t, const gcave_t *c, int anchor, int out[3])
{
	const double *a = c->anchors[anchor];
	const int	  off[3] = {(int)GRound (a[0]), (int)GRound (a[1]), (int)GRound (a[2]) + 8};
	Terrain_KarstSlicesPoint (t, off, out);
}

// Every anchor but the rim has floor under it and reaches every other one.
static bool AnchorsConnected (const terrain_t *t, const gcave_t *c)
{
	terrain_nav_t nav;
	int			  stand[KARST_CAMPAIGN_ANCHORS];
	bool		  ok = true;
	Terrain_NavInit (&nav, t);
	Terrain_NavRefreshAll (&nav, t);
	uint16_t *dist = (uint16_t *)malloc ((size_t)nav.count * sizeof (*dist));
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS && ok; ++i)
	{
		int p[3];
		AnchorPoint (t, c, i, p);
		const float feet[3] = {(float)(t->origin[0] + p[0]), (float)(t->origin[1] + p[1]), (float)(t->origin[2] + p[2] + 8)};
		stand[i] = Terrain_NavFindStand (&nav, 0, feet, 1, 1);
		ok = i == KARST_RIM || stand[i] >= 0;
	}
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS && ok; ++i)
	{
		if (i == KARST_RIM)
			continue;
		Terrain_NavFlood (&nav, 0, &stand[i], 1, dist);
		for (int j = 0; j < KARST_CAMPAIGN_ANCHORS && ok; ++j)
			ok = j == KARST_RIM || dist[stand[j]] != TERRAIN_NAV_FAR;
	}
	free (dist);
	Terrain_NavFree (&nav);
	return ok;
}

static void StagesSort (gprims_t *prims)
{
	gprim_t *v = (gprim_t *)malloc ((size_t)Maxd (1, prims->n) * sizeof (gprim_t));
	int		 n = 0;
	for (int st = 0; st <= 4; ++st)
		for (int i = 0; i < prims->n; ++i)
			if (prims->v[i].stage == st)
				v[n++] = prims->v[i];
	free (prims->v);
	prims->v = v;
	prims->n = prims->cap = n;
}

static uint32_t AttemptSeed (const gparams_t *P, uint32_t salt)
{
	const uint32_t s = Hash32 (P->seed, salt);
	return P->attempt ? Hash32 (s, 0x51ce0000u + P->attempt) : s;
}

static void BuildAttempt (terrain_t *t, gcave_t *c)
{
	gmission_t		*m = &c->m;
	const gparams_t *P = &c->P;
	gnoise_t		 g = {Hash32 (P->seed, 77)};
	gprims_t		 prims = {0};
	for (int i = 0; i < c->room_prims.n; ++i)
		PrimPush (&prims, &c->room_prims.v[i]);
	groom_t rooms[GMAX_NODES]; // per-attempt copies: rift galleries and formations add spots
	for (int i = 0; i < m->nnodes; ++i)
	{
		rooms[i] = c->rooms[i];
		memset (&rooms[i].spines, 0, sizeof (rooms[i].spines));
		memset (&rooms[i].spots, 0, sizeof (rooms[i].spots));
		for (int k = 0; k < c->rooms[i].spines.n; ++k)
			SegPush (&rooms[i].spines, c->rooms[i].spines.s[k], c->rooms[i].spines.s[k] + 3);
		for (int k = 0; k < c->rooms[i].spots.n; ++k)
			PtsPush (&rooms[i].spots, c->rooms[i].spots.p[k][0], c->rooms[i].spots.p[k][1], c->rooms[i].spots.p[k][2]);
	}

	gtunnel_t tunnels[GMAX_EDGES];
	gtaken_t  taken = {0};
	for (int e = 0; e < m->nedges; ++e)
	{
		grng_t R = Rng (AttemptSeed (P, 5000 + e));
		TunnelPrims (m, e, P, &R, &taken, &prims, &tunnels[e]);
	}
	if (P->rift_galleries)
		for (int i = 0; i < m->nnodes; ++i)
			if (rooms[i].gallery_side)
			{
				grng_t R = Rng (AttemptSeed (P, 9000 + m->nodes[i].id));
				RiftGallery (&m->nodes[i], &R, &rooms[i], P->rough, tunnels, m->nedges, &prims);
			}
	{
		grng_t R = Rng (AttemptSeed (P, 7000));
		WindowPrims (m, tunnels, P, &R, &prims);
	}
	if (P->rough > 0)
		ShatterBlocks (&prims, AttemptSeed (P, 7100));
	StagesSort (&prims);

	ggrid_t G;
	GridFrom (&prims, c, &G);
	EvalField (&G, &prims, P, &g);
	if (P->formations)
	{
		gprims_t extra = {0};
		for (int i = 0; i < m->nnodes; ++i)
		{
			grng_t R = Rng (Hash32 (P->seed, 3000 + m->nodes[i].id));
			Formations (&m->nodes[i], &rooms[i], &G, P, &R, &extra);
		}
		EvalExtra (&G, &prims, &extra, &g);
		free (extra.v);
	}
	Stamp (t, &G, P->turn);

	free (G.f);
	free (G.mat);
	free (prims.v);
	for (int e = 0; e < m->nedges; ++e)
	{
		PtsFree (&tunnels[e].path);
		PtsFree (&tunnels[e].upper);
		PtsFree (&tunnels[e].ambush);
		free (tunnels[e].spines.s);
	}
	for (int i = 0; i < taken.n; ++i)
		PtsFree (&taken.v[i]);
	free (taken.v);
	for (int i = 0; i < m->nnodes; ++i)
	{
		free (rooms[i].spines.s);
		PtsFree (&rooms[i].spots);
	}
}

void Terrain_KarstGlacierLayout (const terrain_t *t, unsigned features, terrain_karst_layout_t *layout)
{
	gcave_t *c = CaveLayout (t, NULL, features);
	for (int i = 0; i < KARST_CAMPAIGN_ANCHORS; ++i)
	{
		const double *a = c->anchors[i];
		layout->point[i][0] = (int)GRound (a[0]);
		layout->point[i][1] = (int)GRound (a[1]);
		layout->point[i][2] = (int)GRound (a[2]) + 8;
	}
	layout->graph = 0; // one mission graph; the server only logs this
	CaveFree (c);
}

void Terrain_GenerateKarstGlacier (terrain_t *t, const int relief[RELIEF_PARAM_COUNT], unsigned features)
{
	gcave_t *c = CaveLayout (t, relief, features);
	for (uint32_t attempt = 0; attempt < 3; ++attempt)
	{
		if (attempt)
			ResetTerrain (t);
		c->P.attempt = attempt;
		BuildAttempt (t, c);
		if (AnchorsConnected (t, c))
			break;
	}
	CaveFree (c);
}
