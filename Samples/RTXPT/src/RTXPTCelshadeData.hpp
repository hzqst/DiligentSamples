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
// whose light follows it; it is hair, with highlights across its strands; it is a face that the hair of its model shadows
// (RTXPTCelshadeData::HairShadowPush); it is hair that shows the faces of its model behind it, or such a face
// (RTXPTCelshadeData::FaceMixDistance). Keep in sync with kCelshadeFlag* in PathTracer/PathTracerShared.h.
constexpr Uint32 kRTXPTCelshadeFlag_Enabled     = 0x1u;
constexpr Uint32 kRTXPTCelshadeFlag_Face        = 0x2u;
constexpr Uint32 kRTXPTCelshadeFlag_Hair        = 0x4u;
constexpr Uint32 kRTXPTCelshadeFlag_HairShadow  = 0x8u;
constexpr Uint32 kRTXPTCelshadeFlag_HairFaceMix = 0x10u;

// How the surfaces of a material slot of an instance are cel shaded, in world space (see RTXPTInstanceDesc::pCelshades).
// LightDirection is the direction the light falls that their terminator, rims and highlights follow, zero for none.
// HeadForward is the unit direction the head of a face looks, zero for none, and HeadOrigin the center its normals turn
// around.
// A surface with kRTXPTCelshadeFlag_HairShadow is on the shadow side where the hair with the same ModelID, moved by
// HairShadowPush, hides it from the ray that sees it. In exchange, the sun, analytic and entity lights ignore what would
// shadow it from nearer than OwnShadowDistance, which should reach past its model.
// Hair with kRTXPTCelshadeFlag_HairFaceMix takes the base color of the nearest face with the same flag and ModelID that is
// at most FaceMixDistance behind it, as much as the alpha of that color times that of the celshade mask is below 1.
// Neither flag has an effect on a device without inline ray tracing. Mirrors CelshadeData in PathTracer/PathTracerShared.h.
struct RTXPTCelshadeData
{
    RTXPTCelshadeParams Params;
    float3              LightDirection;
    Uint32              Flags = 0;
    float3              HeadForward;
    Uint32              ModelID = 0;
    float3              HeadOrigin;
    float               OwnShadowDistance = 0;
    float3              HairShadowPush;
    float               FaceMixDistance = 0;

    bool IsEnabled() const { return (Flags & kRTXPTCelshadeFlag_Enabled) != 0u; }

    // Whether Other shades alike but for the light, the pose of the head and the place of the shadow of the hair, which
    // move without making another surface.
    bool HasSameStyle(const RTXPTCelshadeData& Other) const { return Flags == Other.Flags && Params == Other.Params; }

    bool operator==(const RTXPTCelshadeData& Other) const
    {
        return HasSameStyle(Other) && LightDirection == Other.LightDirection && HeadForward == Other.HeadForward && HeadOrigin == Other.HeadOrigin &&
            ModelID == Other.ModelID && OwnShadowDistance == Other.OwnShadowDistance && HairShadowPush == Other.HairShadowPush &&
            FaceMixDistance == Other.FaceMixDistance;
    }
};

// Whether two surfaces are cel shaded alike, or neither is: null for one that is not.
inline bool IsSameCelshade(const RTXPTCelshadeData* pLhs, const RTXPTCelshadeData* pRhs)
{
    const bool bBothCelshaded = pLhs != nullptr && pRhs != nullptr;
    return bBothCelshaded ? *pLhs == *pRhs : pLhs == pRhs;
}

// IsSameCelshade, but for what RTXPTCelshadeData::HasSameStyle leaves out.
inline bool HasSameCelshadeStyle(const RTXPTCelshadeData* pLhs, const RTXPTCelshadeData* pRhs)
{
    const bool bBothCelshaded = pLhs != nullptr && pRhs != nullptr;
    return bBothCelshaded ? pLhs->HasSameStyle(*pRhs) : pLhs == pRhs;
}

static_assert(sizeof(RTXPTCelshadeData) == 288, "RTXPTCelshadeData layout must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTCelshadeData, LightDirection) == 224, "LightDirection offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTCelshadeData, HeadForward) == 240, "HeadForward offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTCelshadeData, HeadOrigin) == 256, "HeadOrigin offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTCelshadeData, HairShadowPush) == 272, "HairShadowPush offset must match PathTracer/PathTracerShared.h");

} // namespace Diligent
