/*
 *  Copyright 2026 Diligent Graphics LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 */

#pragma once

#include <cstddef>

#include "BasicTypes.h"
#include "BasicMath.hpp"

namespace Diligent
{

// The parameters of cel shading. Mirrors studio_celshade_ubo_t in PathTracer/StudioCelshade.hlsli, whose functions tell
// what each of them does.
struct RTXPTCelshadeParams
{
    float4 Specular;
    float4 ShadowColor;
    float4 HeadOffset;
    float2 LightDirectionAdjust;
    float  Midpoint       = 0;
    float  Softness       = 0;
    float  RimLightPower  = 0;
    float  RimLightSmooth = 0;
    float2 RimLightSmooth2;
    float4 RimLightColor;
    float  RimDarkPower  = 0;
    float  RimDarkSmooth = 0;
    float2 RimDarkSmooth2;
    float4 RimDarkColor;
    float4 HairSpecularIntensity;
    float4 HairSpecularIntensity2;
    float4 HairSpecularNoise;
    float4 HairSpecularNoise2;
    float2 HairSpecularSmooth;
    float2 HairShadowOffset;
    float  HairSpecularExponent  = 0;
    float  HairSpecularExponent2 = 0;
    float  OutlineDark           = 0;
    float  OutlineSize           = 0;

    bool operator==(const RTXPTCelshadeParams& Other) const
    {
        return Specular == Other.Specular && ShadowColor == Other.ShadowColor && HeadOffset == Other.HeadOffset &&
            LightDirectionAdjust == Other.LightDirectionAdjust && Midpoint == Other.Midpoint && Softness == Other.Softness &&
            RimLightPower == Other.RimLightPower && RimLightSmooth == Other.RimLightSmooth && RimLightSmooth2 == Other.RimLightSmooth2 &&
            RimLightColor == Other.RimLightColor && RimDarkPower == Other.RimDarkPower && RimDarkSmooth == Other.RimDarkSmooth &&
            RimDarkSmooth2 == Other.RimDarkSmooth2 && RimDarkColor == Other.RimDarkColor &&
            HairSpecularIntensity == Other.HairSpecularIntensity && HairSpecularIntensity2 == Other.HairSpecularIntensity2 &&
            HairSpecularNoise == Other.HairSpecularNoise && HairSpecularNoise2 == Other.HairSpecularNoise2 &&
            HairSpecularSmooth == Other.HairSpecularSmooth && HairShadowOffset == Other.HairShadowOffset &&
            HairSpecularExponent == Other.HairSpecularExponent && HairSpecularExponent2 == Other.HairSpecularExponent2 &&
            OutlineDark == Other.OutlineDark && OutlineSize == Other.OutlineSize;
    }
};
static_assert(sizeof(RTXPTCelshadeParams) == 224, "RTXPTCelshadeParams layout must match PathTracer/StudioCelshade.hlsli");
static_assert(offsetof(RTXPTCelshadeParams, Midpoint) == 56, "Midpoint offset must match PathTracer/StudioCelshade.hlsli");
static_assert(offsetof(RTXPTCelshadeParams, RimDarkColor) == 112, "RimDarkColor offset must match PathTracer/StudioCelshade.hlsli");
static_assert(offsetof(RTXPTCelshadeParams, HairSpecularExponent) == 208, "HairSpecularExponent offset must match PathTracer/StudioCelshade.hlsli");

// The record of RTXPTSceneFrame::pCelshadeBuffer that the surfaces without cel shading select. Keep in sync with
// kNoCelshadeIndex in PathTracer/PathTracerShared.h.
constexpr Uint32 kRTXPTNoCelshadeIndex = 0;

// The flags of RTXPTCelshadeData::Flags: the surface is cel shaded; it is a face, whose normals turn around the head and
// whose light follows it; it is hair, with highlights across its strands. Keep in sync with kCelshadeFlag* in
// PathTracer/PathTracerShared.h.
constexpr Uint32 kRTXPTCelshadeFlag_Enabled = 0x1u;
constexpr Uint32 kRTXPTCelshadeFlag_Face    = 0x2u;
constexpr Uint32 kRTXPTCelshadeFlag_Hair    = 0x4u;

// How the surfaces of a material slot of an instance are cel shaded, in world space (see RTXPTInstanceDesc::pCelshades).
// LightDirection is the direction the light falls that their terminator, rims and highlights follow, zero for none.
// HeadForward is the unit direction the head of a face looks, zero for none, and HeadOrigin the center its normals turn
// around. Mirrors CelshadeData in PathTracer/PathTracerShared.h.
struct RTXPTCelshadeData
{
    RTXPTCelshadeParams Params;
    float3              LightDirection;
    Uint32              Flags = 0;
    float3              HeadForward;
    float               _padding0 = 0;
    float3              HeadOrigin;
    float               _padding1 = 0;

    bool IsEnabled() const { return (Flags & kRTXPTCelshadeFlag_Enabled) != 0u; }

    // Whether Other shades alike but for the light and the pose of the head, which move without making another surface.
    bool HasSameStyle(const RTXPTCelshadeData& Other) const { return Flags == Other.Flags && Params == Other.Params; }

    bool operator==(const RTXPTCelshadeData& Other) const
    {
        return HasSameStyle(Other) && LightDirection == Other.LightDirection && HeadForward == Other.HeadForward && HeadOrigin == Other.HeadOrigin;
    }
};

// Whether two surfaces are cel shaded alike, or neither is: null for one that is not.
inline bool IsSameCelshade(const RTXPTCelshadeData* pLhs, const RTXPTCelshadeData* pRhs)
{
    const bool bBothCelshaded = pLhs != nullptr && pRhs != nullptr;
    return bBothCelshaded ? *pLhs == *pRhs : pLhs == pRhs;
}

// IsSameCelshade, but for the light and the pose of the head (RTXPTCelshadeData::HasSameStyle).
inline bool HasSameCelshadeStyle(const RTXPTCelshadeData* pLhs, const RTXPTCelshadeData* pRhs)
{
    const bool bBothCelshaded = pLhs != nullptr && pRhs != nullptr;
    return bBothCelshaded ? pLhs->HasSameStyle(*pRhs) : pLhs == pRhs;
}

static_assert(sizeof(RTXPTCelshadeData) == 272, "RTXPTCelshadeData layout must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTCelshadeData, LightDirection) == 224, "LightDirection offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTCelshadeData, HeadForward) == 240, "HeadForward offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTCelshadeData, HeadOrigin) == 256, "HeadOrigin offset must match PathTracer/PathTracerShared.h");

} // namespace Diligent
