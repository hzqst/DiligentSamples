// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma pack_matrix(row_major)

// Hard shadows of a host's local lights on the surfaces of a view it rasterized: one ray from the surface of a pixel to
// the center of each light the host selected for it. See RTXPTLocalShadowPass.hpp for the inputs.

#ifndef VK_IMAGE_FORMAT
#    define VK_IMAGE_FORMAT(format)
#endif

#include "PathTracer/PathTracerVisibility.hlsli"

// Keep in sync with kThreadGroupSize in RTXPTLocalShadowPass.cpp.
#define LOCAL_SHADOW_THREADS_PER_DIM 8

// The layout of a slot. Keep in sync with RTXPTLocalShadowSlot in RTXPTLocalShadowPass.hpp.
#define LOCAL_SHADOW_SLOTS_PER_PIXEL     4
#define LOCAL_SHADOW_SLOTS_PER_COMPONENT 2
#define LOCAL_SHADOW_SLOT_BITS           16
#define LOCAL_SHADOW_SLOT_MASK           0xFFFFu
#define LOCAL_SHADOW_LIGHT_INDEX_MASK    0xFFu
#define LOCAL_SHADOW_SELECTED            0x100u
#define LOCAL_SHADOW_TRACED              0x200u
#define LOCAL_SHADOW_VISIBILITY_SHIFT    10
#define LOCAL_SHADOW_VISIBILITY_MAX      63u

// How far a ray starts from its surface along the normal: an absolute distance (m), against the rounding of the
// geometry's coordinates, and a fraction of the view depth, against that of the reconstructed position.
static const float kLocalShadowNormalOffset      = 0.001;
static const float kLocalShadowDepthOffsetFactor = 0.0002;

// A ray stops this far (m) from the center of its light: the path tracer gives the same lights this radius.
static const float kLocalShadowLightRadius = 0.01;

// A light of the host: only its position is read. The records keep the stride of the host's own light
// array, kRTXPTLocalShadowLightStride in RTXPTLocalShadowPass.hpp.
struct LocalShadowLight
{
    float4 position;
    float4 hostData[3];
};

// Keep in sync with RTXPTLocalShadowConstants in RTXPTLocalShadowPass.hpp.
struct LocalShadowConstants
{
    float4 rayOrigin;
    float4 rayBase;
    float4 rayPerPixelX;
    float4 rayPerPixelY;
    uint2  size;
    uint   instanceMask;
    uint   padding;
};
ConstantBuffer<LocalShadowConstants> g_LocalShadow;

Texture2D<float>                   t_LocalShadowDepth;
Texture2D<float4>                  t_LocalShadowNormal;
Texture2D<uint2>                   t_LocalShadowSlots;
StructuredBuffer<LocalShadowLight> t_LocalShadowLights;

VK_IMAGE_FORMAT("rg32ui") RWTexture2D<uint2> u_LocalShadowVisibility;

bool IsLocalLightVisible(float3 origin, float3 lightPosition)
{
    const float3 toLight  = lightPosition - origin;
    const float  distance = length(toLight);

    // Nothing fits between the surface and the light.
    if (distance <= kLocalShadowLightRadius)
        return true;

    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = toLight / distance;
    ray.TMin      = 0.0;
    ray.TMax      = distance - kLocalShadowLightRadius;

    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> rayQuery;
    rayQuery.TraceRayInline(t_SceneBVH, RAY_FLAG_NONE, g_LocalShadow.instanceMask, ray);
    while (rayQuery.Proceed())
    {
        if (rayQuery.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            Bridge::acceptOpaqueOccluder(rayQuery.CandidateInstanceID() + rayQuery.CandidateGeometryIndex(), rayQuery.CandidatePrimitiveIndex(),
                                         rayQuery.CandidateTriangleBarycentrics(), rayQuery.CandidateObjectRayDirection()))
            rayQuery.CommitNonOpaqueTriangleHit();
    }
    return rayQuery.CommittedStatus() == COMMITTED_NOTHING;
}

[numthreads(LOCAL_SHADOW_THREADS_PER_DIM, LOCAL_SHADOW_THREADS_PER_DIM, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadID.xy;
    if (any(pixel >= g_LocalShadow.size))
        return;

    const uint2 slots = t_LocalShadowSlots[pixel];
    uint2       traced = uint2(0, 0);

    if (any(slots != 0u))
    {
        const float  depth    = t_LocalShadowDepth[pixel];
        const float2 center   = float2(pixel) + 0.5;
        const float3 toPixel  = g_LocalShadow.rayBase.xyz + g_LocalShadow.rayPerPixelX.xyz * center.x + g_LocalShadow.rayPerPixelY.xyz * center.y;
        const float3 position = g_LocalShadow.rayOrigin.xyz + toPixel * depth;
        const float3 origin   = position + t_LocalShadowNormal[pixel].xyz * (kLocalShadowNormalOffset + kLocalShadowDepthOffsetFactor * depth);

        for (uint i = 0; i < LOCAL_SHADOW_SLOTS_PER_PIXEL; ++i)
        {
            const uint component = i / LOCAL_SHADOW_SLOTS_PER_COMPONENT;
            const uint shift     = (i % LOCAL_SHADOW_SLOTS_PER_COMPONENT) * LOCAL_SHADOW_SLOT_BITS;
            const uint slot      = (slots[component] >> shift) & LOCAL_SHADOW_SLOT_MASK;
            if ((slot & LOCAL_SHADOW_SELECTED) == 0u)
                continue;

            const float3 lightPosition = t_LocalShadowLights[slot & LOCAL_SHADOW_LIGHT_INDEX_MASK].position.xyz;
            const uint   visibility    = IsLocalLightVisible(origin, lightPosition) ? LOCAL_SHADOW_VISIBILITY_MAX : 0u;

            traced[component] |= (slot | LOCAL_SHADOW_TRACED | (visibility << LOCAL_SHADOW_VISIBILITY_SHIFT)) << shift;
        }
    }

    u_LocalShadowVisibility[pixel] = traced;
}
