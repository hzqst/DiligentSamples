#ifndef __RTXPT_TONE_MAPPING_PS_HLSLI__
#define __RTXPT_TONE_MAPPING_PS_HLSLI__

#include "ToneMappingShared.h"
#include "../RTXPTAutoExposureShared.h"

SamplerState      s_LuminanceSampler;
SamplerState      s_ColorSampler;
Texture2D<float4> t_Color;
Texture2D<float>  t_Luminance;
Texture2D<float>  t_Exposure;
Texture2D<float4> t_LocalExposure;

cbuffer g_ToneMappingConstants
{
    RTXPTToneMappingConstants g_Params;
};

float CalcLuminance(float3 Color)
{
    return dot(Color, float3(0.299, 0.587, 0.114));
}

float3 ToneMapLinear(float3 Color) { return Color; }

float3 ToneMapReinhard(float3 Color)
{
    const float Luminance = max(CalcLuminance(Color), 1.0e-6);
    return Color * ((Luminance / (Luminance + 1.0)) / Luminance);
}

// Reinhard et al. 2002, Eq. (4): Ld = L * (1 + L / White^2) / (1 + L). Ld / L scales the color directly, so very bright
// pixels never form L * L. NVIDIA's RTXPT multiplies by (1 + L) instead of dividing; this port corrects it.
float3 ToneMapReinhardModified(float3 Color)
{
    const float Luminance = max(CalcLuminance(Color), 1.0e-6);
    const float WhiteMax  = max(g_Params.WhiteMaxLuminance, 1.0e-6);
    const float White2    = WhiteMax * WhiteMax;
    return Color * ((1.0 + Luminance / White2) / (1.0 + Luminance));
}

float3 ToneMapHejiHableAlu(float3 Color)
{
    Color = max(0.0.xxx, Color - 0.004.xxx);
    Color = (Color * (6.2 * Color + 0.5)) / (Color * (6.2 * Color + 1.7) + 0.06);
    return pow(Color, 2.2.xxx);
}

float3 ApplyUc2Curve(float3 Color)
{
    const float A = 0.22;
    const float B = 0.30;
    const float C = 0.10;
    const float D = 0.20;
    const float E = 0.01;
    const float F = 0.30;
    return ((Color * (A * Color + C * B) + D * E) / (Color * (A * Color + B) + D * F)) - (E / F);
}

float3 ToneMapHableUc2(float3 Color)
{
    Color = ApplyUc2Curve(2.0 * Color);
    const float WhiteScale = 1.0 / ApplyUc2Curve(g_Params.WhiteScale.xxx).x;
    return Color * WhiteScale;
}

float3 ToneMapAces(float3 Color)
{
    Color *= 0.6;
    const float A = 2.51;
    const float B = 0.03;
    const float C = 2.43;
    const float D = 0.59;
    const float E = 0.14;
    return saturate((Color * (A * Color + B)) / (Color * (C * Color + D) + E));
}

float3 ApplyOperator(float3 Color)
{
    switch (g_Params.ToneMapOperator)
    {
        case RTXPTToneMapperOperator_Linear:           return ToneMapLinear(Color);
        case RTXPTToneMapperOperator_Reinhard:         return ToneMapReinhard(Color);
        case RTXPTToneMapperOperator_ReinhardModified: return ToneMapReinhardModified(Color);
        case RTXPTToneMapperOperator_HejiHableAlu:     return ToneMapHejiHableAlu(Color);
        case RTXPTToneMapperOperator_HableUc2:         return ToneMapHableUc2(Color);
        case RTXPTToneMapperOperator_Aces:             return ToneMapAces(Color);
        default:                                       return Color;
    }
}

float GetAverageLuminance()
{
    uint Width;
    uint Height;
    uint MipLevels;
    t_Luminance.GetDimensions(0, Width, Height, MipLevels);

    const uint  AvgMip       = MipLevels > 0 ? MipLevels - 1 : 0;
    const float LogLuminance = t_Luminance.Load(int3(0, 0, AvgMip));
    return exp2(LogLuminance);
}

// The local exposure multiplier of the pixel at UV whose scene-linear luminance is Luminance (RTXPTAutoExposureShared.h):
// the local exposures of the four tiles whose centres surround the pixel, weighted by their bilinear weights and by how
// close each tile's filtered log2 luminance is to the pixel's, so the exposure of an area of another brightness does
// not bleed across its edge. Without a close tile it falls back to the bilinear blend.
float GetLocalExposure(float2 UV, float Luminance)
{
    uint ColorWidth;
    uint ColorHeight;
    t_Color.GetDimensions(ColorWidth, ColorHeight);
    uint TilesX;
    uint TilesY;
    t_LocalExposure.GetDimensions(TilesX, TilesY);

    const float2 TilePosition = UV * float2(ColorWidth, ColorHeight) / RTXPT_AUTO_EXPOSURE_TILE_SIZE - 0.5;
    const float2 Base         = floor(TilePosition);
    const float2 Fraction     = TilePosition - Base;
    const int2   LastTile     = int2(TilesX, TilesY) - 1;
    const float  PixelLog     = log2(max(Luminance, RTXPT_AUTO_EXPOSURE_MIN_LUMINANCE));
    const float  RangeDivisor = 2.0 * RTXPT_LOCAL_EXPOSURE_UPSAMPLE_SIGMA_EV * RTXPT_LOCAL_EXPOSURE_UPSAMPLE_SIGMA_EV;

    float LocalSum      = 0;
    float WeightSum     = 0;
    float LinearSum     = 0;
    float LinearWeights = 0;
    for (int Corner = 0; Corner < 4; ++Corner)
    {
        const int2   Offset   = int2(Corner & 1, Corner >> 1);
        const int2   Tile     = clamp(int2(Base) + Offset, int2(0, 0), LastTile);
        const float2 Bilinear = lerp(1.0 - Fraction, Fraction, float2(Offset));
        const float4 Data     = t_LocalExposure.Load(int3(Tile, 0));
        // Data.w is 0 for a tile without valid samples, whose local exposure is 0 and luminance unknown.
        const float Linear     = Bilinear.x * Bilinear.y * Data.w;
        const float Difference = PixelLog - Data.x;
        const float Weight     = Linear * exp(-Difference * Difference / RangeDivisor);
        LocalSum += Weight * Data.y;
        WeightSum += Weight;
        LinearSum += Linear * Data.y;
        LinearWeights += Linear;
    }
    const float LocalEV = WeightSum > RTXPT_LOCAL_EXPOSURE_MIN_UPSAMPLE_WEIGHT ? LocalSum / WeightSum :
                                                                                 (LinearWeights > 0 ? LinearSum / LinearWeights : 0);
    return exp2(LocalEV);
}

float4 ApplyToneMapping(float2 UV)
{
    const float4 SourceColor = t_Color.Sample(s_ColorSampler, UV);
    float3       FinalColor  = SourceColor.rgb;

    // Disabled tone mapping is a pure passthrough, including exposure.
    if (g_Params.Enabled != 0 && g_Params.ExposureSource == RTXPT_TONEMAPPING_EXPOSURE_RESOLVED)
    {
        FinalColor *= t_Exposure.Load(int3(0, 0, 0));
        if (g_Params.LocalExposure != 0)
            FinalColor *= GetLocalExposure(UV, CalcLuminance(SourceColor.rgb));
    }
    if (g_Params.Enabled != 0 && g_Params.ExposureSource == RTXPT_TONEMAPPING_EXPOSURE_MEASURED)
    {
        const float AvgLuminance = max(GetAverageLuminance(), 1.0e-6);
        FinalColor *= clamp(RTXPT_TONEMAPPING_EXPOSURE_KEY / AvgLuminance,
                            g_Params.AutoExposureLumValueMin,
                            g_Params.AutoExposureLumValueMax);
    }

    if (g_Params.Enabled != 0)
    {
        FinalColor = mul(FinalColor, (float3x3)g_Params.ColorTransform);
        FinalColor = ApplyOperator(FinalColor);
        if (g_Params.Clamped != 0)
            FinalColor = saturate(FinalColor);
    }

    return float4(FinalColor, SourceColor.a);
}

#endif
