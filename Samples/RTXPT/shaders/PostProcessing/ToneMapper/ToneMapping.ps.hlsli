#ifndef __RTXPT_TONE_MAPPING_PS_HLSLI__
#define __RTXPT_TONE_MAPPING_PS_HLSLI__

#include "ToneMappingShared.h"
#include "../RTXPTAutoExposureShared.h"

SamplerState      s_LuminanceSampler;
SamplerState      s_ColorSampler;
Texture2D<float4> t_Color;
Texture2D<float>  t_Luminance;
Texture2D<float>  t_Exposure;
Texture3D<float2> t_LocalExposure;
Texture2D<float4> t_LocalGuide;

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

// Slice with the same pre-Bloom luminance used for splatting. Interpolate both sums before
// dividing, so empty bins have no influence and the exposure limits apply once per pixel.
float GetLocalExposure(float2 UV, float Exposure)
{
    uint GuideWidth;
    uint GuideHeight;
    t_LocalGuide.GetDimensions(GuideWidth, GuideHeight);
    uint TilesX;
    uint TilesY;
    uint Bins;
    t_LocalExposure.GetDimensions(TilesX, TilesY, Bins);

    const float3 Guide       = t_LocalGuide.SampleLevel(s_ColorSampler, UV, 0).rgb;
    const float  PixelLog    = log2(max(CalcLuminance(Guide), RTXPT_AUTO_EXPOSURE_MIN_LUMINANCE));
    const float  KeyOffsetEV = log2(Exposure) + g_Params.LocalLogOffset;
    const float  Bin         = LocalExposureBin(PixelLog + KeyOffsetEV);
    const float2 Tile        = UV * float2(GuideWidth, GuideHeight) / RTXPT_AUTO_EXPOSURE_TILE_SIZE;
    const float3 UVW         = float3(Tile, Bin + 0.5) / float3(TilesX, TilesY, Bins);
    const float2 Cell        = t_LocalExposure.SampleLevel(s_LuminanceSampler, UVW, 0);
    if (Cell.y <= 0)
        return 1.0;
    const float KeyDistance = Cell.x / Cell.y + KeyOffsetEV;
    // Apply a monotone shoulder to the pixel after local correction. Driving it from the grid
    // mean instead can invert the falloff where the filtered mean changes faster than the pixel.
    const float Correction  = -g_Params.LocalStrength * KeyDistance;
    const float CorrectedEV = PixelLog + KeyOffsetEV + Correction;
    const float Highlight   = clamp(CorrectedEV - RTXPT_LOCAL_EXPOSURE_HIGHLIGHT_START_EV, 0.0, RTXPT_LOCAL_EXPOSURE_HIGHLIGHT_WIDTH_EV);
    const float LocalEV     = Correction - g_Params.LocalStrength * Highlight;
    return exp2(clamp(LocalEV, -RTXPT_LOCAL_EXPOSURE_MAX_DARKEN_EV, RTXPT_LOCAL_EXPOSURE_MAX_BRIGHTEN_EV));
}

float4 ApplyToneMapping(float2 UV)
{
    const float4 SourceColor = t_Color.Sample(s_ColorSampler, UV);
    float3       FinalColor  = SourceColor.rgb;

    // Disabled tone mapping is a pure passthrough, including exposure.
    if (g_Params.Enabled != 0 && g_Params.ExposureSource == RTXPT_TONEMAPPING_EXPOSURE_RESOLVED)
    {
        const float Exposure = t_Exposure.Load(int3(0, 0, 0));
        FinalColor *= Exposure;
        if (g_Params.LocalExposure != 0)
            FinalColor *= GetLocalExposure(UV, Exposure);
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
