#ifndef __MATERIAL_BRIDGE_HLSLI__
#define __MATERIAL_BRIDGE_HLSLI__

#include "../Config.h"
#include "../PathTracerShared.h"
#include "../MaterialTextureFootprint.hlsli"
#include "../Scene/Material/HomogeneousVolumeData.hlsli"

#ifndef RTXPT_ENABLE_MATERIAL_PSD_BRIDGE
#    define RTXPT_ENABLE_MATERIAL_PSD_BRIDGE 0
#endif

StructuredBuffer<MaterialPTData> t_PTMaterialData;

// Texture2DArray views per material texture usage: glTF color slots decode sRGB in the SRV; data slots stay linear.
// MATERIAL_TEXTURE_COUNT is the nonzero capacity of the bound table, including placeholder entries.
Texture2DArray t_BindlessTextures[MATERIAL_TEXTURE_COUNT];
SamplerState   s_MaterialSamplers[MATERIAL_SAMPLER_COUNT];

namespace Bridge
{
    MaterialPTData getMaterial(uint materialID)
    {
        return t_PTMaterialData[materialID];
    }

    // The material of the surface of subInstance: with a solid color (kSubInstanceFlagSolidColor), that color takes the
    // place of its base color, alpha and emission, and what is not glass reflects diffusely alone.
    MaterialPTData getInstanceMaterial(SubInstanceData subInstance)
    {
        MaterialPTData material = getMaterial(subInstance.MaterialID);
        if ((subInstance.Flags & kSubInstanceFlagSolidColor) != 0u)
        {
            const uint replacedByColor = kMaterialFlagHasBaseColorTexture | kMaterialFlagAlphaTested | kMaterialFlagAlphaBlend | kMaterialFlagHasEmissiveTexture;
            material.flags &= ~replacedByColor;
            material.baseColorFactor = float4(subInstance.solidColorR, subInstance.solidColorG, subInstance.solidColorB, 1.0);
            material.emissiveFactor  = float3(0.0, 0.0, 0.0);

            if ((material.flags & kMaterialFlagHasTransmission) == 0u)
            {
                material.flags &= ~(kMaterialFlagHasMetallicRoughnessTexture | kMaterialFlagHasNormalTexture);
                material.flags |= kMaterialFlagDiffuseReflectionOnly;
                material.metallicFactor  = 0.0;
                material.roughnessFactor = 1.0;
            }
        }
        if (!IsEmissiveAreaLight(subInstance, material.flags))
            material.flags &= ~kMaterialFlagEmissiveAreaLight;
        return material;
    }

    float4 sampleMaterialTexture(uint textureIndex, uint samplerIndex, float slice, float2 uv, MaterialTextureFootprint footprint)
    {
        const float2 safeUV = all(isfinite(uv)) ? uv : float2(0.0, 0.0);
        const float3 coord  = float3(safeUV, slice);
#if RTXPT_ENABLE_RAY_CONE_TEXTURE_LOD
        // Each array view supplies its own dimensions and mip range. The slice is not a derivative.
        const float4 gradients = float4(footprint.dx, footprint.dy);
        if (all(isfinite(gradients)) && any(gradients != 0.0))
            return t_BindlessTextures[NonUniformResourceIndex(textureIndex)]
                .SampleGrad(s_MaterialSamplers[NonUniformResourceIndex(samplerIndex)], coord, footprint.dx, footprint.dy);
#endif
        return t_BindlessTextures[NonUniformResourceIndex(textureIndex)]
            .SampleLevel(s_MaterialSamplers[NonUniformResourceIndex(samplerIndex)], coord, 0.0);
    }

    float4 sampleMaterialTexture(uint textureIndex, uint samplerIndex, float slice, float2 uv, MaterialTextureFootprint footprint, MaterialUVTransform transform)
    {
        footprint.dx = TransformMaterialGradient(transform, footprint.dx);
        footprint.dy = TransformMaterialGradient(transform, footprint.dy);
        return sampleMaterialTexture(textureIndex, samplerIndex, slice, TransformMaterialUV(transform, uv), footprint);
    }

    float4 getBaseColor(MaterialPTData material, float2 uv, MaterialTextureFootprint footprint)
    {
        float4 color = material.baseColorFactor;
        if ((material.flags & kMaterialFlagHasBaseColorTexture) != 0u)
            color *= sampleMaterialTexture(material.baseColorTextureIndex, MaterialSamplerIndex(material, kSamplerBaseColor),
                material.baseColorTextureSlice, uv, footprint, material.baseColorUV);
        return color;
    }

    float3 getEmission(MaterialPTData material, float2 uv, MaterialTextureFootprint footprint)
    {
        float3 emission = material.emissiveFactor;
        if ((material.flags & kMaterialFlagHasEmissiveTexture) != 0u)
            emission *= sampleMaterialTexture(material.emissiveTextureIndex, MaterialSamplerIndex(material, kSamplerEmissive),
                material.emissiveTextureSlice, uv, footprint, material.emissiveUV).rgb;
        return emission;
    }

    // MASK and stochastic BLEND share mip-zero coverage in inline, any-hit and shadow rays.
    // Ordinary color mips do not preserve the coverage of an alpha cutoff.
    float getCoverage(MaterialPTData material, float2 uv)
    {
        float alpha = 1.0;
        if ((material.flags & kMaterialFlagHasBaseColorTexture) != 0u)
            alpha = sampleMaterialTexture(material.baseColorTextureIndex, MaterialSamplerIndex(material, kSamplerBaseColor),
                material.baseColorTextureSlice, uv, MakeLevelZeroFootprint(), material.baseColorUV).a;
        return MaterialCoverage(material, alpha);
    }

    // glTF metallic-roughness packing: roughness in .g, metallic in .b, each scaled by the material factor.
    float2 getMetallicRoughness(MaterialPTData material, float2 uv, MaterialTextureFootprint footprint)
    {
        float metallic  = material.metallicFactor;
        float roughness = material.roughnessFactor;
        if ((material.flags & kMaterialFlagHasMetallicRoughnessTexture) != 0u)
        {
            const float4 mr = sampleMaterialTexture(material.metallicRoughnessTextureIndex, MaterialSamplerIndex(material, kSamplerMetallicRoughness),
                material.metallicRoughnessTextureSlice, uv, footprint, material.metallicRoughnessUV);
            roughness *= mr.g;
            metallic  *= mr.b;
        }
        return float2(metallic, roughness);
    }

    static const float3 kNeutralTangentNormal = float3(0.0, 0.0, 1.0);

    // The encoded normal map texel at uv moved by transform, before unpacking.
    float3 sampleEncodedNormal(MaterialPTData material, float2 uv, MaterialTextureFootprint footprint, MaterialUVTransform transform)
    {
        return sampleMaterialTexture(material.normalTextureIndex, MaterialSamplerIndex(material, kSamplerNormal),
                material.normalTextureSlice, uv, footprint, transform).xyz;
    }

    // Tangent-space normal unpacked to [-1, 1] with NormalScale applied to xy. Returns (0,0,1) when there is no
    // normal map, which the caller treats as "no perturbation". A normal map with scrolling layers unpacks the average
    // of one sample per layer, each at uv moved by the layer's velocity times sceneTime (x: whole periods of
    // kSceneTimePeriod, y: the rest in seconds); one without samples it once, at rest.
    float3 getTangentNormal(MaterialPTData material, float2 uv, MaterialTextureFootprint footprint, float2 sceneTime)
    {
        if ((material.flags & kMaterialFlagHasNormalTexture) == 0u)
            return kNeutralTangentNormal;

        const uint layerCount  = min(material.normalScrollLayerCount, kMaxNormalScrollLayers);
        const uint sampleCount = max(layerCount, 1u);
        float3     encoded     = 0.0;
        for (uint layer = 0u; layer < sampleCount; ++layer)
        {
            MaterialUVTransform transform = material.normalUV;
            if (layerCount != 0u)
            {
                // GetScrollOffset drops whole repeats of the texture, which are whole only in the transformed coordinates:
                // the offset is added to the translation of the transform, not to uv.
                const float2 velocity = TransformMaterialGradient(material.normalUV, NormalScrollVelocity(material, layer));
                const float2 offset   = GetScrollOffset(velocity, sceneTime);
                transform.U.z += offset.x;
                transform.V.z += offset.y;
            }
            encoded += sampleEncodedNormal(material, uv, footprint, transform);
        }
        float3 n = encoded / float(sampleCount) * 2.0 - 1.0;
        // Opposing normals can cancel in a mip. Both 127 and 128 encode zero within half
        // an RGBA8 step per channel. Reject that residual before applying normalScale.
        const float normalStep = 2.0 / 255.0;
        if (dot(n, n) <= normalStep * normalStep)
            return kNeutralTangentNormal;
        n.xy *= material.normalScale;
        const float minScaledLengthSq = 1e-8;
        const float lenSq             = dot(n, n);
        return isfinite(lenSq) && lenSq > minScaledLengthSq ? n * rsqrt(lenSq) : kNeutralTangentNormal;
    }

    float getTransmission(MaterialPTData material, float2 uv, MaterialTextureFootprint footprint)
    {
        float transmission = material.transmissionFactor;
        if ((material.flags & kMaterialFlagHasTransmissionTexture) != 0u)
            transmission *= sampleMaterialTexture(material.transmissionTextureIndex, MaterialSamplerIndex(material, kSamplerTransmission),
                material.transmissionTextureSlice, uv, footprint, material.transmissionUV).r;
        return saturate(transmission);
    }

    float getDiffuseTransmission(MaterialPTData material, float2 uv, MaterialTextureFootprint footprint)
    {
        float transmission = material.diffuseTransmissionFactor;
        if ((material.flags & kMaterialFlagHasTransmissionTexture) != 0u)
            transmission *= sampleMaterialTexture(material.transmissionTextureIndex, MaterialSamplerIndex(material, kSamplerTransmission),
                material.transmissionTextureSlice, uv, footprint, material.transmissionUV).r;
        return saturate(transmission);
    }

    float getThickness(MaterialPTData material, float2 uv, MaterialTextureFootprint footprint)
    {
        float thickness = material.thicknessFactor;
        if ((material.flags & kMaterialFlagHasThicknessTexture) != 0u)
            thickness *= sampleMaterialTexture(material.thicknessTextureIndex, MaterialSamplerIndex(material, kSamplerThickness),
                material.thicknessTextureSlice, uv, footprint, material.thicknessUV).g;
        return max(thickness, 0.0);
    }

    // The mask of a cel shaded surface: in red, the strength of its highlights; in blue, how far the normals of a face
    // turn into those of a sphere around the head. Without a texture, highlights are not masked and normals do not turn.
    float4 getCelshadeMask(MaterialPTData material, float2 uv, MaterialTextureFootprint footprint)
    {
        if ((material.flags & kMaterialFlagHasCelshadeMaskTexture) == 0u)
            return float4(1.0, 0.0, 0.0, 1.0);
        return sampleMaterialTexture(material.celshadeMaskTextureIndex, MaterialSamplerIndex(material, kSamplerCelshadeMask),
            material.celshadeMaskTextureSlice, uv, footprint, material.celshadeMaskUV);
    }

    float loadIoR(uint materialID)
    {
        MaterialPTData material = getMaterial(materialID);
        return max(material.ior, 1.0);
    }

    float loadShadowNoLFadeout(uint materialID)
    {
        MaterialPTData material = getMaterial(materialID);
        return clamp(material.shadowNoLFadeout, 0.0, 0.25);
    }

    HomogeneousVolumeData loadHomogeneousVolumeData(uint materialID)
    {
        HomogeneousVolumeData volume;
        volume.sigmaS = float3(0.0, 0.0, 0.0);
        volume.sigmaA = float3(0.0, 0.0, 0.0);
        volume.g      = 0.0;

        MaterialPTData material = getMaterial(materialID);
        if ((material.flags & kMaterialFlagHasVolume) == 0u)
            return volume;

        const float3 attenuationColor = clamp(material.volumeAttenuationColor, 1e-7, 1.0);
        const float  attenuationDistance = max(material.volumeAttenuationDistance, 1e-30);
        volume.sigmaA = -log(attenuationColor) / attenuationDistance.xxx;
        return volume;
    }

    bool isThinSurface(MaterialPTData material)
    {
        return (material.flags & kMaterialFlagThinSurface) != 0u || (material.flags & kMaterialFlagHasTransmission) == 0u;
    }

    bool isPSDExclude(MaterialPTData material)
    {
#if RTXPT_ENABLE_MATERIAL_PSD_BRIDGE
        return (material.pathDecompositionFlags & kMaterialPathDecompositionFlagPSDExclude) != 0u;
#else
        return false;
#endif
    }

    uint getPSDBlockMotionVectorsAtSurfaceType(MaterialPTData material)
    {
#if RTXPT_ENABLE_MATERIAL_PSD_BRIDGE
        return (material.pathDecompositionFlags & kMaterialPathDecompositionFlagPSDBlockMotionVectorsAtSurfaceMask) >>
            kMaterialPathDecompositionFlagPSDBlockMotionVectorsAtSurfaceShift;
#else
        return 0u;
#endif
    }

    bool isPSDBlockMotionVectorsAtSurface(MaterialPTData material)
    {
        return getPSDBlockMotionVectorsAtSurfaceType(material) != 0u;
    }

    // Read whatever RTXPT_ENABLE_MATERIAL_PSD_BRIDGE is: without it the layer that passes through glass ends on its back.
    uint getPSDDominantDeltaLobeP1(MaterialPTData material)
    {
        return (material.pathDecompositionFlags & kMaterialPathDecompositionFlagPSDDominantDeltaLobeP1Mask) >>
            kMaterialPathDecompositionFlagPSDDominantDeltaLobeP1Shift;
    }

    bool ignoreMeshTangentSpace(MaterialPTData material)
    {
#if RTXPT_ENABLE_MATERIAL_PSD_BRIDGE
        return (material.pathDecompositionFlags & kMaterialPathDecompositionFlagIgnoreMeshTangentSpace) != 0u;
#else
        return false;
#endif
    }
} // namespace Bridge

#endif // __MATERIAL_BRIDGE_HLSLI__
