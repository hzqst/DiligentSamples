#ifndef __RTXPT_AUTO_EXPOSURE_SHARED_H__
#define __RTXPT_AUTO_EXPOSURE_SHARED_H__

// Exposures are log2 of the linear multiplier tone mapping applies (higher is brighter), not photographic EV100.
// The luminance and its black floor are those of the Sample's metering (ToneMapper/Luminance.psh).
#define RTXPT_AUTO_EXPOSURE_LUMINANCE_WEIGHTS float3(0.299, 0.587, 0.114)
#define RTXPT_AUTO_EXPOSURE_MIN_LUMINANCE     0.0001

// MeterLuminance sums one tile of this many pixels per thread group; Adapt reduces the tiles with one group;
// LocalExposure writes one texel per tile with groups of this many tiles on a side.
#define RTXPT_AUTO_EXPOSURE_TILE_SIZE    16
#define RTXPT_AUTO_EXPOSURE_REDUCE_GROUP 256
#define RTXPT_LOCAL_EXPOSURE_GROUP_SIZE  8

// Local exposure (RTXPTAutoExposure.csh LocalExposure, ToneMapping.ps.hlsli GetLocalExposure). Each tile's mean log2
// luminance is filtered with its neighbours within this many tiles, weighted by a Gaussian of their distance in tiles and
// of their difference in stops, so a bright area stays apart from the dark one beside it. The tile's local exposure moves
// the strength's share of the way from the frame's exposure towards the one that would show the filtered luminance at the
// key, darkening at most RTXPT_LOCAL_EXPOSURE_MAX_DARKEN_EV and brightening at most RTXPT_LOCAL_EXPOSURE_MAX_BRIGHTEN_EV,
// so a black corner is not lifted into a flat gray. Tone mapping blends the four tiles nearest a pixel by their distance
// and by how close their filtered luminance is to the pixel's, a Gaussian of RTXPT_LOCAL_EXPOSURE_UPSAMPLE_SIGMA_EV stops,
// so the exposure of a bright spot does not bleed into its dark surroundings.
#define RTXPT_LOCAL_EXPOSURE_RADIUS_TILES      2
#define RTXPT_LOCAL_EXPOSURE_SPATIAL_SIGMA     1.5
#define RTXPT_LOCAL_EXPOSURE_RANGE_SIGMA_EV    1.0
#define RTXPT_LOCAL_EXPOSURE_MAX_DARKEN_EV     4.0
#define RTXPT_LOCAL_EXPOSURE_MAX_BRIGHTEN_EV   1.0
#define RTXPT_LOCAL_EXPOSURE_UPSAMPLE_SIGMA_EV 1.0
// The weight below which no tile is close enough to a pixel's luminance, and its tiles blend by distance alone.
#define RTXPT_LOCAL_EXPOSURE_MIN_UPSAMPLE_WEIGHT 1.0e-4

// The local exposure texture (RGBA32F, one texel per tile): the filtered mean log2 luminance of the tile, its local
// exposure in stops relative to the frame's, the tile's own mean log2 luminance and 1 when the tile has valid samples.

// The state texture (RGBA32F, RTXPT_AUTO_EXPOSURE_STATE_TEXELS x 1): texel 0 holds the base exposure (without the
// compensation), whether a meter has initialized it since its seed, the target base exposure of that meter and the
// RTXPT_AUTO_EXPOSURE_EVENT_* of the frame; texel 1 the mean log2 luminance and valid samples of the meter, the
// adaptation weight and the exposure the frame used.
#define RTXPT_AUTO_EXPOSURE_STATE_TEXELS 2

#define RTXPT_AUTO_EXPOSURE_EVENT_ADAPTED     0
#define RTXPT_AUTO_EXPOSURE_EVENT_INITIALIZED 1
#define RTXPT_AUTO_EXPOSURE_EVENT_NO_SAMPLES  2
#define RTXPT_AUTO_EXPOSURE_EVENT_TIME_HELD   3

struct RTXPTAutoExposureConstants
{
    float SeedEV;
    float CompensationEV;
    float MinEV;
    float MaxEV;

    float Log2Key;
    float BrightenSeconds;
    float DarkenSeconds;
    float DeltaSeconds;

    // Nonzero: the frame starts from SeedEV, uninitialized, instead of the committed state.
    uint Seed;
    // Nonzero: DeltaSeconds advances the adaptation; zero holds it.
    uint ValidDelta;
    uint Width;
    uint Height;

    uint TilesX;
    uint TileCount;
    // How much the mean favours the centre of the view: 0 weights every pixel alike, 1 by (1 - 2 d)^2 for the distance d
    // of the pixel from the centre in units of the view's width and height, 0 at and beyond the edges' midpoints.
    float CenterWeight;
    // The share of a tile's difference from the frame's exposure that local exposure takes back, 0 for none.
    float LocalStrength;
};

// The sum of the log2 luminances of the valid pixels of a tile and their count, and the sum of those luminances weighted
// by the centre weight of their pixels and of the weights.
struct RTXPTAutoExposureTile
{
    float Sum;
    uint  Count;
    float WeightedSum;
    float WeightSum;
};

#endif // __RTXPT_AUTO_EXPOSURE_SHARED_H__
