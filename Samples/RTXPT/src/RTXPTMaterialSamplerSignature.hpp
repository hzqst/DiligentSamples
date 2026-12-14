/*
 *  Copyright 2026 Diligent Graphics LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 */

#pragma once

#include "PipelineResourceSignature.h"
#include "RenderDevice.h"

namespace Diligent
{

// The material sampler table of the path tracing shaders, s_MaterialSamplers[MATERIAL_SAMPLER_COUNT], has a signature
// of its own. Every variant and view of the ray tracing pass shares one binding of it per scene frame, so a table
// takes its descriptors once instead of once per pass binding.
constexpr char kRTXPTMaterialSamplersName[] = "s_MaterialSamplers";

// The ray tracing pass binds its other resources with signature zero.
constexpr Uint8 kRTXPTMaterialSamplerBindingIndex = 1;

constexpr SHADER_TYPE kRTXPTMaterialSamplerStages =
    SHADER_TYPE_RAY_GEN | SHADER_TYPE_RAY_MISS | SHADER_TYPE_RAY_CLOSEST_HIT | SHADER_TYPE_RAY_ANY_HIT;

// Creates the signature of a table of SamplerCount material samplers, visible to every ray tracing stage.
inline void CreateRTXPTMaterialSamplerSignature(IRenderDevice* pDevice, Uint32 SamplerCount, IPipelineResourceSignature** ppSignature)
{
    const PipelineResourceDesc Samplers{kRTXPTMaterialSamplerStages, kRTXPTMaterialSamplersName, SamplerCount,
                                        SHADER_RESOURCE_TYPE_SAMPLER, SHADER_RESOURCE_VARIABLE_TYPE_MUTABLE};

    PipelineResourceSignatureDesc Desc;
    Desc.Name         = "RTXPT material samplers";
    Desc.Resources    = &Samplers;
    Desc.NumResources = 1;
    Desc.BindingIndex = kRTXPTMaterialSamplerBindingIndex;
    pDevice->CreatePipelineResourceSignature(Desc, ppSignature);
}

// The size of the table of a signature created by CreateRTXPTMaterialSamplerSignature.
inline Uint32 GetRTXPTMaterialSamplerCount(const IPipelineResourceSignature* pSignature)
{
    return pSignature->GetDesc().Resources[0].ArraySize;
}

} // namespace Diligent
