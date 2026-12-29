// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#ifndef __LOCAL_REFLECTION_COMMON_HLSLI__
#define __LOCAL_REFLECTION_COMMON_HLSLI__

// What the passes of the reflections of a host's view share: the mirrored rays, and the packing of what they met.

#include "PathTracer/LocalShadowCommon.hlsli"

// The packing of a hit. Keep in sync with RTXPTReflectionHit in RTXPTLocalShadowPass.hpp.
#define REFLECTION_HIT_NONE           uint4(0u, 0u, 0u, 0u)
#define REFLECTION_HIT_MISS           uint4(0x7F800000u, 0u, 0u, 0u)
#define REFLECTION_HIT_SUN_HIDDEN     0x80000000u
#define REFLECTION_HIT_NORMAL_BITS    12
#define REFLECTION_HIT_NORMAL_MASK    0xFFFu
#define REFLECTION_HIT_NORMAL_MAX     4095.0
#define REFLECTION_HIT_ROUGHNESS_SHIFT 24
#define REFLECTION_HIT_UNORM8_MAX     255.0

// The normal of the surface of a pixel as its material turns it (xyz), and its roughness (w), negative for one that reflects no ray.
Texture2D<float4> t_ReflectionSurface;

// The mirrored ray from the surface of pixel at the view depth depth, without its length.
RayDesc MakeReflectionRay(uint2 pixel, float depth)
{
    const float3 position = GetLocalShadowPosition(pixel, depth);
    const float3 geometry = normalize(t_LocalShadowNormal[pixel].xyz);
    const float3 incident = normalize(position - g_LocalShadow.rayOrigin.xyz);
    float3       mirrored = reflect(incident, normalize(t_ReflectionSurface[pixel].xyz));

    // The rays that a normal map sends into the surface leave it instead.
    mirrored -= 2.0 * min(dot(mirrored, geometry), 0.0) * geometry;

    RayDesc ray;
    ray.Origin    = position + geometry * GetLocalShadowNormalOffset(depth);
    ray.Direction = mirrored;
    ray.TMin      = 0.0;
    ray.TMax      = 0.0;

    return ray;
}

float3 UnpackReflectionNormal(uint packed)
{
    const uint2  bits       = uint2(packed, packed >> REFLECTION_HIT_NORMAL_BITS) & REFLECTION_HIT_NORMAL_MASK;
    const float2 octahedral = float2(bits) / REFLECTION_HIT_NORMAL_MAX * 2.0 - 1.0;

    float3      normal = float3(octahedral, 1.0 - abs(octahedral.x) - abs(octahedral.y));
    const float fold   = saturate(-normal.z);

    normal.x += normal.x >= 0.0 ? -fold : fold;
    normal.y += normal.y >= 0.0 ? -fold : fold;
    return normalize(normal);
}

#endif // __LOCAL_REFLECTION_COMMON_HLSLI__
