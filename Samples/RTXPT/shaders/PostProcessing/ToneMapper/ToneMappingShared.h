#ifndef __RTXPT_TONE_MAPPING_SHARED_H__
#define __RTXPT_TONE_MAPPING_SHARED_H__

#define RTXPT_TONEMAPPING_EXPOSURE_KEY 0.042

// Where the exposure comes from: ColorTransform alone, the Sample's auto exposure (the mean of the luminance mips) on
// top of it, or a resolved exposure texture (t_Exposure) on top of a ColorTransform without exposure.
#define RTXPT_TONEMAPPING_EXPOSURE_PARAMETERS 0
#define RTXPT_TONEMAPPING_EXPOSURE_MEASURED   1
#define RTXPT_TONEMAPPING_EXPOSURE_RESOLVED   2

// FXC's shader model 5 path does not accept enum declarations.
static const uint RTXPTToneMapperOperator_Linear           = 0;
static const uint RTXPTToneMapperOperator_Reinhard         = 1;
static const uint RTXPTToneMapperOperator_ReinhardModified = 2;
static const uint RTXPTToneMapperOperator_HejiHableAlu     = 3;
static const uint RTXPTToneMapperOperator_HableUc2         = 4;
static const uint RTXPTToneMapperOperator_Aces             = 5;

struct RTXPTToneMappingConstants
{
    float    WhiteScale;
    float    WhiteMaxLuminance;
    uint     ToneMapOperator;
    uint     Clamped;
    uint     ExposureSource;
    float    AvgLuminance;
    float    AutoExposureLumValueMin;
    float    AutoExposureLumValueMax;
    float3x4 ColorTransform;
    uint     Enabled;
    // Nonzero: t_LocalExposure holds the bilateral grid of the meter that resolved the exposure and t_LocalGuide its
    // HDR before Bloom (RTXPTAutoExposureShared.h).
    uint LocalExposure;
    // The meter's local strength (RTXPTAutoExposureConstants::LocalStrength).
    float LocalStrength;
    // -CompensationEV - log2(key) of the meter. Added to the log2 of the resolved exposure, it gives the exposure without
    // its compensation relative to the key, the origin of the grid's bins.
    float LocalLogOffset;
};

#endif
