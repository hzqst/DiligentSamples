// Copyright 2026 Diligent Graphics LLC
// Licensed under the Apache License, Version 2.0.
#pragma pack_matrix(row_major)

// The light that NRD denoised, as RTXPTReflectionDenoiserAttribs::pDenoisedUAV receives it.

#define NRD_HEADER_ONLY
#include "NRD.hlsli"

// Keep in sync with RTXPTNrdComputePass::kGroupSize.
#define REFLECTION_OUTPUT_GROUP_SIZE 8

Texture2D<float4> t_PackedLight;

VK_IMAGE_FORMAT("rgba16f") RWTexture2D<float4> u_Light;

[numthreads(REFLECTION_OUTPUT_GROUP_SIZE, REFLECTION_OUTPUT_GROUP_SIZE, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    const uint2 pixel = dispatchThreadID.xy;

    uint2 size;
    u_Light.GetDimensions(size.x, size.y);
    if (any(pixel >= size))
        return;

    u_Light[pixel] = float4(REBLUR_BackEnd_UnpackRadianceAndNormHitDist(t_PackedLight[pixel]).rgb, 1.0);
}
