#pragma once

/*
----- WORLDGEN -----

Infinite, deterministic world generation for a small sliding window.

The world is an endless grid of CHUNK_SIZE x CHUNK_SIZE chunks. Every chunk is
a pure function of (world seed, chunk coordinates): generating the same chunk
twice always gives the same tiles, so only chunks the player has modified need
to be saved. Anything that crosses a chunk border (trees, caves, lakes,
structures, ore veins) is "pulled": while generating a chunk, the generator
replays every nearby feature origin and draws only the part that falls inside
the chunk.

New worlds use jittered slopes, independent soil/rock layers, coast basins,
forest clearings and paired desert/jungle belts. Bounded runners cut cave
networks and deposit ore. Sky houses, ponds, cabins and vegetation are
replayed from nearby origins. Older saves retain their original generator.

Coordinates are global tile coordinates. Y grows downwards; SEA_LEVEL is the
first row of sea water.

This file has no gint dependency except an optional scratch section, so it can
be compiled on a PC (see util/wgpreview.c).
*/

#include <stdint.h>
#include <stdbool.h>

#define CHUNK_SHIFT 5
#define CHUNK_SIZE (1 << CHUNK_SHIFT)

#define SEA_LEVEL 0

enum Biomes {
	BIOME_OCEAN,
	BIOME_BEACH,
	BIOME_PLAINS,
	BIOME_FOREST,
	BIOME_DESERT,
	BIOME_JUNGLE,
	BIOME_SWAMP,
	BIOME_MOUNTAINS,

	BIOMES_COUNT
};

/* Loot categories returned by wgChestLoot(). Match enum LootTables. */
enum WorldgenLoot {
	WG_LOOT_UNDERGROUND = 0,
	WG_LOOT_SURFACE = 1
};

/* wgSetSeed
Sets the world seed used by every other function.
*/
void wgSetSeed(uint32_t seed);  // New world
void wgLoadSeed(uint32_t seed, bool oldTerrain);
bool wgIsLegacy(void);

uint32_t wgGetSeed(void);

/* wgSurfaceY
Returns the Y coordinate of the first solid tile of the terrain heightmap in
column gx (before caves, lakes and structures). Tiles above it are air, or
water if they are at or below SEA_LEVEL.
*/
int wgSurfaceY(int gx);

/* wgBiome
Returns the surface biome of column gx.
*/
int wgBiome(int gx);

/* wgBiomeName
Returns a printable name for a biome ID.
*/
const char *wgBiomeName(int biome);

/* wgFindSpawnX
Returns the central forest clearing (searches for dry ground on old maps).
*/
int wgFindSpawnX(void);

/* Natural background walls (see naturalWall() in worldgen.c): from this many
   tiles below the surface... */
#define WG_WALL_TOP_DEPTH 2
/* ...down to this depth, where the "cavern layer" starts and the background
   becomes bare (except in the underground jungle). */
#define WG_CAVERN_DEPTH 60

/* wgGenerateChunk
Generates chunk (cx, cy) into out[y * stride + x] for 0 <= x, y < CHUNK_SIZE,
and its natural background walls into the nibble-packed buffer `walls`, whose
rows are wallStride walls wide (see walls.h; wallStride must be even).
*/
void wgGenerateChunk(int cx, int cy, uint8_t *out, int stride, uint8_t *walls, int wallStride);

/* wgChestLoot
Chooses the loot category for a world-generated chest whose top-left tile is
at (gx, gy). Chests are filled lazily the first time they are opened.
*/
int wgChestLoot(int gx, int gy);
