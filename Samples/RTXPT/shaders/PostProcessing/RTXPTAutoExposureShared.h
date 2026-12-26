#ifndef __RTXPT_AUTO_EXPOSURE_SHARED_H__
#define __RTXPT_AUTO_EXPOSURE_SHARED_H__

// Exposures are log2 of the linear multiplier tone mapping applies (higher is brighter), not photographic EV100.
// The luminance and its black floor are those of the Sample's metering (ToneMapper/Luminance.psh).
#define RTXPT_AUTO_EXPOSURE_LUMINANCE_WEIGHTS float3(0.299, 0.587, 0.114)
#define RTXPT_AUTO_EXPOSURE_MIN_LUMINANCE     0.0001

// MeterLuminance sums one tile per thread group. Adapt reduces the tiles with one group.
// Keep in sync with RTXPTAutoExposure.cpp.
#define RTXPT_AUTO_EXPOSURE_TILE_SIZE    16
#define RTXPT_AUTO_EXPOSURE_REDUCE_GROUP 256

// Adapt averages the linear luminance of a noisy HDR in blocks of this many tiles along X and Y before it takes their
// log2 (RTXPTAutoExposureConstants::NoisyHDR), and lets the mean log2 luminance of its pixels lie at most
// RTXPT_AUTO_EXPOSURE_MAX_PIXEL_LOG_GAP below that of the blocks. Converged images stay within that gap (about 0.3 in
// hl_c01_a1), while the black pixels of a few paths widen it to many stops.
// Keep both in sync with ExposureTestSupport.cpp of the render backend.
#define RTXPT_AUTO_EXPOSURE_BLOCK_TILES       2
#define RTXPT_AUTO_EXPOSURE_MAX_PIXEL_LOG_GAP 0.5

// Local exposure (RTXPTAutoExposure.csh BuildLocalGrid and BlurLocal*, ToneMapping.ps.hlsli GetLocalExposure).
// The bilateral grid (RG32F, one cell per tile and bin) holds the sum of the log2 luminances splatted into a cell and
// the sum of their weights. Bin b is the log2 luminance RTXPT_LOCAL_EXPOSURE_MIN_EV + b stops from the key under the
// frame's exposure without its compensation, and a pixel splats into its two nearest bins. BuildLocalGrid runs one
// thread per bin in each row of a tile, so the bin count equals the tile size. The blur passes run groups of
// RTXPT_LOCAL_EXPOSURE_GROUP_SIZE x RTXPT_LOCAL_EXPOSURE_GROUP_SIZE cells and convolve each axis within
// RTXPT_LOCAL_EXPOSURE_RADIUS cells with a Gaussian of RTXPT_LOCAL_EXPOSURE_SPATIAL_SIGMA tiles on X and Y and of
// RTXPT_LOCAL_EXPOSURE_RANGE_SIGMA_EV bins (stops) on the bins. Tone mapping moves a pixel the strength's share of the
// way towards the key from the mean of its cell, then compresses by the same share the first
// RTXPT_LOCAL_EXPOSURE_HIGHLIGHT_WIDTH_EV stops of what remains above RTXPT_LOCAL_EXPOSURE_HIGHLIGHT_START_EV, darkening
// at most RTXPT_LOCAL_EXPOSURE_MAX_DARKEN_EV and brightening at most RTXPT_LOCAL_EXPOSURE_MAX_BRIGHTEN_EV in total.
// Keep in sync with RTXPTAutoExposure.cpp.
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

#if RTXPT_LOCAL_EXPOSURE_BINS != RTXPT_AUTO_EXPOSURE_TILE_SIZE
#    error BuildLocalGrid assigns one bin per thread in a row of a tile
#endif

// The bin coordinate of a log2 luminance RelativeEV stops from the key. Only the coordinate is clamped: the end bins
// still accumulate the actual log luminance of outliers.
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

    // Which mean log2 luminance Adapt uses for a noisy HDR: 1 that of the pixels, limited by
    // RTXPT_AUTO_EXPOSURE_MAX_PIXEL_LOG_GAP, 0 that of the mean luminance of each block of
    // RTXPT_AUTO_EXPOSURE_BLOCK_TILES x RTXPT_AUTO_EXPOSURE_BLOCK_TILES tiles, and values between blend the two.
    float PixelLogWeight;
    // Whether the HDR has the noise of path tracing. Without it Adapt uses the pixels alone.
    uint  NoisyHDR;
    float Padding0;
    float Padding1;
};

// The sum of the log2 luminances of the valid pixels of a tile and their count, and the sum of those luminances weighted
// by the centre weight of their pixels and of the weights; then the sum of their linear luminances, alone and weighted.
struct RTXPTAutoExposureTile
{
    float Sum;
    uint  Count;
    float WeightedSum;
    float WeightSum;
    float LinearSum;
    float WeightedLinearSum;
};

#endif // __RTXPT_AUTO_EXPOSURE_SHARED_H__
