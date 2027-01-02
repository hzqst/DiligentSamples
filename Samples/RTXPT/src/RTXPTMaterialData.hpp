/*
 *  Copyright 2026 Diligent Graphics LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 */

#pragma once

#include <algorithm>
#include <climits>
#include <cstddef>

#include "BasicMath.hpp"

namespace Diligent
{

// Two affine rows. Keep in sync with MaterialUVTransform in PathTracerShared.h.
struct RTXPTMaterialUVTransform
{
    float4 U = {1, 0, 0, 0};
    float4 V = {0, 1, 0, 0};
};

// One byte per material texture usage, least significant first. Keep in sync with kSampler* in PathTracerShared.h.
enum class RTXPTSamplerSlot : Uint32
{
    BaseColor,
    MetallicRoughness,
    Normal,
    Emissive,
    Transmission,
    Thickness,
    CelshadeMask,
    Count
};
// Keep in sync with MaterialSamplerIndex in PathTracerShared.h.
constexpr Uint32 kMaterialSamplerBits     = 8;
constexpr Uint32 kMaterialSamplerCapacity = 1u << kMaterialSamplerBits;
constexpr Uint32 kMaterialSamplerMask     = kMaterialSamplerCapacity - 1;
constexpr Uint32 kSamplersPerWord         = sizeof(Uint32) * CHAR_BIT / kMaterialSamplerBits;
constexpr Uint32 kSamplerIndexWords       = (static_cast<Uint32>(RTXPTSamplerSlot::Count) + kSamplersPerWord - 1) / kSamplersPerWord;
// The scrolling layers of a normal map: one texture coordinate velocity per layer, two layers per float4. Keep in sync
// with kMaxNormalScrollLayers and kNormalScrollLayersPerVector in PathTracerShared.h.
constexpr Uint32 kMaxNormalScrollLayers       = 4;
constexpr Uint32 kNormalScrollLayersPerVector = 2;
constexpr Uint32 kNormalScrollVelocityVectors = kMaxNormalScrollLayers / kNormalScrollLayersPerVector;
static_assert(kMaxNormalScrollLayers % kNormalScrollLayersPerVector == 0, "Every normal scroll velocity vector holds whole layers");

// GPU material record consumed by the reference path tracer (mirrors MaterialPTData in PathTracer/PathTracerShared.h).
// One entry per GLTF material; the closest-hit / any-hit shaders index it via SubInstanceData::MaterialID.
// All texture indices/slices reference the shared bindless table, with separate glTF color/data bindings.
struct MaterialPTData
{
    float4 baseColorFactor = float4{1, 1, 1, 1};

    float3 emissiveFactor = float3{0, 0, 0};
    float  alphaCutoff    = 0.5f;

    Uint32 flags                 = 0;
    Uint32 baseColorTextureIndex = 0;
    Uint32 emissiveTextureIndex  = 0;
    float  metallicFactor        = 1.0f;

    float  roughnessFactor               = 1.0f;
    float  baseColorTextureSlice         = 0.0f;
    float  emissiveTextureSlice          = 0.0f;
    Uint32 metallicRoughnessTextureIndex = 0;

    float  metallicRoughnessTextureSlice = 0.0f;
    Uint32 normalTextureIndex            = 0;
    float  normalTextureSlice            = 0.0f;
    float  normalScale                   = 1.0f;

    float transmissionFactor        = 0.0f; // offset 80
    float diffuseTransmissionFactor = 0.0f; // offset 84
    float ior                       = 1.5f; // offset 88
    float thicknessFactor           = 0.0f; // offset 92

    float3 volumeAttenuationColor    = float3{1, 1, 1};  // offset 96
    float  volumeAttenuationDistance = 3.402823466e+38f; // offset 108

    Uint32 transmissionTextureIndex = 0;    // offset 112
    float  transmissionTextureSlice = 0.0f; // offset 116
    Uint32 thicknessTextureIndex    = 0;    // offset 120
    float  thicknessTextureSlice    = 0.0f; // offset 124

    // RTXPT-fork authored priority: 0 is the special highest-priority value; 14 is the default/max authored value.
    Uint32 nestedPriority         = 14;   // offset 128
    Uint32 pathDecompositionFlags = 0;    // offset 132
    float  shadowNoLFadeout       = 0.0f; // offset 136
    // The layers the normal map is sampled in, 0 to kMaxNormalScrollLayers: 0 samples it once, at rest; more average
    // one sample per layer, each moved by its velocity in normalScrollVelocities times the frame time.
    Uint32 normalScrollLayerCount = 0; // offset 140

    RTXPTMaterialUVTransform baseColorUV;         // offset 144
    RTXPTMaterialUVTransform metallicRoughnessUV; // offset 176
    RTXPTMaterialUVTransform normalUV;            // offset 208
    RTXPTMaterialUVTransform emissiveUV;          // offset 240
    RTXPTMaterialUVTransform transmissionUV;      // offset 272
    RTXPTMaterialUVTransform thicknessUV;         // offset 304

    Uint32 samplerIndices[kSamplerIndexWords] = {}; // offset 336, assigned by the frame builder
    // The mask of a cel shaded surface (RTXPTInstanceDesc::pCelshades): in red, the strength of its highlights; in blue,
    // how far the normals of a face turn into those of a sphere around the head. A surface without one has no stepped
    // highlight.
    Uint32 celshadeMaskTextureIndex = 0;    // offset 344
    float  celshadeMaskTextureSlice = 0.0f; // offset 348

    // The texture coordinate velocity of each normal map layer, in the mesh's texture coordinates per second (before
    // normalUV): layer 2i in .xy and layer 2i + 1 in .zw of vector i.
    float4 normalScrollVelocities[kNormalScrollVelocityVectors] = {}; // offset 352

    RTXPTMaterialUVTransform celshadeMaskUV; // offset 384
};
static_assert(offsetof(MaterialPTData, baseColorUV) == 144 && offsetof(MaterialPTData, metallicRoughnessUV) == 176 &&
                  offsetof(MaterialPTData, normalUV) == 208 && offsetof(MaterialPTData, emissiveUV) == 240 &&
                  offsetof(MaterialPTData, transmissionUV) == 272 && offsetof(MaterialPTData, thicknessUV) == 304 &&
                  offsetof(MaterialPTData, samplerIndices) == 336 && offsetof(MaterialPTData, normalScrollVelocities) == 352 &&
                  offsetof(MaterialPTData, celshadeMaskTextureIndex) == 344 && offsetof(MaterialPTData, celshadeMaskTextureSlice) == 348 && offsetof(MaterialPTData, celshadeMaskUV) == 384 &&
                  sizeof(MaterialPTData) == 416,
              "MaterialPTData layout must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, baseColorFactor) == 0,
              "MaterialPTData baseColorFactor offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, emissiveFactor) == 16,
              "MaterialPTData emissiveFactor offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, alphaCutoff) == 28,
              "MaterialPTData alphaCutoff offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, flags) == 32,
              "MaterialPTData flags offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, roughnessFactor) == 48,
              "MaterialPTData roughnessFactor offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, metallicRoughnessTextureIndex) == 60,
              "MaterialPTData metallicRoughnessTextureIndex offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, metallicRoughnessTextureSlice) == 64,
              "MaterialPTData metallicRoughnessTextureSlice offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, normalTextureIndex) == 68,
              "MaterialPTData normalTextureIndex offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, normalScale) == 76,
              "MaterialPTData normalScale offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, transmissionFactor) == 80,
              "MaterialPTData transmissionFactor offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, diffuseTransmissionFactor) == 84,
              "MaterialPTData diffuseTransmissionFactor offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, ior) == 88,
              "MaterialPTData ior offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, thicknessFactor) == 92,
              "MaterialPTData thicknessFactor offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, volumeAttenuationColor) == 96,
              "MaterialPTData volumeAttenuationColor offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, volumeAttenuationDistance) == 108,
              "MaterialPTData volumeAttenuationDistance offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, transmissionTextureIndex) == 112,
              "MaterialPTData transmissionTextureIndex offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, transmissionTextureSlice) == 116,
              "MaterialPTData transmissionTextureSlice offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, thicknessTextureIndex) == 120,
              "MaterialPTData thicknessTextureIndex offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, thicknessTextureSlice) == 124,
              "MaterialPTData thicknessTextureSlice offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, nestedPriority) == 128,
              "MaterialPTData nestedPriority offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, pathDecompositionFlags) == 132,
              "MaterialPTData pathDecompositionFlags offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, shadowNoLFadeout) == 136,
              "MaterialPTData shadowNoLFadeout offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(MaterialPTData, normalScrollLayerCount) == 140,
              "MaterialPTData normalScrollLayerCount offset must match PathTracer/PathTracerShared.h");

// The texture coordinate velocity of the normal map layer at index Layer (MaterialPTData::normalScrollVelocities). Mirrors
// NormalScrollVelocity in PathTracerShared.h.
inline float2 GetNormalScrollVelocity(const MaterialPTData& Data, Uint32 Layer)
{
    const float4& Vector = Data.normalScrollVelocities[Layer / kNormalScrollLayersPerVector];
    return Layer % kNormalScrollLayersPerVector == 0 ? float2{Vector.x, Vector.y} : float2{Vector.z, Vector.w};
}

// Replaces the texture coordinate velocity of the normal map layer at index Layer.
inline void SetNormalScrollVelocity(MaterialPTData& Data, Uint32 Layer, const float2& Velocity)
{
    float4& Vector = Data.normalScrollVelocities[Layer / kNormalScrollLayersPerVector];
    if (Layer % kNormalScrollLayersPerVector == 0)
    {
        Vector.x = Velocity.x;
        Vector.y = Velocity.y;
    }
    else
    {
        Vector.z = Velocity.x;
        Vector.w = Velocity.y;
    }
}

// Replaces the sampler table index of one texture usage. Mirrors MaterialSamplerIndex in PathTracerShared.h.
inline void SetMaterialSamplerIndex(MaterialPTData& Data, RTXPTSamplerSlot Slot, Uint32 SamplerIndex)
{
    const Uint32 Byte  = static_cast<Uint32>(Slot);
    const Uint32 Shift = (Byte % kSamplersPerWord) * kMaterialSamplerBits;
    Uint32&      Word  = Data.samplerIndices[Byte / kSamplersPerWord];
    Word               = (Word & ~(kMaterialSamplerMask << Shift)) | ((SamplerIndex & kMaterialSamplerMask) << Shift);
}

// Flag bits for MaterialPTData::flags. Keep in sync with kMaterialFlag* in PathTracer/PathTracerShared.h.
constexpr Uint32 kMaterialFlag_HasBaseColorTexture         = 0x1u;
constexpr Uint32 kMaterialFlag_AlphaTested                 = 0x2u;
constexpr Uint32 kMaterialFlag_HasEmissiveTexture          = 0x4u;
constexpr Uint32 kMaterialFlag_HasMetallicRoughnessTexture = 0x8u;
constexpr Uint32 kMaterialFlag_HasNormalTexture            = 0x10u;
constexpr Uint32 kMaterialFlag_EmissiveAreaLight           = 0x20u;
constexpr Uint32 kMaterialFlag_HasTransmission             = 0x40u;
constexpr Uint32 kMaterialFlag_HasTransmissionTexture      = 0x80u;
constexpr Uint32 kMaterialFlag_HasVolume                   = 0x100u;
constexpr Uint32 kMaterialFlag_HasThicknessTexture         = 0x200u;
constexpr Uint32 kMaterialFlag_ThinSurface                 = 0x400u;
constexpr Uint32 kMaterialFlag_ExcludeFromNEE              = 0x1000u;
constexpr Uint32 kMaterialFlag_AlphaBlend                  = 0x2000u;
constexpr Uint32 kMaterialFlag_CullBackFaces               = 0x4000u;
constexpr Uint32 kMaterialFlag_TwoSidedEmission            = 0x8000u;
// Opt in to factor * texture coverage. Authored texture-only cutouts retain their original cutoff.
constexpr Uint32 kMaterialFlag_UseBaseColorAlpha      = 0x10000u;
constexpr Uint32 kMaterialFlag_HasCelshadeMaskTexture = 0x20000u;
// The viewer sees the emission as the display exposure of the view would show it at an exposure of 1, whatever the
// exposure is. The light the surface gives the scene stays that of its emission.
constexpr Uint32 kMaterialFlag_DisplayReferredEmission = 0x40000u;
// The surface reflects light diffusely alone, without the specular reflection of a dielectric (KHR_materials_specular
// with a specularFactor of 0). Only for materials without metalness and transmission.
constexpr Uint32 kMaterialFlag_DiffuseReflectionOnly = 0x80000u;
// The back faces occlude the rays that find shadows, though kMaterialFlag_CullBackFaces lets all others through them: a ray
// that starts within a closed mesh, as on the ground a foot sinks into, is in its shadow. No effect without that flag.
constexpr Uint32 kMaterialFlag_DoubleSidedOcclusion = 0x100000u;
// The base color of a transmissive material is that of a surface over it, not the tint of the light it lets through: the
// opacity and blend of the instance say how much the surface shows (RTXPTInstanceBlend). Only with
// kMaterialFlag_HasTransmission.
constexpr Uint32 kMaterialFlag_SurfaceOverTransmission = 0x200000u;
// The opacity and blend of an instance leave the material as it is (RTXPTSceneInstanceState::IsBlended): one that hides
// its surfaces keeps hiding them in a solid color. For the host alone.
constexpr Uint32 kMaterialFlag_IgnoreInstanceBlend = 0x400000u;
// The surface shows on its back faces as well (glTF's doubleSided) where it is layered (RTXPTSceneInstanceState::IsLayered),
// which shows the others on their front faces alone. No effect with kMaterialFlag_HasTransmission, whose back faces the light
// passes, and not together with kMaterialFlag_CullBackFaces.
constexpr Uint32 kMaterialFlag_DoubleSided = 0x800000u;
// The flags besides coverage that decide which surfaces a ray hits. Any-hit filtering applies them.
constexpr Uint32 kMaterialVisibilityFlags = kMaterialFlag_CullBackFaces | kMaterialFlag_ExcludeFromNEE | kMaterialFlag_DoubleSidedOcclusion;

// Flag bits for MaterialPTData::pathDecompositionFlags. Keep in sync with PathTracer/PathTracerShared.h.
constexpr Uint32 kMaterialPathDecompositionFlag_PSDExclude                          = 0x1u;
constexpr Uint32 kMaterialPathDecompositionFlag_PSDBlockMotionVectorsAtSurfaceMask  = 0x6u;
constexpr Uint32 kMaterialPathDecompositionFlag_PSDBlockMotionVectorsAtSurfaceShift = 1u;
constexpr Uint32 kMaterialPathDecompositionFlag_IgnoreMeshTangentSpace              = 0x8u;
constexpr Uint32 kMaterialPathDecompositionFlag_PSDDominantDeltaLobeP1Mask          = 0xF0u;
constexpr Uint32 kMaterialPathDecompositionFlag_PSDDominantDeltaLobeP1Shift         = 4u;

// The index of the delta lobe that passes through a surface. Keep in sync with evalDeltaLobes in PathTracer/BSDFs/BxDF.hlsli.
constexpr Uint32 kDeltaLobe_Transmission = 0u;

// Makes what lies behind the surface its dominant delta lobe: the denoising layer that passes through goes on past a
// further surface, such as the back of a pane, when no layer is free. It would end there otherwise, and the denoiser would
// blur the textures behind the glass as noise. The motion vectors and depth of the pixel are then those of what lies behind.
inline void SetTransmissionDominant(MaterialPTData& Data)
{
    Data.pathDecompositionFlags &= ~kMaterialPathDecompositionFlag_PSDDominantDeltaLobeP1Mask;
    Data.pathDecompositionFlags |= (kDeltaLobe_Transmission + 1u) << kMaterialPathDecompositionFlag_PSDDominantDeltaLobeP1Shift;
}

// Whether the normal map of the material moves with time: it perturbs the normal and a layer of it has a velocity.
// Mirrors HasScrollingNormalMap in PathTracerShared.h.
inline bool HasScrollingNormalMap(const MaterialPTData& Data)
{
    if ((Data.flags & kMaterialFlag_HasNormalTexture) == 0u || Data.normalScale == 0.0f)
        return false;
    const Uint32 LayerCount = std::min(Data.normalScrollLayerCount, kMaxNormalScrollLayers);
    for (Uint32 Layer = 0; Layer < LayerCount; ++Layer)
    {
        if (GetNormalScrollVelocity(Data, Layer) != float2{0, 0})
            return true;
    }
    return false;
}

} // namespace Diligent
