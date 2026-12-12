/*
----- WORLDGEN -----

Streaming world generation. Keep the original climate/noise path for old
saves: only player-modified chunks exist on disk. See worldgen.h.

Everything here is integer/fixed point: the FX build uses -m3 (no FPU), so
float maths would be emulated and far too slow to generate chunks while the
player walks. Values called "Q12" are scaled by 4096, "Q11" values are in
[-2048, 2047] and represent [-1, 1].
*/

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "tiles.h"
#include "walls.h"
#include "worldgen.h"

/* Scratch buffers only live during one wgGenerateChunk() call, which never
   switches to the OS world, so on the calculator they can sit in on-chip
   memory instead of the scarce heap. */
#if defined(FX9860G) || defined(FXCG50)
#include <gint/defs/attributes.h>
#define WG_SCRATCH GYRAM
#else
#define WG_SCRATCH
#endif

#define CS CHUNK_SIZE
#define ONE 4096

#define RIVER_WIDTH 70
#define PROTECT_RADIUS 5
#define COL_MARGIN 6
#define WORM_RANGE 3

enum Salts {
	SALT_CONT = 0x100, SALT_EROS, SALT_WEIRD, SALT_TEMP, SALT_HUMID, SALT_RIVER,
	SALT_DETAIL, SALT_JITTER, SALT_RIDGE, SALT_DIRT, SALT_FLOOR,
	SALT_CHEESE, SALT_CHEESE2, SALT_SPAG, SALT_SPAGW, SALT_NOODLE, SALT_TOGGLE,
	SALT_JUNGLE, SALT_WORM, SALT_WORM2, SALT_LAKE, SALT_MINE, SALT_CABIN,
	SALT_HOUSE, SALT_ORE, SALT_GEM, SALT_WEB, SALT_POT, SALT_CRYST, SALT_TREE,
	SALT_CACTUS, SALT_PLANT, SALT_VINE, SALT_TORCH, SALT_JPLANT,
	SALT_DIRT_BAND, SALT_DIRT_BAND2, SALT_DIRT_BAND3, SALT_ROUGH
};

static uint32_t worldSeed;

static bool legacy;

void wgLoadSeed(uint32_t seed, bool oldTerrain) { worldSeed = seed; legacy = oldTerrain; }
void wgSetSeed(uint32_t seed) { wgLoadSeed(seed, false); }
bool wgIsLegacy(void) { return legacy; }
uint32_t wgGetSeed(void) { return worldSeed; }

//---
// Hashing and random numbers
//---

static inline uint32_t mix32(uint32_t v)
{
	v ^= v >> 16;
	v *= 0x7feb352dU;
	v ^= v >> 15;
	v *= 0x846ca68bU;
	v ^= v >> 16;
	return v;
}

static inline uint32_t hash1(int32_t x, uint32_t salt)
{
	return mix32((uint32_t)x * 0x9E3779B1U + mix32(worldSeed ^ salt));
}

static inline uint32_t hash2(int32_t x, int32_t y, uint32_t salt)
{
	return mix32((uint32_t)x * 0x9E3779B1U
		+ mix32((uint32_t)y * 0x85EBCA77U + mix32(worldSeed ^ salt)));
}

/* Small counter-based generator. Every feature seeds its own Rng from its
   origin, so skipping a feature never shifts the random numbers of another. */
typedef struct { uint32_t s; } Rng;

static inline Rng rngAt(int32_t x, int32_t y, uint32_t salt)
{
	Rng r = { hash2(x, y, salt) };
	return r;
}

static inline uint32_t rngNext(Rng *r)
{
	r->s += 0x9E3779B9U;
	return mix32(r->s);
}

/* Uniform integer in [0, n) */
static inline int rngInt(Rng *r, int n)
{
	if(n <= 1) return 0;
	return (int)(rngNext(r) % (uint32_t)n);
}

/* Uniform integer in [lo, hi] */
static inline int rngRange(Rng *r, int lo, int hi)
{
	return lo + rngInt(r, hi - lo + 1);
}

static inline int32_t floorDiv(int32_t a, int32_t b)
{
	return a >= 0 ? a / b : -((-a + b - 1) / b);
}

static inline int iabs(int v) { return v < 0 ? -v : v; }
static inline int imin(int a, int b) { return a < b ? a : b; }
static inline int imax(int a, int b) { return a > b ? a : b; }
static inline int clampQ11(int v) { return v < -2048 ? -2048 : (v > 2047 ? 2047 : v); }

static const int16_t sinTab[256] = {
	   0,    6,   13,   19,   25,   31,   38,   44,   50,   56,   62,   68,   74,   80,   86,   92,
	  98,  104,  109,  115,  121,  126,  132,  137,  142,  147,  152,  157,  162,  167,  172,  177,
	 181,  185,  190,  194,  198,  202,  206,  209,  213,  216,  220,  223,  226,  229,  231,  234,
	 237,  239,  241,  243,  245,  247,  248,  250,  251,  252,  253,  254,  255,  255,  256,  256,
	 256,  256,  256,  255,  255,  254,  253,  252,  251,  250,  248,  247,  245,  243,  241,  239,
	 237,  234,  231,  229,  226,  223,  220,  216,  213,  209,  206,  202,  198,  194,  190,  185,
	 181,  177,  172,  167,  162,  157,  152,  147,  142,  137,  132,  126,  121,  115,  109,  104,
	  98,   92,   86,   80,   74,   68,   62,   56,   50,   44,   38,   31,   25,   19,   13,    6,
	   0,   -6,  -13,  -19,  -25,  -31,  -38,  -44,  -50,  -56,  -62,  -68,  -74,  -80,  -86,  -92,
	 -98, -104, -109, -115, -121, -126, -132, -137, -142, -147, -152, -157, -162, -167, -172, -177,
	-181, -185, -190, -194, -198, -202, -206, -209, -213, -216, -220, -223, -226, -229, -231, -234,
	-237, -239, -241, -243, -245, -247, -248, -250, -251, -252, -253, -254, -255, -255, -256, -256,
	-256, -256, -256, -255, -255, -254, -253, -252, -251, -250, -248, -247, -245, -243, -241, -239,
	-237, -234, -231, -229, -226, -223, -220, -216, -213, -209, -206, -202, -198, -194, -190, -185,
	-181, -177, -172, -167, -162, -157, -152, -147, -142, -137, -132, -126, -121, -115, -109, -104,
	 -98,  -92,  -86,  -80,  -74,  -68,  -62,  -56,  -50,  -44,  -38,  -31,  -25,  -19,  -13,   -6,
};

#define SIN8(a) (sinTab[(a) & 255])
#define COS8(a) (sinTab[((a) + 64) & 255])

//---
// Noise
//---

/* Cubic smoothstep, t in Q12 */
static inline int32_t smooth3(int32_t t)
{
	return (((t * t) >> 12) * (3 * ONE - 2 * t)) >> 12;
}

/* Perlin's quintic fade, t in Q12 */
static inline int32_t fade5(int32_t t)
{
	int32_t t3 = (((t * t) >> 12) * t) >> 12;
	return (t3 * (((t * (t * 6 - 15 * ONE)) >> 12) + 10 * ONE)) >> 12;
}

/* 1D value noise with a wavelength of 2^shift tiles. Returns [0, 4095]. */
static int vnoise1(int32_t x, int shift, uint32_t salt)
{
	int32_t cell = x >> shift;
	int32_t t = (x - cell * (1 << shift)) << (12 - shift);
	int32_t a = (int32_t)(hash1(cell, salt) & 4095);
	int32_t b = (int32_t)(hash1(cell + 1, salt) & 4095);

	return a + (((b - a) * smooth3(t)) >> 12);
}

/* Fractal value noise, normalised back to [0, 4095]. */
static int fbm1(int32_t x, int shift, int octaves, uint32_t salt)
{
	int sum = 0, norm = 0, amp = ONE;

	for(int i = 0; i < octaves && shift >= 1; i++)
	{
		sum += (vnoise1(x, shift, salt + i * 0x9E37U) * amp) >> 12;
		norm += amp;
		amp >>= 1;
		shift--;
	}
	return sum * ONE / norm;
}

/* 2D gradient (Perlin) noise with a wavelength of 2^shift tiles.
   Returns roughly [-4096, 4096]. */
static int pnoise2(int32_t x, int32_t y, int shift, uint32_t salt)
{
	static const int8_t grads[8][2] = {
		{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, 1}, {1, -1}, {-1, -1}
	};
	int32_t cx = x >> shift, cy = y >> shift;
	int32_t fx = (x - cx * (1 << shift)) << (12 - shift);
	int32_t fy = (y - cy * (1 << shift)) << (12 - shift);
	int32_t u = fade5(fx), v = fade5(fy);
	const int8_t *g00 = grads[hash2(cx, cy, salt) & 7];
	const int8_t *g10 = grads[hash2(cx + 1, cy, salt) & 7];
	const int8_t *g01 = grads[hash2(cx, cy + 1, salt) & 7];
	const int8_t *g11 = grads[hash2(cx + 1, cy + 1, salt) & 7];
	int32_t d00 = g00[0] * fx + g00[1] * fy;
	int32_t d10 = g10[0] * (fx - ONE) + g10[1] * fy;
	int32_t d01 = g01[0] * fx + g01[1] * (fy - ONE);
	int32_t d11 = g11[0] * (fx - ONE) + g11[1] * (fy - ONE);
	int32_t x0 = d00 + (((d10 - d00) * u) >> 12);
	int32_t x1 = d01 + (((d11 - d01) * u) >> 12);

	return x0 + (((x1 - x0) * v) >> 12);
}

//---
// Climate and terrain shape
//---

typedef struct {
	int c;	// Continentalness: ocean -> coast -> inland
	int e;	// Erosion: low = mountains, high = flat
	int w;	// Weirdness, folded into peaks/valleys
	int t;	// Temperature
	int h;	// Humidity
	int r;	// River noise, rivers where it crosses zero
} Climate;

/* Re-centres a [0, 4095] fbm value on 0 and stretches it (gain in Q8), since
   fractal noise rarely reaches its extremes. */
static inline int centred(int v, int gainQ8)
{
	return clampQ11(((v - 2048) * gainQ8) >> 8);
}

static void climateAt(int32_t gx, Climate *cl)
{
	cl->c = clampQ11(centred(fbm1(gx, 10, 3, SALT_CONT), 360) + 320);
	cl->e = centred(fbm1(gx, 8, 2, SALT_EROS), 360);
	cl->w = centred(fbm1(gx, 7, 2, SALT_WEIRD), 400);
	cl->t = centred(fbm1(gx, 9, 2, SALT_TEMP), 360);
	cl->h = centred(fbm1(gx, 9, 2, SALT_HUMID), 360);
	cl->r = centred(fbm1(gx, 9, 2, SALT_RIVER), 512);
}

typedef struct { int16_t x, y; } SplinePoint;

static int spline(const SplinePoint *pts, int n, int x)
{
	if(x <= pts[0].x) return pts[0].y;
	for(int i = 0; i < n - 1; i++)
	{
		if(x < pts[i + 1].x)
		{
			return pts[i].y + (pts[i + 1].y - pts[i].y) * (x - pts[i].x)
				/ (pts[i + 1].x - pts[i].x);
		}
	}
	return pts[n - 1].y;
}

/* Continentalness -> base height above sea level, in 1/16 tiles */
static const SplinePoint continentSpline[] = {
	{-2048, -40 * 16}, {-1100, -28 * 16}, {-750, -14 * 16}, {-550, -5 * 16},
	{-420, -1 * 16}, {-320, 2 * 16}, {-120, 5 * 16}, {300, 9 * 16},
	{900, 15 * 16}, {1500, 21 * 16}, {2047, 27 * 16}
};

/* Erosion -> amplitude of the local hills, in 1/16 tiles */
static const SplinePoint erosionSpline[] = {
	{-2048, 14 * 16}, {-600, 10 * 16}, {0, 6 * 16}, {800, 3 * 16}, {2047, 2 * 16}
};

#define SPLINE_LEN(s) ((int)(sizeof(s) / sizeof(s[0])))

/*	Roughness noise: the octaves that keep the surface from looking smooth.

	Plain fBm halves the amplitude of every octave, so the high frequencies carry
	almost no energy. Since evalColumn quantises the height to whole tiles
	(h >> 4), whatever is left below that resolution is simply thrown away and the
	terrain reads as gentle rolling hills. Minecraft 1.18 instead stacks many
	octaves with a slow amplitude decay and folds some of them into ridges, which
	is what makes its terrain jagged.

	Here the octaves run from a 64 tile wavelength down to 2 tiles with only a
	25% amplitude decay, and the two middle ones are folded (|n|) so their crests
	are sharp instead of rounded. The 2 tile octave is what puts the small steps
	and broken rock into the surface; without it the terrain only has smooth
	curves even when the relief is large. The whole stack is scaled by the
	erosion-driven amplitude, so plains stay walkable while mountains get teeth.

	Returns 1/16 tiles. */
#define ROUGH_OCTAVES 6

static int roughnessAt(int32_t gx, int amp)
{
	static const int8_t shifts[ROUGH_OCTAVES] = {6, 5, 4, 3, 2, 1};
	static const int16_t amps[ROUGH_OCTAVES] = {96, 80, 64, 56, 40, 16};	// 1/16 tiles
	int sum = 0;

	for(int i = 0; i < ROUGH_OCTAVES; i++)
	{
		int n = (int)vnoise1(gx, shifts[i], SALT_ROUGH + i) - 2048;

//		Fold the middle octaves: |n| peaks where the noise crosses zero, so the
//		ridge has a sharp crest rather than a rounded bump
		if(i == 2 || i == 3) n = iabs(n) - 1024;
		sum += (n * amps[i]) >> 11;
	}
//	Scale by erosion, but with a floor, so plains get texture too instead of
//	being perfectly smooth: a 0.5..1.25 gain over amp 96..288
	return (sum * (amp + 32)) >> 8;
}

/* Height of the terrain above sea level, in 1/16 tiles */
static int heightAt(int32_t gx, const Climate *cl)
{
	int h = spline(continentSpline, SPLINE_LEN(continentSpline), cl->c);
	int amp = spline(erosionSpline, SPLINE_LEN(erosionSpline), cl->e);
	int detail = centred(fbm1(gx, 5, 3, SALT_DETAIL), 512);

//	A floor on the amplitude: the erosion spline alone leaves most of the world
//	at +-6 tiles, which is what made it read as smooth. Peaks still use the raw
//	value, so mountains keep their shape.
	int bumpy = amp + 64;

	h += (detail * bumpy) >> 11;
	h += (vnoise1(gx, 2, SALT_JITTER) - 2048) >> 7;
	h += roughnessAt(gx, bumpy);

//	Peaks: low erosion inland, shaped by the folded weirdness like Minecraft's
//	"peaks and valleys" parameter
	if(cl->e < -600 && cl->c > -450)
	{
//		Fade the peaks in from the coast instead of cutting them off
		int coast = imin(cl->c + 450, 350);
		int m = imin(-600 - cl->e, 1448) * coast / 350;
		int pv = 2048 - iabs(3 * iabs(cl->w) - 4096);
		int peaks;
		int ridge = centred(fbm1(gx, 3, 2, SALT_RIDGE), 512);

		if(pv < -1024) pv = -1024;
		peaks = (m * (pv + 2048)) >> 12;
		h += peaks * 50 * 16 / 1448;
		h += (ridge * m / 1448 * 4 * 16) >> 11;
	}

//	Rivers carve a valley down to just below sea level
	if(cl->c > -480)
	{
		int rv = iabs(cl->r);
		if(rv < RIVER_WIDTH)
		{
			int f = smooth3((RIVER_WIDTH - rv) * ONE / RIVER_WIDTH);
			f = f * imin(cl->c + 480, 160) / 160;
			int target = -3 * 16;
			if(h > target) h += ((target - h) * f) >> 12;
		}
	}

	return h;
}

typedef struct {
	uint8_t biome;
	int16_t t0, t1, h0, h1, c0, c1, e0, e1;
} BiomeBox;

/* Parameter boxes, like Minecraft's multi-noise biome source: the biome whose
   box is closest to the climate point wins (earlier entries win ties). */
static const BiomeBox biomeBoxes[] = {
//	 Biome				Temperature		Humidity		Continentalness	Erosion
	{BIOME_OCEAN,		-2048, 2047,	-2048, 2047,	-2048, -520,	-2048, 2047},
	{BIOME_BEACH,		-2048, 2047,	-2048, 2047,	-520, -330,		-700, 2047},
	{BIOME_MOUNTAINS,	-2048, 2047,	-2048, 2047,	0, 2047,		-2048, -1000},
	{BIOME_DESERT,		450, 2047,		-2048, -150,	-330, 2047,		-2048, 2047},
	{BIOME_JUNGLE,		250, 2047,		450, 2047,		-330, 2047,		-2048, 2047},
	{BIOME_SWAMP,		-900, 600,		450, 2047,		-330, 900,		150, 2047},
	{BIOME_FOREST,		-2048, 450,		0, 2047,		-330, 2047,		-2048, 2047},
	{BIOME_PLAINS,		-2048, 450,		-2048, 0,		-330, 2047,		-2048, 2047},
};

static inline int boxDistance(int v, int lo, int hi)
{
	return v < lo ? lo - v : (v > hi ? v - hi : 0);
}

static int pickBiome(const Climate *cl, int h)
{
	int best = BIOME_PLAINS;
	int32_t bestFit = INT32_MAX;

	for(unsigned int i = 0; i < sizeof(biomeBoxes) / sizeof(biomeBoxes[0]); i++)
	{
		const BiomeBox *b = &biomeBoxes[i];
		int dt = boxDistance(cl->t, b->t0, b->t1);
		int dh = boxDistance(cl->h, b->h0, b->h1);
		int dc = boxDistance(cl->c, b->c0, b->c1);
		int de = boxDistance(cl->e, b->e0, b->e1);
		int32_t fit = dt * dt + dh * dh + dc * dc + de * de;
		if(fit < bestFit)
		{
			bestFit = fit;
			best = b->biome;
		}
	}

//	Islands and cliffs: a beach or ocean that ends up high above the sea
	if((best == BIOME_OCEAN && h > 2 * 16) || (best == BIOME_BEACH && h > 7 * 16))
		best = cl->h > 0 ? BIOME_FOREST : BIOME_PLAINS;
	return best;
}

static void evalColumn(int32_t gx, int *surf, int *biome, Climate *cl)
{
	int h;

	climateAt(gx, cl);
	h = heightAt(gx, cl);
	*surf = SEA_LEVEL - (h >> 4);
	*biome = pickBiome(cl, h);
}

// Continents meet at shared basins. Each feature has its own random stream.
enum TerrainSalts {
	LAND = 0x8200, COAST, RIDGE, RELIEF, KNOT, SLOPE, LEDGE, ROCK, POCKET,
	THICKET, ROOTS, MOUTH, SHAFT, ROOM, PASSAGE, ISLAND, CLOUD, LODE
};

#define HALF_LAND 768
#define LAND_WIDTH (2 * HALF_LAND)
#define CLEARING 6

/* Between two jittered knots, follow a flat run and a biased up/down run
   as in generateWorld's slope modes. Random access costs two knots rather
   than replaying a walk from the beginning of the world. */
static int knotX(int k)
{
	return k * 32 + (int)(hash1(k, KNOT) & 15) - 7;
}

static int inlandY(int x)
{
	int k = (x + 7) >> 5;
	if(knotX(k) > x) k--;
	int left = knotX(k), width = knotX(k + 1) - left;
	uint32_t h = hash1(k, SLOPE);
	int a = hash1(k, RELIEF) & 15, b = hash1(k + 1, RELIEF) & 15;
	int run = imax(iabs(b - a), width - (int)(h & 15));
	int start = ((h >> 8) & 255) * (width - run) >> 8;
	int t = imin(run, imax(0, x - left - start));
	int hill = imax(0, vnoise1(x, 6, RIDGE) - 2750) >> 6;
	int y = -12 - (a * (run - t) + b * t + run / 2) / run;
	y += (vnoise1(x, 2, LEDGE) >> 11) - hill;
	if(iabs(x) < 40)
	{
		int spawn = -17 - (int)(hash1(0, LAND) & 3);
		y = spawn + (y - spawn) * imax(0, iabs(x) - CLEARING) / (40 - CLEARING);
	}
	return y;
}

static int jungleCenter(int region)
{
	return 305 + (int)((hash1(region, LAND) >> 8) & 127);
}

static int landColumn(int x, int *biome)
{
	int region = floorDiv(x + HALF_LAND, LAND_WIDTH);
	int dx = x - region * LAND_WIDTH;
	int shore = region + (dx >= 0);
	uint32_t sea = hash1(shore, COAST);
	int dist = iabs(x - (shore * LAND_WIDTH - HALF_LAND + (int)(sea & 127) - 64));
	int beach = 86 + (int)((sea >> 8) & 31);
	if(dist < beach)
	{
		int y = imin(12 + (int)((sea >> 16) & 7), (beach - dist) / 3 - 6);
		if(biome) *biome = y > 0 ? BIOME_OCEAN : BIOME_BEACH;
		return y;
	}
	int y = inlandY(x);
	if(dist < beach + 64) y = -6 + (((y + 6) * (dist - beach)) >> 6);
	if(biome)
	{
		uint32_t h = hash1(region, LAND);
		int side = (h & 1) ? dx : -dx;
		int jungle = jungleCenter(region);
		int desert = 216 + (int)((h >> 16) & 127);
		if(iabs(side - jungle) < 108) *biome = BIOME_JUNGLE;
		else if(iabs(side + desert) < 79) *biome = BIOME_DESERT;
		else if(iabs(dx) < 64) *biome = BIOME_FOREST;
		else if(side >= jungle + 108 && side < jungle + 163) *biome = BIOME_SWAMP;
		else if(y < -30) *biome = BIOME_MOUNTAINS;
		else *biome = vnoise1(x, 6, THICKET) < 1450 ? BIOME_PLAINS : BIOME_FOREST;
	}
	return y;
}

int wgSurfaceY(int gx)
{
	if(!legacy) return landColumn(gx, NULL);
	Climate cl;
	int surf, biome;

	evalColumn(gx, &surf, &biome, &cl);
	return surf;
}

int wgBiome(int gx)
{
	if(!legacy)
	{
		int biome;
		landColumn(gx, &biome);
		return biome;
	}
	Climate cl;
	int surf, biome;

	evalColumn(gx, &surf, &biome, &cl);
	return biome;
}

const char *wgBiomeName(int biome)
{
	static const char *names[] = {
		"Ocean", "Beach", "Plains", "Forest", "Desert", "Jungle", "Swamp", "Mountains"
	};
	if(biome < 0 || biome >= BIOMES_COUNT) return "?";
	return names[biome];
}

int wgChestLoot(int gx, int gy)
{
	return gy > wgSurfaceY(gx) + 12 ? WG_LOOT_UNDERGROUND : WG_LOOT_SURFACE;
}

//---
// Per-chunk state
//---

enum ColumnFlags {
	COL_STONE_TOP = 1,
	COL_GRASS = 2,		// Surface tile is grass/jungle grass
	COL_DRY = 4,		// Surface is above sea level
	COL_TALL_TREES = 8,
	COL_MOUTH = 16
};

typedef struct {
	int16_t surf;
	int16_t protectY;	// No caves above this row (keeps water from draining)
	int16_t jungle;		// Distance inside the jungle belt (legacy: Q11 strength)
	uint8_t biome;
	uint8_t flags;
	uint8_t dirtDepth;
} Column;

/* Columns -COL_MARGIN .. CS - 1 + COL_MARGIN of the chunk being generated */
#define NUM_COLS (CS + 2 * COL_MARGIN)
static WG_SCRATCH Column cols[NUM_COLS];

/* Noise cave fields sampled every 4 tiles, see caveFields() */
#define NUM_FIELDS 6
#define GRID (CS / 4 + 1)

enum PieceTypes {
	PIECE_ROOM,
	PIECE_CORRIDOR,
	PIECE_SHAFT,
	PIECE_CABIN,
	PIECE_HOUSE
};

enum PieceFlags {
	PF_CHEST = 1,
	PF_DOOR_RIGHT = 2,
	PF_PLATFORM = 4,
	PF_POT = 8
};

typedef struct {
	int32_t x0, y0, x1, y1;
	int16_t a, b, c;
	uint8_t type, flags;
} Piece;

#define MAX_PIECES 40
/* Fields are fully consumed before structures, on both generation paths. */
static WG_SCRATCH union {
	int16_t fields[NUM_FIELDS][GRID][GRID];
	Piece rooms[MAX_PIECES];
} scratch;
#define grid scratch.fields
#define pieces scratch.rooms
static int numPieces;

typedef struct { int32_t x0, x1; } Span;

#define MAX_SPANS 6
static WG_SCRATCH Span lakeSpans[MAX_SPANS];
static WG_SCRATCH Span houseSpans[MAX_SPANS];
static int numLakeSpans, numHouseSpans;

static uint8_t *chunkOut;
static uint8_t *wallOut;
static int chunkStride, wallStride;
static int32_t chunkX0, chunkY0;

static inline Column *colAt(int32_t gx)
{
	return &cols[gx - chunkX0 + COL_MARGIN];
}

static inline bool inChunk(int32_t gx, int32_t gy)
{
	return (uint32_t)(gx - chunkX0) < CS && (uint32_t)(gy - chunkY0) < CS;
}

static inline uint8_t getT(int32_t gx, int32_t gy)
{
	return chunkOut[(gy - chunkY0) * chunkStride + (gx - chunkX0)];
}

static inline void setT(int32_t gx, int32_t gy, uint8_t tile)
{
	chunkOut[(gy - chunkY0) * chunkStride + (gx - chunkX0)] = tile;
}

static inline void put(int32_t gx, int32_t gy, uint8_t tile)
{
	if(inChunk(gx, gy)) setT(gx, gy, tile);
}

/* Background walls of the chunk being generated (nibble-packed, see walls.h) */
static inline void setW(int32_t gx, int32_t gy, uint8_t wall)
{
	if(inChunk(gx, gy)) wallsSet(wallOut, wallStride, gx - chunkX0, gy - chunkY0, wall);
}

static inline bool isSolid(uint8_t t)
{
	switch(t)
	{
		case TILE_STONE: case TILE_DIRT: case TILE_GRASS: case TILE_WOOD:
		case TILE_SAND: case TILE_MUD: case TILE_CLAY: case TILE_IRON_ORE:
		case TILE_COPPER_ORE: case TILE_TIN_ORE: case TILE_GRASS_JUNGLE:
			return true;
		default:
			return false;
	}
}

/* Sand falls, so keep caves clear of the sand layer of sandy biomes */
static inline int sandRoof(const Column *col)
{
	return (col->biome == BIOME_DESERT || col->biome == BIOME_BEACH || col->biome == BIOME_OCEAN) ? 12 : 0;
}

/* Carves a tile out of the terrain, unless that would let water drain */
static inline void carve(int32_t gx, int32_t gy)
{
	Column *col;
	uint8_t t;

	if(!inChunk(gx, gy)) return;
	col = colAt(gx);
//	Carvers never break the surface (trees and houses stand on it)
	if(gy < col->protectY || gy - col->surf < imax(3, sandRoof(col))) return;
	t = getT(gx, gy);
	if(t != TILE_WATER) setT(gx, gy, TILE_NOTHING);
}

/* Carves a tile, allowing it to reach the surface. Only the cave mouths use
   openSky; water is never touched, and sandy biomes keep their sand roof
   because it would fall in. */
static inline void carveShallow(int32_t gx, int32_t gy, bool openSky)
{
	Column *col;
	uint8_t t;
	int d;

	if(!inChunk(gx, gy)) return;
	col = colAt(gx);
	d = gy - col->surf;
	if(d < 0 || gy < col->protectY) return;
	if(d < (openSky ? sandRoof(col) : imax(1, sandRoof(col)))) return;
	t = getT(gx, gy);
	if(t == TILE_WATER) return;
	if(!openSky && (t == TILE_GRASS || t == TILE_GRASS_JUNGLE)) return;
	setT(gx, gy, TILE_NOTHING);
}

//---
// Caves
//---

static void caveFields(int32_t gx, int32_t gy, int16_t *f)
{
	int32_t sy = gy + (gy >> 1);	// Squash vertically: caves run sideways

	f[0] = (pnoise2(gx, sy, 5, SALT_CHEESE) + (pnoise2(gx, sy, 4, SALT_CHEESE2) >> 1));
	f[1] = pnoise2(gx, sy, 7, SALT_SPAG);
	f[2] = pnoise2(gx, gy, 7, SALT_SPAGW);
	f[3] = pnoise2(gx, sy, 5, SALT_NOODLE);
	f[4] = pnoise2(gx, gy, 7, SALT_TOGGLE);
	f[5] = pnoise2(gx, gy, 5, SALT_JUNGLE);
}

/* Bilinear interpolation of the 4x4-tile cave grid, identical whether the
   corners come from the chunk cache or are computed on the spot. */
static inline int lerpCell(int v00, int v10, int v01, int v11, int fx, int fy)
{
	return (v00 * (4 - fx) * (4 - fy) + v10 * fx * (4 - fy)
		+ v01 * (4 - fx) * fy + v11 * fx * fy) >> 4;
}

/* Minecraft 1.18-style noise caves:
   - cheese: large caverns where a noise is high, absent near the surface;
   - spaghetti: long tunnels along the zero contour of a noise, which may
     break through the surface as cave entrances;
   - noodle: thin, wiggly tunnels in toggled-on regions. */
static bool caveTest(const int *f, int depth)
{
	if(depth >= 10)
	{
		int thr = depth >= 55 ? 1500 : 2600 - (depth - 10) * 1100 / 45;
		if(f[0] > thr) return true;
	}

//	The screen only shows 16x8 tiles, so tunnels are kept narrow: a wide tunnel
//	eats the whole view. Narrowing them roughly doubles the number of separate
//	tunnels that fit in the same noise field.
	if(depth >= 3 || (depth >= 0 && f[4] > 1250))
	{
		int w = 62 + ((f[2] * 46) >> 12);
		if(w < 34) w = 34;
		if(iabs(f[1]) < w) return true;
	}

	if(depth >= 6 && f[4] < -300 && iabs(f[3]) < 110) return true;

	return false;
}

/* Whether the noise caves remove the tile at (gx, gy) (pure). */
static bool noiseCaveAt(int32_t gx, int32_t gy, int depth)
{
	int16_t c00[NUM_FIELDS], c10[NUM_FIELDS], c01[NUM_FIELDS], c11[NUM_FIELDS];
	int32_t bx = gx & ~3, by = gy & ~3;
	int fx = gx & 3, fy = gy & 3;
	int f[NUM_FIELDS];

	caveFields(bx, by, c00);
	caveFields(bx + 4, by, c10);
	caveFields(bx, by + 4, c01);
	caveFields(bx + 4, by + 4, c11);
	for(int i = 0; i < NUM_FIELDS; i++) f[i] = lerpCell(c00[i], c10[i], c01[i], c11[i], fx, fy);
	return caveTest(f, depth);
}

static void carveDisc(int32_t cx, int32_t cy, int rQ4)
{
	int r = (rQ4 >> 4) + 1;
	int32_t r2 = rQ4 * rQ4;

	if(cx + r < chunkX0 || cx - r >= chunkX0 + CS || cy + r < chunkY0 || cy - r >= chunkY0 + CS) return;
	for(int dy = -r; dy <= r; dy++)
	{
		for(int dx = -r; dx <= r; dx++)
		{
			int32_t gx = cx + dx, gy = cy + dy;
			if(dx * dx * 256 + dy * dy * 256 > r2) continue;
			if(!inChunk(gx, gy)) continue;
			if(gy - colAt(gx)->surf < 3) continue;
			carve(gx, gy);
		}
	}
}

/* Legacy Minecraft cave carver: random-walk tunnels that start in nearby
   chunks and are replayed for every chunk they might cross. */
static void carveWorms(int cx, int cy)
{
	for(int scy = cy - WORM_RANGE; scy <= cy + WORM_RANGE; scy++)
	{
		for(int scx = cx - WORM_RANGE; scx <= cx + WORM_RANGE; scx++)
		{
			Rng r = rngAt(scx, scy, SALT_WORM);
			int count;

			if(rngInt(&r, 100) >= 30) continue;
			count = 1 + (rngInt(&r, 2) == 0) + (rngInt(&r, 4) == 0);

			for(int k = 0; k < count; k++)
			{
				Rng w = rngAt(scx * 4 + k, scy, SALT_WORM2);
				int32_t sx = scx * CS + rngInt(&w, CS);
				int32_t sy = scy * CS + rngInt(&w, CS);
				int len = 24 + rngInt(&w, 34);
				int32_t x8 = sx * 256 + 128, y8 = sy * 256 + 128;
				int ang = rngInt(&w, 256), angVel = 0;
				int baseR = 12 + rngInt(&w, 16);	// Q4 tiles
				int bulge = rngInt(&w, 20);
				int surfHere = wgSurfaceY(sx);
				bool mouth = rngInt(&w, 6) == 0;

				if(mouth)
				{
					sy = surfHere + 3 + rngInt(&w, 6);
					y8 = sy * 256 + 128;
					ang = 176 + rngInt(&w, 32);	// pointing up
				}

//				Quick reject: the worm can't reach this chunk
				if(sx + len + 6 < chunkX0 || sx - len - 6 >= chunkX0 + CS
				|| sy + len + 6 < chunkY0 || sy - len - 6 >= chunkY0 + CS) continue;
				if(!mouth && sy < surfHere + 10) continue;

//				Sometimes open with a cave room
				if(rngInt(&w, 4) == 0)
				{
					int rx = rngRange(&w, 2, 4), ry = rngRange(&w, 2, 3);
					for(int dy = -ry; dy <= ry; dy++)
					{
						for(int dx = -rx; dx <= rx; dx++)
						{
							if(dx * dx * ry * ry + dy * dy * rx * rx > rx * rx * ry * ry) continue;
							if(inChunk(sx + dx, sy + dy) && sy + dy - colAt(sx + dx)->surf >= 3) carve(sx + dx, sy + dy);
						}
					}
				}

				for(int step = 0; step < len; step++)
				{
					int rad = baseR + ((SIN8(step * 128 / len) * bulge) >> 8);
					carveDisc(x8 >> 8, y8 >> 8, rad);

//					Where the tunnel runs close under the surface, open a mouth. It
//					leads straight into the tunnel, so it reads as an entrance
//					rather than a dent, and carving stops on its own near water.
					if((step & 3) == 0 && rngInt(&w, 3) == 0)
					{
						int32_t mx = x8 >> 8, my = y8 >> 8;

						if(inChunk(mx, my))
						{
							Column *mc = colAt(mx);
							int md = my - mc->surf;

							if(md >= 2 && md <= 9)
							{
								for(int32_t gy = mc->surf; gy <= my; gy++)
								{
									carveShallow(mx, gy, gy == mc->surf);
									carveShallow(mx + 1, gy, gy == mc->surf);
								}
							}
						}
					}

					x8 += COS8(ang);
					y8 += SIN8(ang) >> 1;
					angVel = (angVel * 3) / 4 + rngInt(&w, 25) - 12;
					ang += angVel / 2;
				}
			}
		}
	}
}

/* Each 128-column belt gets a dry approach to a cave. These start on the
   surface, so their source is a column, never the current chunk row. */
static int entrance(int belt)
{
	int x = belt * 128 + 40 + (int)(hash1(belt, MOUTH) % 48);
	for(int dx = -4; dx <= 4; dx += 4)
	{
		int b = wgBiome(x + dx);
		if(b == BIOME_OCEAN || b == BIOME_BEACH || b == BIOME_DESERT) return INT32_MIN;
	}
	return x;
}

/* Stamp an irregular ellipse, clipped before visiting tiles. No RNG is
   consumed while stamping: an adjacent chunk must replay the same path. */
static void hollow(int x, int y, int rx, int ry, bool mouth)
{
	int x0 = imax(x - rx, chunkX0), x1 = imin(x + rx, chunkX0 + CS - 1);
	int y0 = imax(y - ry, chunkY0), y1 = imin(y + ry, chunkY0 + CS - 1);
	if(x0 > x1 || y0 > y1) return;
	for(int gx = x0; gx <= x1; gx++)
	{
		Column *c = colAt(gx);
		int roof = mouth && (c->flags & COL_MOUTH) ? 0 : 4;
		int top = imax(c->protectY, c->surf + imax(roof, sandRoof(c)));
		int dx = gx - x;
		for(int gy = imax(top, y0); gy <= y1; gy++)
		{
			int dy = gy - y;
			int d = dx * dx * ry * ry + dy * dy * rx * rx;
			if(d <= rx * rx * ry * ry + (int)(hash2(gx, gy, ROOM) & 7))
				setT(gx, gy, TILE_NOTHING);
		}
	}
}

/* One-way drop with a widening throat, switchbacks and a chamber at
   the end. Max horizontal travel: 56 steps + 7 tiles of brush. */
static void cutEntrances(void)
{
	if(chunkY0 > 64) return;
	for(int k = floorDiv(chunkX0 - 64, 128); k <= floorDiv(chunkX0 + CS - 1 + 64, 128); k++)
	{
		int x = entrance(k);
		if(x == INT32_MIN || x < chunkX0 - 64 || x >= chunkX0 + CS + 64) continue;
		int y = wgSurfaceY(x);
		Rng r = rngAt(k, 0, SHAFT);
		int dir = rngInt(&r, 2) ? 1 : -1;
		int n = rngRange(&r, 35, 56);
		for(int s = 0; s < n; s++)
		{
			hollow(x, y, s < 5 ? 3 : 2, 2, s < 8);
			if(s > 5 && rngInt(&r, 9) == 0) dir = -dir;
			if(s > 2 && rngInt(&r, 4)) x += dir;
			if(s < 5 || rngInt(&r, 4)) y++;
			if(s == n / 2) hollow(x, y, 5, 3, false);
		}
		hollow(x, y, 7, 4, false);
	}
}

/* Caverer-style nodes with diverging, meandering arms. 44 unit steps
   and an 8-tile room fit inside the two-chunk replay halo. */
static void cutCaverns(int cx, int cy)
{
	for(int j = cy - 2; j <= cy + 2; j++)
	for(int i = cx - 2; i <= cx + 2; i++)
	{
		Rng r = rngAt(i, j, PASSAGE);
		if(rngInt(&r, 100) >= 59) continue;
		int x = i * CS + rngInt(&r, CS), y = j * CS + rngInt(&r, CS);
		if(x < chunkX0 - 52 || x >= chunkX0 + CS + 52 || y < chunkY0 - 52 || y >= chunkY0 + CS + 52) continue;
		if(y < 32 && y < wgSurfaceY(x) + 13) continue;
		bool deep = y > 32;
		int radius = rngRange(&r, 4, deep ? 8 : 6);
		hollow(x, y, radius, radius - 2, false);
		int arms = deep ? rngRange(&r, 2, 4) : 2;
		int angle = rngInt(&r, 128);
		for(int a = 0; a < arms; a++)
		{
			int heading = angle + 128 * (a & 1) + 64 * (a >> 1);
			int px = x * 256, py = y * 256;
			int len = rngRange(&r, 19, 44);
			int turn = 0;
			for(int s = 0; s < len; s++)
			{
				if(!(s & 3)) turn = rngRange(&r, -6, 6);
				heading += turn;
				px += COS8(heading);
				py += SIN8(heading);
				int width = s + 4 >= len ? 1 : 2;
				hollow(px >> 8, py >> 8, width, width, false);
			}
			if(rngInt(&r, 3) == 0) hollow(px >> 8, py >> 8, 5, 3, false);
		}
	}
}

//---
// Lakes
//---

typedef struct { int32_t x; int rad, depth, level; } Lake;

static bool lakeAt(int scx, Lake *lake)
{
	Rng r = rngAt(scx, 0, SALT_LAKE);
	int biome, sL, sR, sC;

	if(rngInt(&r, 100) >= 24) return false;
	lake->x = scx * CS + rngInt(&r, CS);
	lake->rad = rngRange(&r, 4, 11);
	lake->depth = rngRange(&r, 2, 5);
	biome = wgBiome(lake->x);
	if(biome == BIOME_OCEAN || biome == BIOME_BEACH || biome == BIOME_MOUNTAINS) return false;
	if(!legacy)
	{
		int x = entrance(floorDiv(lake->x, 128));
		if(iabs(lake->x) <= lake->rad + CLEARING + 2) return false;
		if(x != INT32_MIN && iabs(lake->x - x) <= lake->rad + 7) return false;
	}
	if(biome == BIOME_DESERT && rngInt(&r, 3) != 0) return false;

	sL = wgSurfaceY(lake->x - lake->rad);
	sR = wgSurfaceY(lake->x + lake->rad);
	sC = wgSurfaceY(lake->x);
	lake->level = imax(sL, sR);
	if(lake->level >= SEA_LEVEL - 1) return false;
	if(sC < lake->level - 4) return false;
	if(!legacy)
	{
		for(int x = lake->x - lake->rad; x <= lake->x + lake->rad; x++)
			if(iabs(wgSurfaceY(x) - lake->level) > 2) return false;
	}
	return true;
}

static void drawLakes(int cx)
{
	Lake lake;

	numLakeSpans = 0;
	for(int scx = cx - 1; scx <= cx + 1; scx++)
	{
		if(!lakeAt(scx, &lake)) continue;
		if(numLakeSpans < MAX_SPANS) lakeSpans[numLakeSpans++] = (Span){lake.x - lake.rad - 1, lake.x + lake.rad + 1};

		for(int32_t gx = lake.x - lake.rad - 1; gx <= lake.x + lake.rad + 1; gx++)
		{
			int dx = gx - lake.x;
			int bottom;

			if(gx < chunkX0 || gx >= chunkX0 + CS) continue;
			if(iabs(dx) > lake.rad)
			{
//				Side walls
				for(int32_t gy = lake.level; gy <= lake.level + 2; gy++)
				{
					if(inChunk(gx, gy) && !isSolid(getT(gx, gy))) setT(gx, gy, TILE_DIRT);
				}
				continue;
			}
			if(!legacy)
				for(int y = colAt(gx)->surf; y < lake.level; y++) put(gx, y, TILE_NOTHING);
			bottom = lake.level + lake.depth - lake.depth * dx * dx / (lake.rad * lake.rad);
			for(int32_t gy = lake.level; gy < bottom; gy++) put(gx, gy, TILE_WATER);
//			Floor, thick enough that the steep rim can't leak sideways into caves
			for(int32_t gy = bottom; gy <= bottom + 3; gy++)
			{
				if(inChunk(gx, gy) && !isSolid(getT(gx, gy))) setT(gx, gy, TILE_DIRT);
			}
		}
	}
}

//---
// Structures
//---

static bool piecesIntersect(const Piece *a, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
	return a->x0 - 1 <= x1 && a->x1 + 1 >= x0 && a->y0 - 1 <= y1 && a->y1 + 1 >= y0;
}

static bool addPiece(int parent, uint8_t type, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
	if(numPieces >= MAX_PIECES) return false;
	for(int i = 0; i < numPieces; i++)
	{
		if(i == parent) continue;
		if(piecesIntersect(&pieces[i], x0, y0, x1, y1)) return false;
	}
	pieces[numPieces] = (Piece){x0, y0, x1, y1, -1, -1, 0, type, 0};
	numPieces++;
	return true;
}

/* Random spread placement (Minecraft's structure grid): one attempt per
   spacing x spacing chunk region, at a random chunk that keeps at least
   `separation` chunks from the neighbouring regions' attempts. */
static void structureStart(int rx, int ry, int spacing, int separation, uint32_t salt, int32_t *sx, int32_t *sy, Rng *rng)
{
	*rng = rngAt(rx, ry, salt);
	*sx = (rx * spacing + rngInt(rng, spacing - separation)) * CS + rngInt(rng, CS);
	*sy = (ry * spacing + rngInt(rng, spacing - separation)) * CS + rngInt(rng, CS);
}

typedef struct { int32_t x, floor; int8_t dir; uint8_t depth; int8_t parent; } Exit;

/* Mineshaft: a tree of corridors, vertical shafts and rooms, grown from a
   start room like Minecraft's MineshaftPieces. */
static void buildMineshaft(int32_t sx, int32_t sy, Rng *r)
{
	Exit queue[24];
	int head = 0, tail = 0;
	int w = rngRange(r, 9, 15), h = rngRange(r, 5, 7);
	int32_t x0 = sx - w / 2;

	numPieces = 0;
	addPiece(-1, PIECE_ROOM, x0, sy - h + 1, x0 + w - 1, sy);
	queue[tail++] = (Exit){x0 - 1, sy, -1, 0, 0};
	queue[tail++] = (Exit){x0 + w, sy, 1, 0, 0};

	while(head < tail && numPieces < MAX_PIECES)
	{
		Exit e = queue[head++];
		int len = rngRange(r, 10, 34);
		int32_t cx0, cx1, end;
		int choice;
		int parent;

		if(e.depth > 6) continue;
		cx0 = e.dir > 0 ? e.x : e.x - len + 1;
		cx1 = e.dir > 0 ? e.x + len - 1 : e.x;
		if(iabs(cx0 - sx) > 100 || iabs(cx1 - sx) > 100 || iabs(e.floor - sy) > 70) continue;
		if(!addPiece(e.parent, PIECE_CORRIDOR, cx0, e.floor - 3, cx1, e.floor)) continue;
		parent = numPieces - 1;
		if(rngInt(r, 4) == 0)
		{
			pieces[parent].flags |= PF_CHEST;
			pieces[parent].a = rngRange(r, cx0 + 1, cx1 - 2);
		}
		end = e.dir > 0 ? cx1 + 1 : cx0 - 1;

		choice = rngInt(r, 100);
		if(choice < 40)
		{
			if(tail < 24) queue[tail++] = (Exit){end, e.floor, e.dir, e.depth + 1, parent};
		}
		else if(choice < 75)
		{
//			Vertical shaft at the end of the corridor, going up or down
			int slen = rngRange(r, 8, 20);
			bool down = rngInt(r, 3) != 0;
			int32_t shx0 = e.dir > 0 ? cx1 - 2 : cx0;
			int32_t top = down ? e.floor - 3 : e.floor - slen;
			int32_t bottom = down ? e.floor + slen : e.floor;
			int32_t newFloor = down ? bottom : top + 3;

			if(!addPiece(parent, PIECE_SHAFT, shx0, top, shx0 + 2, bottom)) continue;
			if(tail < 23)
			{
				queue[tail++] = (Exit){shx0 - 1, newFloor, -1, e.depth + 1, numPieces - 1};
				queue[tail++] = (Exit){shx0 + 3, newFloor, 1, e.depth + 1, numPieces - 1};
			}
		}
		else if(choice < 88)
		{
			int rw = rngRange(r, 5, 9), rh = rngRange(r, 4, 6);
			int32_t rx0 = e.dir > 0 ? end : end - rw + 1;
			if(!addPiece(parent, PIECE_ROOM, rx0, e.floor - rh + 1, rx0 + rw - 1, e.floor)) continue;
			if(rngInt(r, 2) && tail < 24)
				queue[tail++] = (Exit){e.dir > 0 ? rx0 + rw : rx0 - 1, e.floor, e.dir, e.depth + 1, numPieces - 1};
		}
	}
}

static void drawMinePiece(const Piece *p)
{
	switch(p->type)
	{
		case PIECE_ROOM:
			for(int32_t y = p->y0; y <= p->y1; y++)
				for(int32_t x = p->x0; x <= p->x1; x++) carve(x, y);
//			Dirt floor, like Minecraft's mineshaft start room
			for(int32_t x = p->x0; x <= p->x1; x++)
				if(inChunk(x, p->y1 + 1) && !isSolid(getT(x, p->y1 + 1))) setT(x, p->y1 + 1, TILE_DIRT);
			break;

		case PIECE_CORRIDOR:
			for(int32_t y = p->y0; y <= p->y1; y++)
			{
				for(int32_t x = p->x0; x <= p->x1; x++)
				{
					carve(x, y);
					if(y <= p->y0 + 1 && (hash2(x, y, SALT_WEB) % 22) == 0) put(x, y, TILE_COBWEB);
				}
			}
//			Support beams in the ceiling, with the odd torch hanging below
			for(int32_t x = p->x0 + 2; x <= p->x1 - 1; x += 5)
			{
				for(int dx = -1; dx <= 1; dx++)
				{
					if(inChunk(x + dx, p->y0 - 1) && isSolid(getT(x + dx, p->y0 - 1))) setT(x + dx, p->y0 - 1, TILE_WOOD);
				}
				if(hash2(x, p->y0, SALT_TORCH) % 3 == 0) put(x, p->y0, TILE_TORCH);
			}
//			Bridge over caves
			for(int32_t x = p->x0; x <= p->x1; x++)
			{
				if(inChunk(x, p->y1 + 1) && !isSolid(getT(x, p->y1 + 1))) setT(x, p->y1 + 1, TILE_PLATFORM);
			}
			if(p->flags & PF_CHEST)
			{
				int32_t x = p->a;
				put(x, p->y1 - 1, TILE_CHEST_L); put(x + 1, p->y1 - 1, TILE_CHEST_R);
				put(x, p->y1, TILE_CHEST_L); put(x + 1, p->y1, TILE_CHEST_R);
				for(int dx = 0; dx < 2; dx++)
					if(inChunk(x + dx, p->y1 + 1) && !isSolid(getT(x + dx, p->y1 + 1))) setT(x + dx, p->y1 + 1, TILE_WOOD);
			}
			break;

		case PIECE_SHAFT:
			for(int32_t y = p->y0; y <= p->y1; y++)
			{
				for(int32_t x = p->x0; x <= p->x1; x++)
				{
					carve(x, y);
//					Platforms work as a ladder
					if((y - p->y0) % 4 == 3 && y < p->y1 - 1) put(x, y, TILE_PLATFORM);
				}
			}
			break;
	}
}

/* Buried cabin, as in Terraria's original generator: 1-3 stacked wooden rooms
   with a door, platforms between floors and one chest. */
static void buildCabin(int32_t sx, int32_t sy, Rng *r)
{
	int num = rngRange(r, 1, 3);
	int chestRoom = rngInt(r, num);
	int32_t x = sx, y = sy;

	numPieces = 0;
	for(int room = 0; room < num && numPieces < MAX_PIECES; room++)
	{
		int width = rngRange(r, 10, 19);
		Piece *p = &pieces[numPieces++];

		*p = (Piece){x, y, x + width - 1, y + 5, -1, -1, 0, PIECE_CABIN, 0};
		if(rngInt(r, 2)) p->flags |= PF_DOOR_RIGHT;
		if(room > 0)
		{
			p->flags |= PF_PLATFORM;
			p->b = rngRange(r, 1, width - 5) + (legacy ? x : 0);
			p->c = rngRange(r, 2, 4);
		}
		if(room == chestRoom)
		{
			p->flags |= PF_CHEST;
			p->a = rngRange(r, 1, width - 3) + (legacy ? x : 0);
		}
		else if(rngInt(r, 2))
		{
			p->flags |= PF_POT;
			p->a = rngRange(r, 1, width - 3) + (legacy ? x : 0);
		}
		y += 6;
		x += rngRange(r, -(width - 4), width - 4);
	}
}

static void drawCabin(const Piece *p)
{
	int32_t doorX = (p->flags & PF_DOOR_RIGHT) ? p->x1 : p->x0;

	for(int32_t y = p->y0; y <= p->y1; y++)
	{
		for(int32_t x = p->x0; x <= p->x1; x++)
		{
			bool border = y == p->y0 || y == p->y1 || x == p->x0 || x == p->x1;
			if(!inChunk(x, y)) continue;
			if(border && hash2(x, y, SALT_CABIN) % 10 != 0) setT(x, y, TILE_WOOD);
			else setT(x, y, TILE_NOTHING);
		}
	}
	if(p->flags & PF_PLATFORM)
	{
		int start = legacy ? p->b : p->x0 + p->b;
		for(int32_t x = start; x < start + p->c; x++) put(x, p->y0, TILE_PLATFORM);
	}
	for(int32_t y = p->y0 + 2; y <= p->y0 + 4; y++) put(doorX, y, TILE_DOOR_C);
//	Underground Cabins are backed by Planked Walls (Terraria wiki, Planked Wall)
	for(int32_t y = p->y0; y <= p->y1; y++)
		for(int32_t x = p->x0; x <= p->x1; x++) setW(x, y, WALL_PLANKED);
	if(p->flags & (PF_CHEST | PF_POT))
	{
		uint8_t l = (p->flags & PF_CHEST) ? TILE_CHEST_L : TILE_POT_L;
		uint8_t rt = (p->flags & PF_CHEST) ? TILE_CHEST_R : TILE_POT_R;
		int x = legacy ? p->a : p->x0 + p->a;
		put(x, p->y0 + 3, l); put(x + 1, p->y0 + 3, rt);
		put(x, p->y0 + 4, l); put(x + 1, p->y0 + 4, rt);
	}
//	Cobwebs in the top corners
	if(hash2(p->x0, p->y0, SALT_WEB) & 1) put(p->x0 + 1, p->y0 + 1, TILE_COBWEB);
	if(hash2(p->x1, p->y0, SALT_WEB) & 1) put(p->x1 - 1, p->y0 + 1, TILE_COBWEB);
}

/* Surface house (a small village house). Big enough to pass the NPC housing
   check: an inner area of at least 60 tiles, a chair, a workbench and a torch. */
#define HOUSE_SPACING 6
#define HOUSE_EXTENT 24

static bool houseAt(int rx, Piece *p)
{
	Rng r = rngAt(rx, 0, SALT_HOUSE);
	int32_t hx;
	int inner, biome, mid, s;

	if(rngInt(&r, 100) >= 55) return false;
	hx = (rx * HOUSE_SPACING + rngInt(&r, HOUSE_SPACING - 1)) * CS + rngInt(&r, CS);
	inner = rngRange(&r, 14, 17);
	biome = wgBiome(hx + inner / 2);
	if(biome != BIOME_PLAINS && biome != BIOME_FOREST) return false;
	mid = wgSurfaceY(hx + inner / 2);
	if(mid >= SEA_LEVEL - 1) return false;
	for(int32_t x = hx; x <= hx + inner + 1; x += 3)
	{
		s = wgSurfaceY(x);
		if(iabs(s - mid) > 3) return false;
	}
	s = wgSurfaceY(hx + inner + 1);
	if(iabs(s - mid) > 3) return false;

//	Floor row replaces the surface tile at the middle of the house
	*p = (Piece){hx, mid - 6, hx + inner + 1, mid, 0, 0, 0, PIECE_HOUSE, 0};
	if(rngInt(&r, 2)) p->flags |= PF_DOOR_RIGHT;
	if(rngInt(&r, 2)) p->flags |= PF_CHEST;
	return true;
}

static void drawHouse(const Piece *p, bool floating)
{
	int32_t fy = p->y1;
	int32_t left = p->x0, right = p->x1;
	bool doorRight = p->flags & PF_DOOR_RIGHT;
	int32_t inX0 = left + 1, inX1 = right - 1;
	int32_t benchX = doorRight ? inX0 + 1 : inX1 - 2;
	int32_t chairX = doorRight ? inX0 + 4 : inX1 - 4;
	int32_t chestX = doorRight ? inX1 - 3 : inX0 + 2;

	for(int32_t x = left; x <= right; x++)
	{
		if(x < chunkX0 || x >= chunkX0 + CS) continue;
//		Foundation down to the ground
		for(int32_t y = fy + 1; !floating && y < colAt(x)->surf + 1; y++)
		{
			if(inChunk(x, y) && !isSolid(getT(x, y))) setT(x, y, TILE_DIRT);
		}
//		Clear a little headroom above the roof
		for(int32_t y = p->y0 - 3; y < p->y0; y++)
		{
			if(inChunk(x, y) && isSolid(getT(x, y))) setT(x, y, TILE_NOTHING);
		}
		for(int32_t y = p->y0; y <= fy; y++)
		{
			if(!inChunk(x, y)) continue;
			if(y == p->y0 || y == fy || x == left || x == right) setT(x, y, TILE_WOOD);
			else setT(x, y, TILE_NOTHING);
//			Safe Wood Walls behind the whole house, so it is valid NPC housing
			setW(x, y, WALL_WOOD);
		}
//		Nothing natural is left behind the headroom above the roof
		for(int32_t y = p->y0 - 3; y < p->y0; y++) setW(x, y, WALL_NONE);
	}
//	Door in a side wall
	for(int32_t y = fy - 3; y <= fy - 1; y++) put(doorRight ? right : left, y, TILE_DOOR_C);

//	Furniture
	put(benchX, fy - 1, TILE_WBENCH_L);
	put(benchX + 1, fy - 1, TILE_WBENCH_R);
	put(chairX, fy - 2, doorRight ? TILE_CHAIR_L : TILE_CHAIR_R);
	put(chairX, fy - 1, doorRight ? TILE_CHAIR_L : TILE_CHAIR_R);
	put((inX0 + inX1) / 2, fy - 4, TILE_TORCH);
	if(p->flags & PF_CHEST)
	{
		put(chestX, fy - 2, TILE_CHEST_L); put(chestX + 1, fy - 2, TILE_CHEST_R);
		put(chestX, fy - 1, TILE_CHEST_L); put(chestX + 1, fy - 1, TILE_CHEST_R);
	}
}

#define MINE_SPACING 8
#define MINE_SEPARATION 2
#define MINE_EXTENT 112
#define CABIN_SPACING 4
#define CABIN_SEPARATION 1
#define CABIN_EXTENT 48

/* One sky house per belt. Clip both the roof and the underside so each
   sky chunk can be generated independently of the ground below. */
static void drawIslands(void)
{
	if(chunkY0 > -64 || chunkY0 + CS <= -120) return;
	int region = floorDiv(chunkX0, 384);
	uint32_t h = hash1(region, ISLAND);
	int x = region * 384 + 64 + (int)(h & 255);
	int y = -84 - (int)((h >> 8) % 24);
	int radius = 17 + ((h >> 16) & 7);
	if(x + radius < chunkX0 || x - radius >= chunkX0 + CS) return;
	for(int dx = -radius; dx <= radius; dx++)
	{
		int gx = x + dx;
		int edge = imax(0, iabs(dx) - 8);
		int top = y + edge / 4;
		int thick = 1 + 8 * (radius * radius - dx * dx) / (radius * radius)
			+ (vnoise1(gx, 2, CLOUD) >> 10);
		put(gx, top, TILE_GRASS);
		for(int k = 1; k < thick; k++) put(gx, top + k, k < 4 ? TILE_DIRT : TILE_STONE);
		if(edge && (hash1(gx, CLOUD) & 3) == 0) put(gx, top - 1, TILE_PLANT);
	}
	Piece house = {x-7, y-6, x+7, y, 0, 0, 0, PIECE_HOUSE, PF_CHEST};
	drawHouse(&house, true);
}

static void drawStructures(void)
{
	int32_t x1 = chunkX0 + CS - 1, y1 = chunkY0 + CS - 1;
	int32_t regW, sx, sy;
	Rng r;
	Piece house;

//	Buried cabins
	regW = CABIN_SPACING * CS;
	for(int ry = floorDiv(chunkY0 - CABIN_EXTENT, regW); ry <= floorDiv(y1 + CABIN_EXTENT, regW); ry++)
	{
		for(int rx = floorDiv(chunkX0 - CABIN_EXTENT, regW); rx <= floorDiv(x1 + CABIN_EXTENT, regW); rx++)
		{
			structureStart(rx, ry, CABIN_SPACING, CABIN_SEPARATION, SALT_CABIN, &sx, &sy, &r);
			if(rngInt(&r, 100) >= (legacy ? 50 : 80)) continue;
			if(iabs(sx - chunkX0) > CABIN_EXTENT + CS || iabs(sy - chunkY0) > CABIN_EXTENT + CS) continue;
			if(sy < wgSurfaceY(sx) + 25) continue;
			if(!legacy && sy < 27) continue;
			buildCabin(sx, sy, &r);
			for(int i = 0; i < numPieces; i++)
			{
				if(piecesIntersect(&pieces[i], chunkX0, chunkY0, x1, y1)) drawCabin(&pieces[i]);
			}
		}
	}

	if(!legacy) return; // New worlds have buried cabins and sky houses instead.

//	Mineshafts
	regW = MINE_SPACING * CS;
	for(int ry = floorDiv(chunkY0 - MINE_EXTENT, regW); ry <= floorDiv(y1 + MINE_EXTENT, regW); ry++)
	{
		for(int rx = floorDiv(chunkX0 - MINE_EXTENT, regW); rx <= floorDiv(x1 + MINE_EXTENT, regW); rx++)
		{
			structureStart(rx, ry, MINE_SPACING, MINE_SEPARATION, SALT_MINE, &sx, &sy, &r);
			if(rngInt(&r, 100) >= 45) continue;
			if(iabs(sx - chunkX0) > MINE_EXTENT + CS || iabs(sy - chunkY0) > MINE_EXTENT + CS) continue;
			if(sy < wgSurfaceY(sx) + 35) continue;
			buildMineshaft(sx, sy, &r);
			for(int i = 0; i < numPieces; i++)
			{
				if(piecesIntersect(&pieces[i], chunkX0, chunkY0, x1, y1)) drawMinePiece(&pieces[i]);
			}
		}
	}

//	Surface houses
	regW = HOUSE_SPACING * CS;
	numHouseSpans = 0;
	for(int rx = floorDiv(chunkX0 - HOUSE_EXTENT, regW); rx <= floorDiv(x1 + HOUSE_EXTENT, regW); rx++)
	{
		if(!houseAt(rx, &house)) continue;
		if(house.x1 + 2 < chunkX0 || house.x0 - 2 > x1) continue;
//		Don't build into a lake
		bool wet = false;
		for(int i = 0; i < numLakeSpans; i++)
		{
			if(lakeSpans[i].x0 <= house.x1 && lakeSpans[i].x1 >= house.x0) wet = true;
		}
		if(wet) continue;
		if(numHouseSpans < MAX_SPANS) houseSpans[numHouseSpans++] = (Span){house.x0 - 2, house.x1 + 2};
		if(house.y1 + 8 < chunkY0 || house.y0 - 4 > y1) continue;
		drawHouse(&house, false);
	}
}

//---
// Ores
//---

typedef struct {
	uint8_t tile;
	uint8_t attempts;		// Per chunk
	int16_t minY, maxY;	// Absolute rows
	uint8_t minSize, maxSize;
	bool triangle;			// Triangular height distribution, peak in the middle
	uint8_t mode;			// Which tiles a blob may replace, see ORE_ON_*
	uint8_t shape;			// Walk style, see SHAPE_*
} OreFeature;

//	Blob replacement rules
#define ORE_ON_STONE 0	// Stone only, clay keeps its historical exception
#define ORE_ON_SOIL  1	// Dirt, mud and clay: the soil patches of the finite-world maps

//	Blob shapes. A vein is a plain random walk (thin, stringy). A blob keeps
//	jumping back towards its origin, so it fills a compact lump instead of
//	leaving a single thread, which is what the old clump() maps looked like.
#define SHAPE_VEIN 0
#define SHAPE_BLOB 1

static const OreFeature ores[] = {
	{TILE_DIRT,			6,	4,		400,	20, 44, false, ORE_ON_STONE, SHAPE_BLOB},
	{TILE_CLAY,			2,	-20,	60,		6,	12, false, ORE_ON_STONE, SHAPE_VEIN},
	{TILE_COPPER_ORE,	5,	-10,	120,	4,	9,	true,  ORE_ON_STONE, SHAPE_VEIN},
	{TILE_TIN_ORE,		4,	10,		180,	4,	9,	true,  ORE_ON_STONE, SHAPE_VEIN},
	{TILE_IRON_ORE,		4,	30,		32000,	4,	10, false, ORE_ON_STONE, SHAPE_VEIN},

/*	Appended after the five original entries on purpose: a feature's salt is
	SALT_ORE + k * 0x1000, k being its index, so inserting or reordering would
	change the ore layout of every world that already exists. */
	{TILE_DIRT,			4,	350,	8192,	24, 50, false, ORE_ON_STONE, SHAPE_BLOB},	// Dirt far below the old 400 row cutoff
	{TILE_STONE,		5,	-20,	200,	12, 28, false, ORE_ON_SOIL,  SHAPE_BLOB},	// Rocks in dirt
};

static inline bool oreReplaces(uint8_t ore, uint8_t t, uint8_t mode)
{
	if(mode == ORE_ON_SOIL) return t == TILE_DIRT || t == TILE_MUD || t == TILE_CLAY;
	if(ore == TILE_CLAY) return t == TILE_STONE || t == TILE_DIRT || t == TILE_SAND;
	return t == TILE_STONE;
}

static void drawOres(int cx, int cy)
{
	static const int8_t steps[8][2] = {
		{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, 1}, {1, -1}, {-1, -1}
	};

	for(unsigned int k = 0; k < sizeof(ores) / sizeof(ores[0]); k++)
	{
		const OreFeature *ore = &ores[k];
		for(int scy = cy - 1; scy <= cy + 1; scy++)
		{
			if((scy + 1) * CS + ore->maxSize < ore->minY || scy * CS - ore->maxSize > ore->maxY) continue;
			for(int scx = cx - 1; scx <= cx + 1; scx++)
			{
				Rng r = rngAt(scx, scy, SALT_ORE + k * 0x1000);
				for(int a = 0; a < ore->attempts; a++)
				{
					int32_t x = scx * CS + rngInt(&r, CS);
					int32_t y = scy * CS + rngInt(&r, CS);
					int size = rngRange(&r, ore->minSize, ore->maxSize);
					uint32_t roll = rngNext(&r);
					int32_t ox = x, oy = y;

					if(y < ore->minY || y > ore->maxY) continue;
					if(ore->triangle)
					{
						int half = (ore->maxY - ore->minY) / 2;
						int dist = iabs(y - (ore->minY + half));
						if((int)(roll % (uint32_t)half) < dist) continue;
					}
					for(int i = 0; i < size; i++)
					{
						const int8_t *st;
						if(inChunk(x, y) && oreReplaces(ore->tile, getT(x, y), ore->mode)) setT(x, y, ore->tile);
//						A blob keeps falling back to its origin, so it fills a lump
						if(ore->shape == SHAPE_BLOB && !(rngNext(&r) & 3)) { x = ox; y = oy; }
						st = steps[rngInt(&r, 8)];
						x += st[0];
						y += st[1];
					}
				}
			}
		}
	}
}

//---
// Dirt streaks
//---

/*
The old finite-world maps had horizontal dirt seams running through the stone,
and they are a big part of why a cross-section reads as "the classic map"
instead of an endless quarry. Every DIRT_BAND_PERIOD rows there is a seam that
wobbles up and down with 1D noise and varies in thickness, so the seams are not
perfectly straight.

Only TILE_STONE is replaced, so caves and structures survive, and the seam is
skipped for the first DIRT_BAND_DEPTH rows under the surface to keep the grass
line and the soil band clean.
*/
#define DIRT_BAND_PERIOD 32
#define DIRT_BAND_DEPTH 14

static void drawDirtBands(void)
{
	for(int x = 0; x < CS; x++)
	{
		int32_t gx = chunkX0 + x;
		const Column *col = colAt(gx);
		int wobble = (vnoise1(gx, 5, SALT_DIRT_BAND) >> 9) - 4;	// -4..3 rows
		int thickness = 1 + (vnoise1(gx, 6, SALT_DIRT_BAND2) >> 10);	// 1..4 rows

//		Seams fade in and out over a few chunks, so they read as broken strata
		if(vnoise1(gx, 7, SALT_DIRT_BAND3) < 1600) continue;

		for(int y = 0; y < CS; y++)
		{
			int32_t gy = chunkY0 + y;
			int phase;

			if(gy - col->surf < DIRT_BAND_DEPTH) continue;
			phase = (gy + wobble) & (DIRT_BAND_PERIOD - 1);
			if(phase >= thickness) continue;
			if(getT(gx, gy) == TILE_STONE) setT(gx, gy, TILE_DIRT);
		}
	}
}

//---
// Decoration and vegetation
//---

static bool inSpans(const Span *spans, int n, int32_t gx)
{
	for(int i = 0; i < n; i++) if(gx >= spans[i].x0 && gx <= spans[i].x1) return true;
	return false;
}

static bool fits2x2(int32_t x, int32_t y)
{
	if(!inChunk(x, y) || !inChunk(x + 1, y + 2)) return false;
	for(int dy = 0; dy < 2; dy++)
		for(int dx = 0; dx < 2; dx++)
			if(getT(x + dx, y + dy) != TILE_NOTHING) return false;
	return isSolid(getT(x, y + 2)) && isSolid(getT(x + 1, y + 2));
}

static void put2x2(int32_t x, int32_t y, uint8_t l, uint8_t r)
{
	setT(x, y, l); setT(x + 1, y, r);
	setT(x, y + 1, l); setT(x + 1, y + 1, r);
}

static void drawUndergroundDecoration(void)
{
//	Underground jungle: mud exposed to air grows jungle grass
	for(int y = 0; y < CS; y++)
	{
		for(int x = 0; x < CS; x++)
		{
			int32_t gx = chunkX0 + x, gy = chunkY0 + y;
			if(getT(gx, gy) != TILE_MUD) continue;
			if((x > 0 && getT(gx - 1, gy) == TILE_NOTHING)
			|| (x < CS - 1 && getT(gx + 1, gy) == TILE_NOTHING)
			|| (y > 0 && getT(gx, gy - 1) == TILE_NOTHING)
			|| (y < CS - 1 && getT(gx, gy + 1) == TILE_NOTHING))
				setT(gx, gy, TILE_GRASS_JUNGLE);
		}
	}

	for(int y = 0; y < CS; y++)
	{
		for(int x = 0; x < CS; x++)
		{
			int32_t gx = chunkX0 + x, gy = chunkY0 + y;
			int depth = gy - colAt(gx)->surf;
			uint32_t h;

			if(depth < 8 || getT(gx, gy) != TILE_NOTHING) continue;
			h = hash2(gx, gy, SALT_GEM);

//			Pots and life crystals on cave floors
			if(x < CS - 1 && y < CS - 2)
			{
				if(depth > 40 && h % 400 == 0 && fits2x2(gx, gy))
				{
					put2x2(gx, gy, TILE_CRYST_L, TILE_CRYST_R);
					continue;
				}
				if(h % 40 == 1 && fits2x2(gx, gy))
				{
					put2x2(gx, gy, TILE_POT_L, TILE_POT_R);
					continue;
				}
			}

//			Gems deep down, resting on stone
			if(gy > 60 && (h >> 12) % 13 == 0)
			{
				if((y < CS - 1 && getT(gx, gy + 1) == TILE_STONE)
				|| (x > 0 && getT(gx - 1, gy) == TILE_STONE)
				|| (x < CS - 1 && getT(gx + 1, gy) == TILE_STONE))
				{
					setT(gx, gy, TILE_AMETHYST + (h >> 20) % 6);
					continue;
				}
			}

//			Cobwebs under cave ceilings
			if(depth > 14 && y > 0 && isSolid(getT(gx, gy - 1)) && (h >> 8) % 14 == 0)
			{
				setT(gx, gy, TILE_COBWEB);
				if(y < CS - 1 && getT(gx, gy + 1) == TILE_NOTHING && (h & 1)) setT(gx, gy + 1, TILE_COBWEB);
				continue;
			}

//			Jungle plants in underground jungle
			if(y < CS - 1 && getT(gx, gy + 1) == TILE_GRASS_JUNGLE && (h >> 4) % 3 == 0)
			{
				setT(gx, gy, TILE_PLANT);
			}
		}
	}
}

/* Pure: does column gx have a grassy, dry, uncarved surface tile? */
static bool grassyGround(const Column *col)
{
	return (col->flags & COL_GRASS) && (col->flags & COL_DRY);
}

static int treeHeight(int32_t gx, const Column *col)
{
	bool tall = (col->flags & COL_TALL_TREES) != 0;
//	A tall forest needs room for its crowns, a normal one is packed as tightly
//	as the screen allows: one tree every three tiles instead of every five
	int spacing = tall ? 4 : (col->biome == BIOME_FOREST ? 3 : 5);
	int32_t cell = floorDiv(gx, spacing);
	uint32_t h = hash1(cell, SALT_TREE);
	int density;

	if(gx != cell * spacing + 1 + (int32_t)(h % (spacing - 1))) return 0;
	switch(col->biome)
	{
		case BIOME_FOREST: density = tall ? 65 : 70; break;
		case BIOME_JUNGLE: density = 85; break;
		case BIOME_SWAMP: density = 35; break;
		case BIOME_PLAINS: density = 10; break;
		case BIOME_MOUNTAINS: density = 15; break;
		default: return 0;
	}
	if((int)((h >> 8) % 100) >= density) return 0;
	if(!grassyGround(col) || (!legacy && iabs(gx) <= CLEARING + 1)) return 0;
	if(inSpans(lakeSpans, numLakeSpans, gx) || inSpans(houseSpans, numHouseSpans, gx)) return 0;

	switch(col->biome)
	{
		case BIOME_JUNGLE: return 10 + (h >> 16) % 9;
//		The screen is 64 pixels tall and a tile is 8 pixels, so eight tiles is the
//		whole screen: normal trees have to stay well below that. The tall variant
//		is the one that deliberately towers over the view.
		case BIOME_FOREST: return tall ? 9 + (h >> 16) % 7 : 3 + (h >> 16) % 4;
		default: return 3 + (h >> 16) % 4;
	}
}

static void drawVegetation(void)
{
	int32_t x1 = chunkX0 + CS - 1, y1 = chunkY0 + CS - 1;

//	Trees: trunk, a treetop tile (drawn as a big sprite) and roots
	for(int32_t gx = chunkX0 - 1; gx <= x1 + 1; gx++)
	{
		Column *col = colAt(gx);
		int height = treeHeight(gx, col);
		int32_t s = col->surf;
		uint32_t h;

		if(!height) continue;
		if(s - height - 1 > y1 || s - 1 < chunkY0) continue;
		h = hash1(gx, SALT_TREE + 1);
		for(int i = 1; i <= height; i++)
		{
			if(inChunk(gx, s - i) && getT(gx, s - i) == TILE_NOTHING) setT(gx, s - i, TILE_TRUNK);
		}
		if(inChunk(gx, s - height - 1) && getT(gx, s - height - 1) == TILE_NOTHING) setT(gx, s - height - 1, TILE_LEAVES);
		if((h & 3) != 0 && colAt(gx - 1)->surf == s && grassyGround(colAt(gx - 1))
		&& inChunk(gx - 1, s - 1) && getT(gx - 1, s - 1) == TILE_NOTHING) setT(gx - 1, s - 1, TILE_ROOT_L);
		if((h & 12) != 0 && colAt(gx + 1)->surf == s && grassyGround(colAt(gx + 1))
		&& inChunk(gx + 1, s - 1) && getT(gx + 1, s - 1) == TILE_NOTHING) setT(gx + 1, s - 1, TILE_ROOT_R);
	}

//	Cacti
	for(int32_t gx = chunkX0 - 1; gx <= x1 + 1; gx++)
	{
		Column *col = colAt(gx);
		int32_t cell = floorDiv(gx, 7);
		uint32_t h = hash1(cell, SALT_CACTUS);
		int32_t s = col->surf;
		int height;
		int lastBranch = 0;

		if(col->biome != BIOME_DESERT || !(col->flags & COL_DRY)) continue;
		if(gx != cell * 7 + 2 + (int32_t)(h % 3) || (h >> 8) % 100 >= 45) continue;
		if(inSpans(lakeSpans, numLakeSpans, gx)) continue;
		height = 3 + (h >> 16) % 5;
		for(int i = 1; i <= height; i++)
		{
			int32_t gy = s - i;
			uint32_t b = hash2(gx, i, SALT_CACTUS);
			put(gx, gy, TILE_CACTUS);
			if(i > 1 && i < height)
			{
				if(b % 4 == 0 && lastBranch != -1) { put(gx - 1, gy, TILE_CACTUS_BRANCH); lastBranch = -1; }
				else if(b % 4 == 1 && lastBranch != 1) { put(gx + 1, gy, TILE_CACTUS_BRANCH); lastBranch = 1; }
				else lastBranch = 0;
			}
		}
	}

//	Plants and mushrooms on grass
	for(int32_t gx = chunkX0; gx <= x1; gx++)
	{
		Column *col = colAt(gx);
		int32_t gy = col->surf - 1;
		uint32_t h;

		if(!legacy && iabs(gx) <= CLEARING) continue;
		if(!grassyGround(col) || !inChunk(gx, gy) || getT(gx, gy) != TILE_NOTHING) continue;
		if(inSpans(lakeSpans, numLakeSpans, gx) || inSpans(houseSpans, numHouseSpans, gx)) continue;
		h = hash1(gx, SALT_PLANT);
		if(h % 4 == 0) continue;
		setT(gx, gy, (h >> 8) % 8 == 0 ? TILE_MUSHROOM : TILE_PLANT);
	}

//	Vines hanging from grass ceilings (overhangs, cave mouths, jungle caves)
	for(int y = 0; y < CS - 1; y++)
	{
		for(int x = 0; x < CS; x++)
		{
			int32_t gx = chunkX0 + x, gy = chunkY0 + y;
			uint8_t t = getT(gx, gy);
			uint32_t h;
			int len;

			if((t != TILE_GRASS && t != TILE_GRASS_JUNGLE) || getT(gx, gy + 1) != TILE_NOTHING) continue;
			h = hash2(gx, gy, SALT_VINE);
			if(h % 3 == 0 || (t == TILE_GRASS && h % 3 == 1)) continue;
			len = 2 + (h >> 8) % 8;
			for(int i = 1; i <= len && y + i < CS && getT(gx, gy + i) == TILE_NOTHING; i++) setT(gx, gy + i, TILE_VINE);
		}
	}
}

//---
// Chunk generation
//---

static void buildLegacyColumns(void)
{
	Climate cl;
	int surf, biome;

	for(int i = 0; i < NUM_COLS; i++)
	{
		int32_t gx = chunkX0 + i - COL_MARGIN;
		Column *col = &cols[i];

		evalColumn(gx, &surf, &biome, &cl);
		col->surf = surf;
		col->biome = biome;
		col->flags = surf <= SEA_LEVEL ? COL_DRY : 0;
//		High weirdness turns a forest into the tall tree variant. The climate is
//		already computed here, and weirdness is a slow 128 tile noise, so the two
//		forests come out as coherent patches rather than noise.
		if(biome == BIOME_FOREST && cl.w > 900) col->flags |= COL_TALL_TREES;
		col->jungle = surf <= SEA_LEVEL ? clampQ11(imin(cl.t - 250, cl.h - 450) * 2) : -2048;
		col->dirtDepth = 4 + (fbm1(gx, 4, 2, SALT_DIRT) >> 8);	// 4..19 rows of soil
	}

	for(int i = 0; i < NUM_COLS; i++)
	{
		Column *col = &cols[i];
		int protect = INT16_MIN;
		int steep;

//		Near water, caves must stay a few tiles below the water's floor
		for(int k = -PROTECT_RADIUS; k <= PROTECT_RADIUS; k++)
		{
			int j = i + k;
			if(j < 0 || j >= NUM_COLS) continue;
			if(cols[j].surf > SEA_LEVEL) protect = imax(protect, cols[j].surf + 8);
		}
		col->protectY = protect;

		steep = (i > 0 && i < NUM_COLS - 1) ? iabs(cols[i + 1].surf - cols[i - 1].surf) : 0;
		if(col->biome == BIOME_MOUNTAINS && (steep >= 4 || col->surf < SEA_LEVEL - 48)) col->flags |= COL_STONE_TOP;

		if((col->flags & COL_DRY) && !(col->flags & COL_STONE_TOP))
		{
			switch(col->biome)
			{
				case BIOME_PLAINS: case BIOME_FOREST: case BIOME_JUNGLE:
				case BIOME_SWAMP: case BIOME_MOUNTAINS:
//					A spaghetti cave entrance may have removed the surface tile
					if(col->surf >= col->protectY && noiseCaveAt(chunkX0 + i - COL_MARGIN, col->surf, 0)) break;
					col->flags |= COL_GRASS;
					break;
				default:
					break;
			}
		}
	}
}

static void buildColumns(void)
{
	if(legacy) { buildLegacyColumns(); return; }
	int mouth = entrance(floorDiv(chunkX0, 128));
	int region = floorDiv(chunkX0 + HALF_LAND, LAND_WIDTH);
	int centre = region * LAND_WIDTH + ((hash1(region, LAND) & 1) ? 1 : -1) * jungleCenter(region);
	for(int i = 0; i < NUM_COLS; i++)
	{
		int x = chunkX0 + i - COL_MARGIN, biome;
		Column *c = &cols[i];
		c->surf = landColumn(x, &biome);
		c->jungle = 108 - iabs(x - centre);
		c->biome = biome;
		c->flags = c->surf <= SEA_LEVEL ? COL_DRY : 0;
		if(biome == BIOME_FOREST && vnoise1(x, 5, THICKET + 100) > 3100)
			c->flags |= COL_TALL_TREES;
		if(biome != BIOME_BEACH && biome != BIOME_DESERT && biome != BIOME_OCEAN)
			c->flags |= COL_GRASS;
		if(mouth != INT32_MIN && iabs(x - mouth) <= 3)
		{
			c->flags &= ~COL_GRASS;
			c->flags |= COL_MOUTH;
		}
		/* Rock has its own datum; steep hills contain more soil. */
		int rockY = 4 + (vnoise1(x, 5, ROCK) >> 8) + (vnoise1(x, 3, ROCK+1) >> 10);
		c->dirtDepth = biome == BIOME_DESERT ? 10 : imax(8, rockY - c->surf);
		c->protectY = iabs(x) <= CLEARING ? c->surf + 10 : INT16_MIN;
	}
}

static uint8_t surfaceTile(const Column *col, int32_t gx, int32_t gy)
{
	int d = gy - col->surf;

	if(d < 0) return gy >= SEA_LEVEL ? TILE_WATER : TILE_NOTHING;

	if(!(col->flags & COL_DRY))
	{
//		Sea, river and lake beds
		if(d < 4)
		{
			if(col->biome == BIOME_SWAMP || col->biome == BIOME_JUNGLE) return TILE_MUD;
			return (hash2(gx >> 2, gy, SALT_FLOOR) & 7) == 0 ? TILE_CLAY : TILE_SAND;
		}
		if(d < 7) return TILE_DIRT;
		return TILE_STONE;
	}

	switch(col->biome)
	{
		case BIOME_OCEAN:
		case BIOME_BEACH:
			if(d < 5) return TILE_SAND;
			break;

		case BIOME_DESERT:
			if(d < 5 + col->dirtDepth / 2) return TILE_SAND;
			if(d < 8 + col->dirtDepth / 2) return TILE_CLAY;
			break;

		case BIOME_JUNGLE:
			if(d == 0) return TILE_GRASS_JUNGLE;
			if(d < 10) return TILE_MUD;
			break;

		case BIOME_SWAMP:
			if(d == 0) return TILE_GRASS;
			if(d < 5) return TILE_MUD;
			if(d < 7) return TILE_DIRT;
			break;

		case BIOME_MOUNTAINS:
			if(!legacy) return d == 0 ? TILE_GRASS : (d < 5 ? TILE_DIRT : TILE_STONE);
			if(col->flags & COL_STONE_TOP) break;
			if(d == 0) return TILE_GRASS;
			if(d < 3) return TILE_DIRT;
			break;

		default:
			if(d == 0) return TILE_GRASS;
			if(d < col->dirtDepth) return TILE_DIRT;
			break;
	}
	return TILE_STONE;
}

/* naturalWall
The natural (unsafe) background wall behind a tile of the untouched terrain,
chosen before caves are carved so that caves keep the wall of the rock they
were dug out of.

Terraria wiki (Background walls, Notes): Dirt Walls cover the background of
the Underground layer and appear in caves and under surface overhangs, while
the Cavern layer below is mostly bare biome background. Mud Walls generate in
the Jungle, Jungle Walls in the Underground Jungle. Cave Walls are found "in
the Underground and Cavern layers" (wiki, Cave Walls), so the cavern layer
keeps patches of them, placed with one of the cave noise fields. */
static uint8_t naturalWall(const Column *col, int d, uint8_t tile, bool undergroundJungle, int patchNoise)
{
	if(d < WG_WALL_TOP_DEPTH) return WALL_NONE;
	if(undergroundJungle) return WALL_JUNGLE_NATURAL;
	if(d >= WG_CAVERN_DEPTH)
		return (patchNoise > 1300 && tile == TILE_STONE) ? WALL_STONE_NATURAL : WALL_NONE;

	switch(tile)
	{
		case TILE_MUD:
		case TILE_GRASS_JUNGLE:
			return WALL_MUD_NATURAL;

		case TILE_DIRT:
		case TILE_GRASS:
		case TILE_CLAY:
			return WALL_DIRT_NATURAL;

		case TILE_SAND:
//			Falling sand layers of deserts and beaches stay bare (approximation:
//			Terraria uses sandstone/hardened sand walls in the Underground Desert)
			return WALL_NONE;

		case TILE_STONE:
			return col->biome == BIOME_JUNGLE ? WALL_MUD_NATURAL : WALL_STONE_NATURAL;

		default:
			return WALL_NONE;
	}
}

/* Coarse fields only choose material. Open space is always carved by
   runners, leaving the original natural wall behind. */
static void drawStrata(void)
{
	for(int j = 0; j < GRID; j++)
	for(int i = 0; i < GRID; i++)
	{
		int x = chunkX0 + 4*i, y = chunkY0 + 4*j;
		grid[0][j][i] = pnoise2(x, y*2, 4, POCKET);
		grid[1][j][i] = pnoise2(x, y, 5, ROOTS);
	}
	for(int x = 0; x < CS; x++)
	{
		int gx = chunkX0 + x;
		Column *c = colAt(gx);
		for(int y = imax(0, c->surf - chunkY0); y < CS; y++)
		{
			int gy = chunkY0 + y, d = gy - c->surf;
			int i = x >> 2, j = y >> 2, f[2];
			for(int k = 0; k < 2; k++)
				f[k] = lerpCell(grid[k][j][i], grid[k][j][i+1], grid[k][j+1][i], grid[k][j+1][i+1], x&3, y&3);
			uint8_t t = getT(gx, gy);
			/* Widen and erode the root mass, then taper it with depth. */
			int roots = c->jungle + (f[1] >> 6) + imin(14, d / 2) - 2 * imax(0, gy - 81);
			bool jungle = d >= 6 && roots > 0 && gy < 134 + (f[0] >> 6);
			if(jungle) t = f[0] > 1700 ? TILE_STONE : TILE_MUD;
			else if(d >= 3 && t == TILE_DIRT && f[0] > 1000) t = TILE_STONE;
			else if(d >= 5 && t == TILE_STONE && f[0] < (gy < 40 ? -950 : -1750)) t = TILE_DIRT;
			setT(gx, gy, t);
			setW(gx, gy, naturalWall(c, d, t, jungle, f[1]));
		}
	}
}

/* Compact tapering TileRunner-like veins. Maximum reach is 9 tiles; each
   attempt has its own seed so rejected origins never shift later veins. */
static void drawLodes(int cx, int cy)
{
	for(int j = cy - 1; j <= cy + 1; j++)
	for(int i = cx - 1; i <= cx + 1; i++)
	for(int k = 0; k < 6; k++)
	{
		Rng r = rngAt(i, j, LODE + k);
		int x = i * CS + rngInt(&r, CS), y = j * CS + rngInt(&r, CS);
		if(x < chunkX0 - 9 || x >= chunkX0 + CS + 9 || y < chunkY0 - 9 || y >= chunkY0 + CS + 9) continue;
		int kind = rngInt(&r, 10);
		uint8_t ore = y < 20 && kind >= 8 ? TILE_CLAY :
			kind < (y < 10 ? 1 : y < 60 ? 4 : 6) ? TILE_IRON_ORE :
			(kind & 1) ? TILE_TIN_ORE : TILE_COPPER_ORE;
		int len = rngRange(&r, 3, 7), dir = rngInt(&r, 2) ? 1 : -1;
		for(int step = 0; step < len; step++)
		{
			int radius = (step == 1 && len >= 5) ? 2 : (step + 1 < len);
			for(int dx = -radius; dx <= radius; dx++)
			for(int dy = -radius; dy <= radius; dy++)
			{
				int gx = x + dx, gy = y + dy;
				if(!inChunk(gx, gy) || iabs(dx) + iabs(dy) > radius) continue;
				if((dx || dy) && (hash2(gx, gy, LODE + 7) & 3) == 0) continue;
				if(gy < colAt(gx)->surf + 4) continue;
				uint8_t t = getT(gx, gy);
				if(t == TILE_STONE || t == TILE_DIRT || t == TILE_MUD) setT(gx, gy, ore);
			}
			x += dir * rngInt(&r, 2);
			y += rngRange(&r, -1, 1);
		}
	}
}

void wgGenerateChunk(int cx, int cy, uint8_t *out, int stride, uint8_t *walls, int wStride)
{
	int32_t minSurf = INT32_MAX;
	bool underground;

	chunkOut = out;
	wallOut = walls;
	chunkStride = stride;
	wallStride = wStride;
	for(int y = 0; y < CS; y++) memset(walls + ((y * wStride) >> 1), 0, CS / 2);
	chunkX0 = cx * CS;
	chunkY0 = cy * CS;
	numLakeSpans = numHouseSpans = 0;

	buildColumns();
	for(int i = 0; i < NUM_COLS; i++) minSurf = imin(minSurf, cols[i].surf);

//	1-3. Terrain, water and surface rules
	for(int y = 0; y < CS; y++)
	{
		for(int x = 0; x < CS; x++)
		{
			int32_t gx = chunkX0 + x;
			setT(gx, chunkY0 + y, surfaceTile(colAt(gx), gx, chunkY0 + y));
		}
	}

//	Islands are independent of the ground and its vegetation cutoff.
	if(!legacy) drawIslands();
	if(chunkY0 + CS - 1 < minSurf - 26) return;

	underground = chunkY0 + CS - 1 >= minSurf;

//	4. Natural walls, underground jungle and cave carving
	if(underground && !legacy)
	{
		drawStrata();
		cutEntrances();
		cutCaverns(cx, cy);
	}
	else if(underground)
	{
		for(int j = 0; j < GRID; j++)
		{
			for(int i = 0; i < GRID; i++)
			{
				int16_t f[NUM_FIELDS];
				caveFields(chunkX0 + 4 * i, chunkY0 + 4 * j, f);
				for(int k = 0; k < NUM_FIELDS; k++) grid[k][j][i] = f[k];
			}
		}

		for(int y = 0; y < CS; y++)
		{
			for(int x = 0; x < CS; x++)
			{
				int32_t gx = chunkX0 + x, gy = chunkY0 + y;
				Column *col = colAt(gx);
				int d = gy - col->surf;
				int i = x >> 2, j = y >> 2, fx = x & 3, fy = y & 3;
				int f[NUM_FIELDS];
				uint8_t t;

				if(d < 0) continue;
				t = getT(gx, gy);
				for(int k = 0; k < NUM_FIELDS; k++)
					f[k] = lerpCell(grid[k][j][i], grid[k][j][i + 1], grid[k][j + 1][i], grid[k][j + 1][i + 1], fx, fy);

				bool jungleCave = false;
				if(t == TILE_STONE && d >= 6 && d < 120)
				{
					int jungle = col->jungle + (f[5] >> 1) - imax(0, d - 90) * 60;
					if(jungle > 0)
					{
						setT(gx, gy, t = TILE_MUD);
						jungleCave = true;
					}
				}
				setW(gx, gy, naturalWall(col, d, t, jungleCave, f[3]));

				if(gy >= col->protectY && d >= sandRoof(col) && caveTest(f, d)) setT(gx, gy, TILE_NOTHING);
			}
		}

		carveWorms(cx, cy);
	}

//	5. Lakes
	drawLakes(cx);

//	6. Structures
	drawStructures();

	if(underground)
	{
//		Mineral deposits
		if(legacy)
		{
			drawDirtBands();
			drawOres(cx, cy);
		}
		else drawLodes(cx, cy);
//		9. Underground decoration
		drawUndergroundDecoration();
	}

//	10. Vegetation
	drawVegetation();
}

int wgFindSpawnX(void)
{
	if(!legacy) return 0;
	for(int i = 0; i < 8192; i++)
	{
		int gx = (i & 1) ? -(i >> 1) * 4 : (i >> 1) * 4;
		Climate cl;
		int surf, biome;

		evalColumn(gx, &surf, &biome, &cl);
		if(biome != BIOME_PLAINS && biome != BIOME_FOREST) continue;
		if(surf >= SEA_LEVEL - 2) continue;
//		Stay away from water and cave mouths
		bool ok = true;
		for(int k = -PROTECT_RADIUS; k <= PROTECT_RADIUS && ok; k++)
		{
			if(wgSurfaceY(gx + k) > SEA_LEVEL - 1) ok = false;
		}
		if(!ok || noiseCaveAt(gx, surf, 0)) continue;
		return gx;
	}
	return 0;
}
