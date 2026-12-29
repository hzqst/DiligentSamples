// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#ifndef __LOCAL_REFLECTION_COMMON_HLSLI__
#define __LOCAL_REFLECTION_COMMON_HLSLI__

// What the passes of the reflections of a host's view share: the mirrored rays, and the packing of what they met.

#include "PathTracer/LocalShadowCommon.hlsli"
#include "PathTracer/LocalReflectionHit.hlsli"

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

#endif // __LOCAL_REFLECTION_COMMON_HLSLI__
