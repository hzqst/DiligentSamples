// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma pack_matrix(row_major)

// The surfaces of a view a host rasterized, as NRD takes them to denoise their ambient occlusion. See
// RTXPTOcclusionDenoiserAttribs in RTXPTAmbientOcclusionDenoiser.hpp for the inputs.

#define NRD_HEADER_ONLY
#include "NRD.hlsli"

// Keep in sync with kInputGroupSize in RTXPTAmbientOcclusionDenoiser.cpp.
#define OCCLUSION_INPUT_GROUP_SIZE 8

// The flag in w of the normal of a surface that took no rays. Keep in sync with
// RTXPTAmbientOcclusionAttribs::UntracedSurfaceFlag.
#define OCCLUSION_UNTRACED_SURFACE 2u

// Beyond the range of the denoiser, for a pixel without surface.
static const float kNoSurfaceDepth = 3.402823466e+38;

// Leads out of any view, for a surface without history (pixels).
static const float kNoHistoryMotion = 32768.0;

Texture2D<float>  t_Depth;
Texture2D<float4> t_Normal;
Texture2D<float4> t_Motion;

VK_IMAGE_FORMAT("r32f")    RWTexture2D<float>  u_ViewZ;
VK_IMAGE_FORMAT("rgb10a2") RWTexture2D<float4> u_NormalRoughness;
VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> u_MotionVectors;

[numthreads(OCCLUSION_INPUT_GROUP_SIZE, OCCLUSION_INPUT_GROUP_SIZE, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadID.xy;

    uint2 size;
    u_ViewZ.GetDimensions(size.x, size.y);
    if (any(pixel >= size))
        return;

    const float  depth      = t_Depth[pixel];
    const float4 normal     = t_Normal[pixel];
    const float4 motion     = t_Motion[pixel];
    const bool   hasSurface = depth > 0.0;
    // Motion too large for the texture of the host is infinite in it, which the denoiser must not see.
    const bool   hasHistory = motion.z > 0.0 && all(abs(motion.xyz) < kNoHistoryMotion);

    // The denoiser mixes no surfaces of different materials.
    const float  materialID = (uint(normal.w) & OCCLUSION_UNTRACED_SURFACE) != 0u ? 1.0 : 0.0;
    const float3 direction  = hasSurface ? normalize(normal.xyz) : float3(0.0, 0.0, 1.0);

    u_ViewZ[pixel]           = hasSurface ? depth : kNoSurfaceDepth;
    u_NormalRoughness[pixel] = NRD_FrontEnd_PackNormalAndRoughness(direction, 1.0, materialID);
    u_MotionVectors[pixel]   = hasHistory ? float4(motion.xy, motion.z - depth, 0.0) : float4(kNoHistoryMotion, kNoHistoryMotion, 0.0, 0.0);
}
