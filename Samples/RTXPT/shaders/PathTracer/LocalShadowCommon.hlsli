// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#ifndef __LOCAL_SHADOW_COMMON_HLSLI__
#define __LOCAL_SHADOW_COMMON_HLSLI__

// What the passes of the shadows and reflections of a host's view share: the surfaces it rasterized, and the rays from them. See
// RTXPTLocalShadowPass.hpp for the inputs.

#ifndef VK_IMAGE_FORMAT
#    define VK_IMAGE_FORMAT(format)
#endif

#include "PathTracer/PathTracerVisibility.hlsli"

// Keep in sync with kThreadGroupSize in RTXPTLocalShadowPass.cpp.
#define LOCAL_SHADOW_THREADS_PER_DIM 8

// The flag in w of the normal of a surface only the camera sees. Keep in sync with RTXPTShadowedSurfaces::FirstPersonSurfaceFlag
// in RTXPTLocalShadowPass.hpp.
#define LOCAL_SHADOW_FIRST_PERSON_SURFACE 4u

// How far a ray starts from its surface along the normal: an absolute distance (m), against the rounding of the
// geometry's coordinates, and a fraction of the view depth, against that of the reconstructed position. Hosts that light what
// the reflections met start from there too.
static const float kLocalShadowNormalOffset      = 0.001;
static const float kLocalShadowDepthOffsetFactor = 0.0002;

// Keep in sync with RTXPTLocalShadowConstants in RTXPTLocalShadowPass.cpp.
struct LocalShadowConstants
{
    float4 rayOrigin;
    float4 rayBase;
    float4 rayPerPixelX;
    float4 rayPerPixelY;
    uint2  size;
    uint   instanceMask;
    // Of the ambient occlusion alone: which of the successive random numbers of a pixel turn its ray, and its length.
    uint   occlusionFrame;
    float  occlusionRadius;
    // Of the reflections alone: the roughness of the roughest surfaces with rays, and the unit direction to the sun, zero without one.
    float  reflectionMaxRoughness;
    // The instance mask of the rays leaving the surfaces with LOCAL_SHADOW_FIRST_PERSON_SURFACE.
    uint   firstPersonInstanceMask;
    uint   padding0;
    float4 toSun;
};
ConstantBuffer<LocalShadowConstants> g_LocalShadow;

Texture2D<float>  t_LocalShadowDepth;
Texture2D<float4> t_LocalShadowNormal;

// The position of the surface of pixel at the view depth depth.
float3 GetLocalShadowPosition(uint2 pixel, float depth)
{
    const float2 center  = float2(pixel) + 0.5;
    const float3 toPixel = g_LocalShadow.rayBase.xyz + g_LocalShadow.rayPerPixelX.xyz * center.x + g_LocalShadow.rayPerPixelY.xyz * center.y;

    return g_LocalShadow.rayOrigin.xyz + toPixel * depth;
}

// How far above its surface, at the view depth depth, a ray starts.
float GetLocalShadowNormalOffset(float depth)
{
    return kLocalShadowNormalOffset + kLocalShadowDepthOffsetFactor * depth;
}

// Where the rays from that surface, at position, start.
float3 GetLocalShadowRayOrigin(uint2 pixel, float3 position, float depth)
{
    return position + t_LocalShadowNormal[pixel].xyz * GetLocalShadowNormalOffset(depth);
}

// The TLAS instance mask of the rays leaving the surface of pixel. Those leaving what they meet take g_LocalShadow.instanceMask.
uint GetLocalShadowInstanceMask(uint2 pixel)
{
    const bool firstPerson = (uint(t_LocalShadowNormal[pixel].w) & LOCAL_SHADOW_FIRST_PERSON_SURFACE) != 0u;

    return firstPerson ? g_LocalShadow.firstPersonInstanceMask : g_LocalShadow.instanceMask;
}

// Whether no instance of instanceMask is between origin and target but within endOffset (m) of target.
bool IsLocalShadowTargetVisible(float3 origin, float3 target, float endOffset, uint instanceMask)
{
    const float3 toTarget = target - origin;
    const float  distance = length(toTarget);

    // Nothing fits between the surface and the light.
    if (distance <= endOffset)
        return true;

    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = toTarget / distance;
    ray.TMin      = 0.0;
    ray.TMax      = distance - endOffset;

    return Bridge::traceHardShadowRay(ray, instanceMask, false);
}

#endif // __LOCAL_SHADOW_COMMON_HLSLI__
