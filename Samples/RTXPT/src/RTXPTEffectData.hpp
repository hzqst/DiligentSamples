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

// One entry per effect of a scene frame (RTXPTSceneEffect), at the instance ID of its instance in the effect TLAS.
// Mirrors EffectData in PathTracer/PathTracerShared.h.
struct RTXPTEffectData
{
    float3 Color = float3{1, 1, 1};
    // The material row whose base color texture the effect shows.
    Uint32 MaterialID    = 0;
    float  TextureGamma  = 1.0f;
    float  BlendShift    = 0.0f;
    float  EmissionScale = 1.0f;
    Uint32 _padding0     = 0;
};
static_assert(sizeof(RTXPTEffectData) == 32, "RTXPTEffectData layout must match EffectData in PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEffectData, MaterialID) == 12, "RTXPTEffectData MaterialID offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEffectData, EmissionScale) == 24, "RTXPTEffectData EmissionScale offset must match PathTracer/PathTracerShared.h");

// The bits of RTXPTEntityLightData::MaskAndFlags above the view mask (kRTXPTEffectMaskBitCount bits): the light casts no
// shadows (RTXPTSceneEntityLightDesc::CastShadows is false); the light falls off as RTXPTEntityLightFalloff::Windowed
// rather than Clamped; the light is a RTXPTEntityLightShape::Spot; its owner casts no shadows of it
// (RTXPTSceneEntityLightDesc::OwnerCastsShadows is false). Keep in sync with kEntityLightFlagNoShadows,
// kEntityLightFlagWindowedFalloff, kEntityLightFlagSpot and kEntityLightFlagOwnerCastsNoShadows in
// PathTracer/PathTracerShared.h.
constexpr Uint32 kEntityLightFlag_NoShadows           = 0x100u;
constexpr Uint32 kEntityLightFlag_WindowedFalloff     = 0x200u;
constexpr Uint32 kEntityLightFlag_Spot                = 0x400u;
constexpr Uint32 kEntityLightFlag_OwnerCastsNoShadows = 0x800u;

// One entry per entity light of a scene frame (RTXPTSceneEntityLightDesc), in scene units: its view mask in the low bits
// of MaskAndFlags, its kEntityLightFlag_* bits above, and, for a Spot light, its cone: the direction it shines in
// (PackLightDirection), the cosine of its outer cone, how much greater the cosine of its inner cone is, and its range.
// Mirrors EntityLightData in PathTracer/PathTracerShared.h.
struct RTXPTEntityLightData
{
    float3 Position            = float3{0, 0, 0};
    float  Radius              = 0.0f;
    float3 Color               = float3{0, 0, 0};
    Uint32 MaskAndFlags        = 0;
    Uint32 SpotAxis            = 0;
    float  SpotCosOuterCone    = -1.0f;
    float  SpotCosConeSoftness = 0.0f;
    float  SpotRange           = 0.0f;
};
static_assert(sizeof(RTXPTEntityLightData) == 48, "RTXPTEntityLightData layout must match EntityLightData in PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, Radius) == 12, "RTXPTEntityLightData Radius offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, MaskAndFlags) == 28, "RTXPTEntityLightData MaskAndFlags offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, SpotAxis) == 32, "RTXPTEntityLightData SpotAxis offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, SpotRange) == 44, "RTXPTEntityLightData SpotRange offset must match PathTracer/PathTracerShared.h");

} // namespace Diligent
