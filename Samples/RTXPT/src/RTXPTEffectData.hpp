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
// (RTXPTSceneEntityLightDesc::OwnerCastsShadows is false); a Spot light projects the texture of its material
// (RTXPTSceneEntityLightDesc::Material). Keep in sync with kEntityLightFlagNoShadows, kEntityLightFlagWindowedFalloff,
// kEntityLightFlagSpot, kEntityLightFlagOwnerCastsNoShadows and kEntityLightFlagSpotTexture in
// PathTracer/PathTracerShared.h.
constexpr Uint32 kEntityLightFlag_NoShadows           = 0x100u;
constexpr Uint32 kEntityLightFlag_WindowedFalloff     = 0x200u;
constexpr Uint32 kEntityLightFlag_Spot                = 0x400u;
constexpr Uint32 kEntityLightFlag_OwnerCastsNoShadows = 0x800u;
constexpr Uint32 kEntityLightFlag_SpotTexture         = 0x1000u;

// One entry per entity light of a scene frame (RTXPTSceneEntityLightDesc), in scene units: its view mask in the low bits
// of MaskAndFlags, its kEntityLightFlag_* bits above, and, for a Spot light, its cone: the direction it shines in
// (PackLightDirection), the cosine of its outer cone, how much greater the cosine of its inner cone is, and its range;
// with kEntityLightFlag_SpotTexture, also the unit direction across it that is up in its texture, and the row of its
// material.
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
    float3 SpotUp              = float3{0, 0, 0};
    Uint32 SpotMaterialID      = 0;
};
static_assert(sizeof(RTXPTEntityLightData) == 64, "RTXPTEntityLightData layout must match EntityLightData in PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, Radius) == 12, "RTXPTEntityLightData Radius offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, MaskAndFlags) == 28, "RTXPTEntityLightData MaskAndFlags offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, SpotAxis) == 32, "RTXPTEntityLightData SpotAxis offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, SpotRange) == 44, "RTXPTEntityLightData SpotRange offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, SpotUp) == 48, "RTXPTEntityLightData SpotUp offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, SpotMaterialID) == 60, "RTXPTEntityLightData SpotMaterialID offset must match PathTracer/PathTracerShared.h");

} // namespace Diligent
