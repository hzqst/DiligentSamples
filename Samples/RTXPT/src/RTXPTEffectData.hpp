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
// rather than Clamped. Keep in sync with kEntityLightFlagNoShadows and kEntityLightFlagWindowedFalloff in
// PathTracer/PathTracerShared.h.
constexpr Uint32 kEntityLightFlag_NoShadows       = 0x100u;
constexpr Uint32 kEntityLightFlag_WindowedFalloff = 0x200u;

// One entry per entity light of a scene frame (RTXPTSceneEntityLightDesc), in scene units: its view mask in the low bits
// of MaskAndFlags, its kEntityLightFlag_* bits above. Mirrors EntityLightData in PathTracer/PathTracerShared.h.
struct RTXPTEntityLightData
{
    float3 Position     = float3{0, 0, 0};
    float  Radius       = 0.0f;
    float3 Color        = float3{0, 0, 0};
    Uint32 MaskAndFlags = 0;
};
static_assert(sizeof(RTXPTEntityLightData) == 32, "RTXPTEntityLightData layout must match EntityLightData in PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, Radius) == 12, "RTXPTEntityLightData Radius offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(RTXPTEntityLightData, MaskAndFlags) == 28, "RTXPTEntityLightData MaskAndFlags offset must match PathTracer/PathTracerShared.h");

} // namespace Diligent
