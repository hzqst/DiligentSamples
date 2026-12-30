// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma pack_matrix(row_major)

// Hard shadows of a host's local lights on the surfaces of a view it rasterized: one ray from the surface of a pixel to
// the center of each light the host selected for it. See RTXPTLocalShadowPass.hpp for the inputs.

#include "PathTracer/LocalShadowCommon.hlsli"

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

// A ray stops this far (m) from the center of its light: the path tracer gives the same lights this radius.
static const float kLocalShadowLightRadius = 0.01;

// A light of the host: only its position is read. The records keep the stride of the host's own light
// array, kRTXPTLocalShadowLightStride in RTXPTLocalShadowPass.hpp.
struct LocalShadowLight
{
    float4 position;
    float4 hostData[3];
};

Texture2D<uint2>                   t_LocalShadowSlots;
StructuredBuffer<LocalShadowLight> t_LocalShadowLights;

VK_IMAGE_FORMAT("rg32ui") RWTexture2D<uint2> u_LocalShadowVisibility;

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
        const float  depth        = t_LocalShadowDepth[pixel];
        const float3 origin       = GetLocalShadowRayOrigin(pixel, GetLocalShadowPosition(pixel, depth), depth);
        const uint   instanceMask = GetLocalShadowInstanceMask(pixel);

        for (uint i = 0; i < LOCAL_SHADOW_SLOTS_PER_PIXEL; ++i)
        {
            const uint component = i / LOCAL_SHADOW_SLOTS_PER_COMPONENT;
            const uint shift     = (i % LOCAL_SHADOW_SLOTS_PER_COMPONENT) * LOCAL_SHADOW_SLOT_BITS;
            const uint slot      = (slots[component] >> shift) & LOCAL_SHADOW_SLOT_MASK;
            if ((slot & LOCAL_SHADOW_SELECTED) == 0u)
                continue;

            const float3 lightPosition = t_LocalShadowLights[slot & LOCAL_SHADOW_LIGHT_INDEX_MASK].position.xyz;
            const uint   visibility    = IsLocalShadowTargetVisible(origin, lightPosition, kLocalShadowLightRadius, instanceMask) ? LOCAL_SHADOW_VISIBILITY_MAX : 0u;

            traced[component] |= (slot | LOCAL_SHADOW_TRACED | (visibility << LOCAL_SHADOW_VISIBILITY_SHIFT)) << shift;
        }
    }

    u_LocalShadowVisibility[pixel] = traced;
}
