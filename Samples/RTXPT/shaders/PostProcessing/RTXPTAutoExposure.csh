// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#ifndef VK_IMAGE_FORMAT
#    define VK_IMAGE_FORMAT(format)
#endif

#include "RTXPTAutoExposureShared.h"

cbuffer g_AutoExposureConstants
{
    RTXPTAutoExposureConstants g_Const;
};

Texture2D<float4>                               t_HDR;
Texture2D<float4>                               t_Committed;
StructuredBuffer<RTXPTAutoExposureTile>         t_Tiles;
RWStructuredBuffer<RTXPTAutoExposureTile>       u_Tiles;
VK_IMAGE_FORMAT("rgba32f") RWTexture2D<float4> u_Pending;
VK_IMAGE_FORMAT("r32f") RWTexture2D<float>     u_Used;
Texture3D<float2>                              t_Local;
VK_IMAGE_FORMAT("rg32f") RWTexture3D<float2>  u_Local;

groupshared float s_Sums[RTXPT_AUTO_EXPOSURE_REDUCE_GROUP];
groupshared uint  s_Counts[RTXPT_AUTO_EXPOSURE_REDUCE_GROUP];
groupshared float s_WeightedSums[RTXPT_AUTO_EXPOSURE_REDUCE_GROUP];
groupshared float s_WeightSums[RTXPT_AUTO_EXPOSURE_REDUCE_GROUP];

// The base exposure the frame starts from: the seed, or the committed state.
float GetStartBase()
{
    return g_Const.Seed != 0 ? g_Const.SeedEV : t_Committed.Load(int3(0, 0, 0)).x;
}

// The exposure the frame uses: the base with the compensation, within the limits of the final exposure.
float GetUsedEV(float Base)
{
    return clamp(Base + g_Const.CompensationEV, g_Const.MinEV, g_Const.MaxEV);
}

// Whether every component is finite: an exponent of all ones is an infinity or a NaN.
bool IsFiniteColor(float3 Color)
{
    const uint3 ExponentMask = 0x7F800000u;
    return all((asuint(Color) & ExponentMask) != ExponentMask);
}

// Sums the members of Tile of the group's threads into thread 0 (Index 0) of s_Sums, s_Counts, s_WeightedSums and
// s_WeightSums.
void ReduceGroup(uint Index, RTXPTAutoExposureTile Tile)
{
    s_Sums[Index]         = Tile.Sum;
    s_Counts[Index]       = Tile.Count;
    s_WeightedSums[Index] = Tile.WeightedSum;
    s_WeightSums[Index]   = Tile.WeightSum;
    GroupMemoryBarrierWithGroupSync();
    for (uint Stride = RTXPT_AUTO_EXPOSURE_REDUCE_GROUP / 2; Stride > 0; Stride /= 2)
    {
        if (Index < Stride)
        {
            s_Sums[Index] += s_Sums[Index + Stride];
            s_Counts[Index] += s_Counts[Index + Stride];
            s_WeightedSums[Index] += s_WeightedSums[Index + Stride];
            s_WeightSums[Index] += s_WeightSums[Index + Stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

// A tile with nothing summed yet.
RTXPTAutoExposureTile MakeEmptyTile()
{
    RTXPTAutoExposureTile Tile;
    Tile.Sum         = 0;
    Tile.Count       = 0;
    Tile.WeightedSum = 0;
    Tile.WeightSum   = 0;
    return Tile;
}

// The weight of Pixel of the Width x Height view in the mean (RTXPTAutoExposureConstants::CenterWeight).
float GetCenterWeight(uint2 Pixel)
{
    const float2 UV       = (float2(Pixel) + 0.5) / float2(g_Const.Width, g_Const.Height);
    const float  Falloff  = saturate(1.0 - 2.0 * distance(UV, float2(0.5, 0.5)));
    const float  Centered = Falloff * Falloff;
    return lerp(1.0, Centered, g_Const.CenterWeight);
}

// The exposure, in stops, the frame shows its scene with before the compensation: the base it starts from within the
// limits less the compensation, as GetUsedEV applies them.
float GetUsedBase()
{
    return GetUsedEV(GetStartBase()) - g_Const.CompensationEV;
}

// Writes the exposure the frame uses, before anything reads it: ray reconstruction and tone mapping.
[numthreads(1, 1, 1)]
void BeginFrame()
{
    u_Used[uint2(0, 0)] = exp2(GetUsedEV(GetStartBase()));
}

// Sums the log2 luminance of the valid pixels of one tile of the Width x Height top left of t_HDR, alone and weighted by
// GetCenterWeight. A pixel with an infinite or NaN component is left out; a negative or black luminance counts as
// RTXPT_AUTO_EXPOSURE_MIN_LUMINANCE.
[numthreads(RTXPT_AUTO_EXPOSURE_TILE_SIZE, RTXPT_AUTO_EXPOSURE_TILE_SIZE, 1)]
void MeterLuminance(uint3 Tile : SV_GroupID, uint3 Pixel : SV_DispatchThreadID, uint Index : SV_GroupIndex)
{
    RTXPTAutoExposureTile Sample = MakeEmptyTile();
    if (Pixel.x < g_Const.Width && Pixel.y < g_Const.Height)
    {
        const float3 Color = t_HDR.Load(int3(Pixel.xy, 0)).rgb;
        if (IsFiniteColor(Color))
        {
            const float Weight = GetCenterWeight(Pixel.xy);
            Sample.Sum         = log2(max(dot(Color, RTXPT_AUTO_EXPOSURE_LUMINANCE_WEIGHTS), RTXPT_AUTO_EXPOSURE_MIN_LUMINANCE));
            Sample.Count       = 1;
            Sample.WeightedSum = Weight * Sample.Sum;
            Sample.WeightSum   = Weight;
        }
    }
    ReduceGroup(Index, Sample);
    if (Index == 0)
    {
        RTXPTAutoExposureTile Result;
        Result.Sum                                = s_Sums[0];
        Result.Count                              = s_Counts[0];
        Result.WeightedSum                        = s_WeightedSums[0];
        Result.WeightSum                          = s_WeightSums[0];
        u_Tiles[Tile.y * g_Const.TilesX + Tile.x] = Result;
    }
}

// Reduces the tiles to the mean log2 luminance, weighted by GetCenterWeight, and writes the pending state
// (RTXPTAutoExposureShared.h). Valid samples whose weights are all 0 (only at the corners of a view metered at full
// centre weight) count alike instead. The base starts within the limits less the compensation, so it never accumulates
// beyond them. Without valid samples it holds, and an initialization waits for the first frame with some. The first
// valid meter after a seed sets the base to its target; later ones move it towards the target by
// 1 - exp(-DeltaSeconds / tau), tau the brighten time constant when the target is brighter and the darken one otherwise,
// a 0 reaching it at once and an invalid delta holding.
[numthreads(RTXPT_AUTO_EXPOSURE_REDUCE_GROUP, 1, 1)]
void Adapt(uint Index : SV_GroupIndex)
{
    RTXPTAutoExposureTile Total = MakeEmptyTile();
    for (uint I = Index; I < g_Const.TileCount; I += RTXPT_AUTO_EXPOSURE_REDUCE_GROUP)
    {
        const RTXPTAutoExposureTile Tile = t_Tiles[I];
        Total.Sum += Tile.Sum;
        Total.Count += Tile.Count;
        Total.WeightedSum += Tile.WeightedSum;
        Total.WeightSum += Tile.WeightSum;
    }
    ReduceGroup(Index, Total);
    if (Index != 0)
        return;

    const float4 Committed   = t_Committed.Load(int3(0, 0, 0));
    const float  Base        = GetStartBase();
    const bool   Initialized = g_Const.Seed == 0 && Committed.y != 0;
    const float  Low         = g_Const.MinEV - g_Const.CompensationEV;
    const float  High        = g_Const.MaxEV - g_Const.CompensationEV;
    const float  Start       = clamp(Base, Low, High);
    const uint   Samples     = s_Counts[0];

    float Next     = Start;
    float Target   = 0;
    float MeanLog  = 0;
    float Alpha    = 0;
    bool  BaseSet  = Initialized;
    uint  Event    = RTXPT_AUTO_EXPOSURE_EVENT_NO_SAMPLES;
    if (Samples != 0)
    {
        const bool bWeighted = s_WeightSums[0] > 0;
        MeanLog              = bWeighted ? s_WeightedSums[0] / s_WeightSums[0] : s_Sums[0] / float(Samples);
        Target  = clamp(g_Const.Log2Key - MeanLog, Low, High);
        if (!Initialized)
        {
            Next    = Target;
            Alpha   = 1;
            BaseSet = true;
            Event   = RTXPT_AUTO_EXPOSURE_EVENT_INITIALIZED;
        }
        else
        {
            const float Tau = Target > Start ? g_Const.BrightenSeconds : g_Const.DarkenSeconds;
            if (g_Const.ValidDelta == 0)
                Alpha = 0;
            else if (Tau == 0)
                Alpha = 1;
            else
                Alpha = 1 - exp(-g_Const.DeltaSeconds / Tau);
            Next  = clamp(Start + Alpha * (Target - Start), Low, High);
            Event = g_Const.ValidDelta != 0 ? RTXPT_AUTO_EXPOSURE_EVENT_ADAPTED : RTXPT_AUTO_EXPOSURE_EVENT_TIME_HELD;
        }
    }
    u_Pending[uint2(0, 0)] = float4(Next, BaseSet ? 1 : 0, Target, float(Event));
    u_Pending[uint2(1, 0)] = float4(MeanLog, float(Samples), Alpha, GetUsedEV(Base));
}

// The bin coordinate of a pixel without a valid sample: a full bin below the first, where no bin's weight reaches it.
#define RTXPT_LOCAL_EXPOSURE_INVALID_BIN (-1.0)

// The weight with which a sample at bin coordinate BinCoord splats into bin Bin: 1 at the bin, 0 a bin away or farther.
float GetLocalBinWeight(float BinCoord, uint Bin)
{
    return saturate(1.0 - abs(BinCoord - float(Bin)));
}

// Splats the tile of one group into its column of the grid (RTXPTAutoExposureShared.h): one thread per source pixel,
// then one per (row, bin). Reduces in shared memory so no floating point atomic support is needed.
// s_LocalSamples holds (log2 luminance, bin coordinate) per pixel.
groupshared float2 s_LocalSamples[RTXPT_AUTO_EXPOSURE_TILE_SIZE][RTXPT_AUTO_EXPOSURE_TILE_SIZE];
groupshared float2 s_LocalRows[RTXPT_AUTO_EXPOSURE_TILE_SIZE][RTXPT_LOCAL_EXPOSURE_BINS];

[numthreads(RTXPT_AUTO_EXPOSURE_TILE_SIZE, RTXPT_AUTO_EXPOSURE_TILE_SIZE, 1)]
void BuildLocalGrid(uint3 Tile : SV_GroupID, uint3 Pixel : SV_DispatchThreadID, uint3 Thread : SV_GroupThreadID)
{
    float2 Sample = float2(0, RTXPT_LOCAL_EXPOSURE_INVALID_BIN);
    if (Pixel.x < g_Const.Width && Pixel.y < g_Const.Height)
    {
        const float3 Color = t_HDR.Load(int3(Pixel.xy, 0)).rgb;
        if (IsFiniteColor(Color))
        {
            Sample.x = log2(max(dot(Color, RTXPT_AUTO_EXPOSURE_LUMINANCE_WEIGHTS), RTXPT_AUTO_EXPOSURE_MIN_LUMINANCE));
            Sample.y = LocalExposureBin(Sample.x + GetUsedBase() - g_Const.Log2Key);
        }
    }
    s_LocalSamples[Thread.y][Thread.x] = Sample;
    GroupMemoryBarrierWithGroupSync();

    // The bin count matches the row width. Each pixel contributes to its two neighbouring bins.
    const uint Bin = Thread.x;
    float2 Row = 0;
    for (uint X = 0; X < RTXPT_AUTO_EXPOSURE_TILE_SIZE; ++X)
    {
        const float2 Value = s_LocalSamples[Thread.y][X];
        Row += float2(Value.x, 1) * GetLocalBinWeight(Value.y, Bin);
    }
    s_LocalRows[Thread.y][Bin] = Row;
    GroupMemoryBarrierWithGroupSync();
    if (Thread.y == 0)
    {
        float2 Cell = 0;
        for (uint Y = 0; Y < RTXPT_AUTO_EXPOSURE_TILE_SIZE; ++Y)
            Cell += s_LocalRows[Y][Bin];
        u_Local[uint3(Tile.xy, Bin)] = Cell;
    }
}

// Convolves the grid along Axis with a Gaussian of Sigma cells within RTXPT_LOCAL_EXPOSURE_RADIUS cells, taking the
// cells outside the active grid as zero. Both sums are carried through all three axes; tone mapping divides them only
// after its lookup.
void BlurLocalGrid(int3 Cell, int3 Axis, float Sigma)
{
    const int3 Size = int3(g_Const.TilesX, g_Const.TileCount / g_Const.TilesX, RTXPT_LOCAL_EXPOSURE_BINS);
    if (any(Cell >= Size))
        return;
    float2 Sum = 0;
    [unroll]
    for (int I = -RTXPT_LOCAL_EXPOSURE_RADIUS; I <= RTXPT_LOCAL_EXPOSURE_RADIUS; ++I)
    {
        const int3 Neighbour = Cell + Axis * I;
        if (all(Neighbour >= 0) && all(Neighbour < Size))
            Sum += t_Local.Load(int4(Neighbour, 0)) * exp(-float(I * I) / (2.0 * Sigma * Sigma));
    }
    u_Local[Cell] = Sum;
}

[numthreads(RTXPT_LOCAL_EXPOSURE_GROUP_SIZE, RTXPT_LOCAL_EXPOSURE_GROUP_SIZE, 1)]
void BlurLocalX(uint3 Cell : SV_DispatchThreadID)
{
    BlurLocalGrid(int3(Cell), int3(1, 0, 0), RTXPT_LOCAL_EXPOSURE_SPATIAL_SIGMA);
}

[numthreads(RTXPT_LOCAL_EXPOSURE_GROUP_SIZE, RTXPT_LOCAL_EXPOSURE_GROUP_SIZE, 1)]
void BlurLocalY(uint3 Cell : SV_DispatchThreadID)
{
    BlurLocalGrid(int3(Cell), int3(0, 1, 0), RTXPT_LOCAL_EXPOSURE_SPATIAL_SIGMA);
}

[numthreads(RTXPT_LOCAL_EXPOSURE_GROUP_SIZE, RTXPT_LOCAL_EXPOSURE_GROUP_SIZE, 1)]
void BlurLocalRange(uint3 Cell : SV_DispatchThreadID)
{
    BlurLocalGrid(int3(Cell), int3(0, 0, 1), RTXPT_LOCAL_EXPOSURE_RANGE_SIGMA_EV);
}
