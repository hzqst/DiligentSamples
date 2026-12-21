#ifndef __RTXPT_AUTO_EXPOSURE_SHARED_H__
#define __RTXPT_AUTO_EXPOSURE_SHARED_H__

// Exposures are log2 of the linear multiplier tone mapping applies (higher is brighter), not photographic EV100.
// The luminance and its black floor are those of the Sample's metering (ToneMapper/Luminance.psh).
#define RTXPT_AUTO_EXPOSURE_LUMINANCE_WEIGHTS float3(0.299, 0.587, 0.114)
#define RTXPT_AUTO_EXPOSURE_MIN_LUMINANCE     0.0001

// MeterLuminance sums one tile per thread group. Adapt reduces the tiles with one group.
// The local grid has one slice per stop relative to the key under this frame's uncompensated exposure.
// Keep in sync with RTXPTAutoExposure.cpp. Each RG32F cell holds (sum of weighted log luminance, weight).
#define RTXPT_AUTO_EXPOSURE_TILE_SIZE    16
#define RTXPT_AUTO_EXPOSURE_REDUCE_GROUP 256

#define RTXPT_LOCAL_EXPOSURE_GROUP_SIZE         8
#define RTXPT_LOCAL_EXPOSURE_BINS               16
#define RTXPT_LOCAL_EXPOSURE_MIN_EV             (-5.0)
#define RTXPT_LOCAL_EXPOSURE_RADIUS             2
#define RTXPT_LOCAL_EXPOSURE_SPATIAL_SIGMA      1.5
#define RTXPT_LOCAL_EXPOSURE_RANGE_SIGMA_EV     1.0
#define RTXPT_LOCAL_EXPOSURE_MAX_DARKEN_EV      4.0
#define RTXPT_LOCAL_EXPOSURE_MAX_BRIGHTEN_EV    1.0
#define RTXPT_LOCAL_EXPOSURE_HIGHLIGHT_START_EV 1.0
#define RTXPT_LOCAL_EXPOSURE_HIGHLIGHT_WIDTH_EV 1.0

// Clamp the coordinate only. The end bins still accumulate the actual log luminance of outliers.
float LocalExposureBin(float RelativeEV)
{
    return clamp(RelativeEV - RTXPT_LOCAL_EXPOSURE_MIN_EV, 0.0, float(RTXPT_LOCAL_EXPOSURE_BINS - 1));
}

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
    // Strength of local correction and highlight compression. Zero skips the grid.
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
