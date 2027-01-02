#include "Config.h"

#define ENABLE_HIT_BRIDGE 1
#include "PathTracer.hlsli"
#include "BSDFs/MaterialBridge.hlsli"
#include "PathTracerCelshade.hlsli"
#include "PathTracerEmission.hlsli"

using ActiveRayPayload = PathPayload;

namespace PathTracer
{
    // The least share of the light behind a layered surface at which the denoiser follows what lies there.
    static const float kLeastFollowedTransmission = 0.5;

    // The weights of a layered surface (SeesLayeredSurface) and of what lies behind it. They add up
    // to more than 1 where the surface is additive: the BSDF gives the light from behind the share GetTransmission of its
    // whole, the surface the rest, and the throughput of the path takes GetGain.
    struct LayeredSurface
    {
        float surface;
        float background;

        float GetGain()
        {
            return surface + background;
        }

        float GetTransmission()
        {
            return background / GetGain();
        }

        // A surface of material, whose alpha is alpha, shows on its back faces where they are double sided
        // (ShowsLayerOnFrontFacesAlone). Only the camera's rays and those that follow them through delta lobes see an
        // additive one.
        static LayeredSurface make(SubInstanceData subInstance, MaterialPTData material, float alpha, bool frontFacing, PathState path)
        {
            const bool additive  = IsAdditiveSubInstance(subInstance);
            const bool showsFace = frontFacing || !ShowsLayerOnFrontFacesAlone(material);
            const bool shows     = showsFace && (!additive || path.isDeltaOnlyPath());

            LayeredSurface ret;
            ret.surface    = shows ? subInstance.opacity * alpha : 0.0;
            ret.background = additive ? 1.0 : 1.0 - ret.surface;
            return ret;
        }
    };

    inline float3 MakeFallbackTangent(float3 normal)
    {
        const float3 axis = abs(normal.x) > 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        return normalize(cross(axis, normal));
    }

    // normal turned by the unit normal tangentNormal of a normal map, in the tangent frame of tangent, whose w is its handedness.
    inline float3 ApplyTangentNormal(float3 normal, float4 tangent, float3 tangentNormal)
    {
        const float3 T            = tangent.xyz;
        const float3 B            = cross(normal, T) * tangent.w;
        const float3 mappedNormal = T * tangentNormal.x + B * tangentNormal.y + normal * tangentNormal.z;
        const float  lenSq        = dot(mappedNormal, mappedNormal);
        return lenSq > 1e-8 ? mappedNormal * rsqrt(lenSq) : normal;
    }

    inline SurfaceData LoadCurrentSurfaceData(BuiltInTriangleIntersectionAttributes Attributes,
                                              const PathState path,
                                              out float3 surfaceEmission)
    {
        const float3 rayDir    = WorldRayDirection();
        const float  coneWidth = path.rayCone.widthAt(RayTCurrent());

        float3 worldNormal  = -rayDir;
        float3 faceNormal   = -rayDir;
        float3 worldPos     = WorldRayOrigin() + rayDir * RayTCurrent();
        float3 tangent      = MakeFallbackTangent(normalize(worldNormal));
        float  tangentSign  = 1.0;
        float  roughness    = 1.0;
        float3 baseColor    = float3(1.0, 1.0, 1.0);
        float  metallic     = 0.0;
        float  transmissionFactor        = 0.0;
        float  diffuseTransmissionFactor = 0.0;
        bool   thinSurface               = true;
        float  shadowNoLFadeout                 = 0.0;
        float3 vertexNormal                     = worldNormal;
        uint   materialID                       = 0u;
        bool   frontFacing                      = true;
        float  ior                              = 1.5;
        uint   materialFlags                    = 0u;
        uint   nestedPriority                   = 14u;
        uint   psdExclude                       = 0u;
        uint   psdBlockMotionVectorsAtSurface   = 0u;
        uint   psdDominantDeltaLobeP1           = 0u;
        float  emissiveLightPdf                 = 0.0;
        uint   neeTriangleLightIndex            = 0xFFFFFFFFu;
        surfaceEmission                         = float3(0.0, 0.0, 0.0);

        const SubInstanceData subInstance = Bridge::getSubInstanceData();
        const MaterialPTData  material    = Bridge::getInstanceMaterial(subInstance);
        materialID                        = subInstance.MaterialID;

        GeometryVertexData V0;
        GeometryVertexData V1;
        GeometryVertexData V2;
        Bridge::getTriangleVertices(subInstance, PrimitiveIndex(), V0, V1, V2);

        const float2 texCoord = Bridge::interpolateTexCoord(V0, V1, V2, Attributes.barycentrics);
        const float3x3 objectToWorld = (float3x3)ObjectToWorld3x4();
        const float3   worldEdge1    = mul(objectToWorld, V1.position - V0.position);
        const float3   worldEdge2    = mul(objectToWorld, V2.position - V0.position);
        const float2   uvEdge1       = V1.texCoord0 - V0.texCoord0;
        const float2   uvEdge2       = V2.texCoord0 - V0.texCoord0;
        const MaterialTextureFootprint coneFootprint = ComputeMaterialFootprint(
            coneWidth,
            rayDir,
            worldEdge1,
            worldEdge2,
            uvEdge1,
            uvEdge2);
        // The bias only selects the texture level. The physical cone keeps propagating unbiased.
        const MaterialTextureFootprint footprint = ApplyTextureLODBias(coneFootprint, g_Const.ptConsts.texLODBias);

        // The normal on the side of the front faces: mirrored vertices wind them the other way round.
        const bool   mirrored        = HasMirroredVertices(subInstance);
        const float3 windingNormal   = Bridge::computeGeometricNormal(V0, V1, V2);
        const float3 geometricNormal = mirrored ? -windingNormal : windingNormal;
        frontFacing                  = dot(-rayDir, geometricNormal) >= 0.0;
        faceNormal                   = frontFacing ? geometricNormal : -geometricNormal;
        worldPos                     = Bridge::computeWorldHitPosition(V0, V1, V2, Attributes.barycentrics);
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        const bool hasPreviousSurface   = (subInstance.Flags & (kSubInstanceFlagPreviousRigidSurface | kSubInstanceFlagPreviousSkinnedSurface)) != 0u;
        const bool previousSurfaceValid = hasPreviousSurface && g_Const.ptConsts.resetAccumulation == 0u;
        const float3 bary = float3(1.0 - Attributes.barycentrics.x - Attributes.barycentrics.y, Attributes.barycentrics);
        float3 localPosition = V0.position * bary.x + V1.position * bary.y + V2.position * bary.z;
        if (previousSurfaceValid && (subInstance.Flags & kSubInstanceFlagPreviousSkinnedSurface) != 0u)
        {
            // Positions are already deformed in model-local space. Normal influences and the current pose must not
            // participate in this reconstruction; apply the previous entity transform exactly once below.
            const uint3 indices = Bridge::getTriangleIndices(subInstance, PrimitiveIndex()) + subInstance.PreviousVertexOffset;
            localPosition = t_SkinnedVertexBuffer[indices.x].positionAndNormalX.xyz * bary.x +
                            t_SkinnedVertexBuffer[indices.y].positionAndNormalX.xyz * bary.y +
                            t_SkinnedVertexBuffer[indices.z].positionAndNormalX.xyz * bary.z;
        }
        const float3 previousWorldPosition = previousSurfaceValid ? mul(float4(localPosition, 1.0), subInstance.PreviousTransform).xyz : worldPos;
        // Same place, pose and material as in the previous frame. A scrolling normal map turns the shading normal with
        // time, so the paths that leave the surface change even where nothing else did.
        const uint unchangedFlags = kSubInstanceFlagUnchangedSurface | kSubInstanceFlagPreviousMaterial;
        const bool previousUnchanged = previousSurfaceValid && (subInstance.Flags & unchangedFlags) == unchangedFlags &&
                                       !HasScrollingNormalMap(material);
#endif
        worldNormal                  = Bridge::interpolateNormal(V0, V1, V2, Attributes.barycentrics);
        if (dot(worldNormal, worldNormal) < 1e-6)
            worldNormal = faceNormal;
        const bool flipNormal = dot(worldNormal, faceNormal) < 0.0;
        vertexNormal = flipNormal ? -worldNormal : worldNormal;
        // The handedness of a supplied tangent frame is relative to the interpolated normal, so the normal map perturbs
        // that normal, and the flip toward the face waits until after the perturbation.
        float4 vertexTangent = 0.0;
        if ((subInstance.Flags & kSubInstanceFlagDirections) != 0u)
            vertexTangent = Bridge::interpolateTangent(subInstance, PrimitiveIndex(), Attributes.barycentrics, worldNormal);
        const bool hasVertexTangent = vertexTangent.w != 0.0;
        if (!hasVertexTangent)
            worldNormal = vertexNormal;

#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        const float3 unmappedNormal         = worldNormal;
        float3       previousScrolledNormal = 0.0.xxx;
#endif
        const float2 sceneTime     = float2(g_Const.sceneTimePeriods, g_Const.cameraPositionAndTimeRest.w);
        const float3 tangentNormal = Bridge::ignoreMeshTangentSpace(material) ? float3(0.0, 0.0, 1.0) :
            Bridge::getTangentNormal(material, texCoord, footprint, sceneTime);
        if (abs(tangentNormal.x) + abs(tangentNormal.y) > 1e-5)
        {
            const float4 worldTangent = hasVertexTangent ? vertexTangent : Bridge::computeWorldTangent(V0, V1, V2, worldNormal);
            worldNormal               = ApplyTangentNormal(worldNormal, worldTangent, tangentNormal);
        }
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        // The normal the map gave the surface in the previous frame, in the same tangent frame as that of this one.
        const bool previousMaterial = (subInstance.Flags & kSubInstanceFlagPreviousMaterial) != 0u;
        if (previousSurfaceValid && previousMaterial && HasScrollingNormalMap(material) && !Bridge::ignoreMeshTangentSpace(material))
        {
            const float3 previousTangentNormal = Bridge::getTangentNormal(material, texCoord, footprint, g_Const.previousSceneTime);
            const float4 worldTangent          = hasVertexTangent ? vertexTangent : Bridge::computeWorldTangent(V0, V1, V2, unmappedNormal);
            previousScrolledNormal             = ApplyTangentNormal(unmappedNormal, worldTangent, previousTangentNormal);
            if (hasVertexTangent && flipNormal)
                previousScrolledNormal = -previousScrolledNormal;
            previousScrolledNormal = CorrectShadingNormal(previousScrolledNormal, faceNormal, normalize(-rayDir));
        }
#endif
        // A supplied tangent frame still uses the original vertex orientation. Apply its
        // side change once, independently of how far the normal map perturbed the normal.
        if (hasVertexTangent && flipNormal)
            worldNormal = -worldNormal;

        const float3 view = normalize(-rayDir);

        const bool   celshaded     = IsCelshadeVisible(path) && subInstance.celshadeIndex != kNoCelshadeIndex;
        CelshadeData celshade      = (CelshadeData)0;
        float4       celshadeMask  = 0.0;
        float3       celshadeNormal = worldNormal;
        if (celshaded)
        {
            celshade       = t_CelshadeData[subInstance.celshadeIndex];
            celshadeMask   = Bridge::getCelshadeMask(material, texCoord, footprint);
            celshadeNormal = GetCelshadeNormal(celshade, celshadeMask, worldNormal, worldPos);
            worldNormal    = NormalizeStudioDirection(celshadeNormal);
        }
        worldNormal = CorrectShadingNormal(worldNormal, faceNormal, view);

        // Reproject the tangent after perturbation. Flipping N changes the sign needed to recover B.
        const float3 projected = vertexTangent.xyz - worldNormal * dot(vertexTangent.xyz, worldNormal);
        const float4 worldTangent = dot(projected, projected) > 1e-12 ?
            float4(normalize(projected), flipNormal ? -vertexTangent.w : vertexTangent.w) :
            Bridge::computeWorldTangent(V0, V1, V2, worldNormal);
        tangent                   = worldTangent.xyz;
        tangentSign               = worldTangent.w;

        const float2 metalRough = Bridge::getMetallicRoughness(material, texCoord, footprint);
        metallic                = metalRough.x;
        roughness               = metalRough.y;
        const float4 baseColorWithAlpha = Bridge::getBaseColor(material, texCoord, footprint);
        baseColor                       = baseColorWithAlpha.rgb;
        transmissionFactor              = Bridge::getTransmission(material, texCoord, footprint);
        diffuseTransmissionFactor       = Bridge::getDiffuseTransmission(material, texCoord, footprint);
        thinSurface                     = Bridge::isThinSurface(material);
        shadowNoLFadeout                = Bridge::loadShadowNoLFadeout(materialID);
        // RTXPT-fork single-sided emissives: only front-facing hits emit (PathTracerBridgeDonut.hlsli), keeping the
        // BSDF-hit emission consistent with the one-sided NEE TriangleLight. A two-sided emitter has a directed light
        // per side, so both faces emit. In working units, as NEE, but for what the viewer sees of a display-referred one.
        const bool emits = frontFacing || HasTwoSidedEmission(material.flags);
        if (emits)
            surfaceEmission = GetVisibleEmission(path, material.flags, Bridge::getEmission(material, texCoord, footprint) * g_Const.ptConsts.radianceScale);
        // Only the sides NEE can sample carry an emissive light pdf, keeping BSDF/NEE MIS consistent.
        if (!UseApproximateLightMIS() && emits && (material.flags & kMaterialFlagEmissiveAreaLight) != 0u)
        {
            // Full MIS looks up the same environment / analytic / triangle table as NEE.
            const uint light = EmissiveTriangleLightIndex(material.flags, PrimitiveIndex(), frontFacing);
            neeTriangleLightIndex = Bridge::getLightingControl().EnvmapQuadNodeCount + Bridge::getAnalyticLightCount() + subInstance.emissiveTriangleOffset + light;

            const float3 wp0   = mul(ObjectToWorld3x4(), float4(V0.position, 1.0));
            const float3 wp1   = mul(ObjectToWorld3x4(), float4(V1.position, 1.0));
            const float3 wp2   = mul(ObjectToWorld3x4(), float4(V2.position, 1.0));
            const float3 ng    = cross(wp1 - wp0, wp2 - wp0);
            const float  ngLen = length(ng);
            const float  area  = 0.5 * ngLen;
            if (area > 1e-9)
            {
                const float3 normal   = ng / ngLen;
                const float  cosTheta = abs(dot(normal, -rayDir));
                if (cosTheta > 2e-9)
                    emissiveLightPdf = min(kMaxSolidAnglePdf, (1.0 / area) * (RayTCurrent() * RayTCurrent()) / cosTheta);
            }
        }
        ior                             = Bridge::loadIoR(materialID);
        materialFlags                   = material.flags;

        const bool layered   = SeesLayeredSurface(subInstance, material, path.isDeltaOnlyPath());
        float      layerGain = 1.0;
        if (layered)
        {
            const float          alpha  = BlendsMaterialAlpha(subInstance, material) ? saturate(baseColorWithAlpha.a) : 1.0;
            const LayeredSurface layers = LayeredSurface::make(subInstance, material, alpha, frontFacing, path);
            surfaceEmission *= layers.surface;
            layerGain                 = layers.GetGain();
            metallic                  = 0.0;
            transmissionFactor        = layers.GetTransmission();
            diffuseTransmissionFactor = 0.0;
            // What lets no light through is a diffuse surface; the light passes any other without scattering.
            roughness = transmissionFactor > 0.0 ? 0.0 : 1.0;
            // Without glass under it, nothing bends or reflects the light, which enters no medium.
            if ((materialFlags & kMaterialFlagHasTransmission) == 0u)
            {
                ior = 1.0;
                materialFlags |= kMaterialFlagThinSurface;
            }
        }
        // Match RTXPT-fork PathTracerBridgeDonut::loadSurface: stored nested priority is
        // 1 + authored, clamped to kMaxNestedPriority. Authored priorities therefore map to
        // the [1, kMaxNestedPriority] range because InteriorList reserves 0 for empty slots
        // (and remaps a stored 0 to kMaxNestedPriority). Omitting the +1 made an authored
        // priority of 0 collapse to the *highest* priority instead of the lowest, so a
        // priority-0 dielectric (e.g. "Thin Smooth Transmission", "Smooth Glass") wrongly
        // outranked opaque geometry behind it and false-hit-rejected it (seeing the envmap
        // straight through the glass instead of the refracted wall).
        nestedPriority                  = min(InteriorList::kMaxNestedPriority, 1u + material.nestedPriority);
        psdExclude                      = Bridge::isPSDExclude(material) ? 1u : 0u;
        psdBlockMotionVectorsAtSurface  = Bridge::isPSDBlockMotionVectorsAtSurface(material) ? 1u : 0u;
        psdDominantDeltaLobeP1          = Bridge::getPSDDominantDeltaLobeP1(material);
        // The denoiser follows what lies behind a layered surface while that weighs the most.
        if (layered)
            psdDominantDeltaLobeP1 = transmissionFactor >= kLeastFollowedTransmission ? kDeltaLobeTransmissionP1 : 0u;

        worldNormal = normalize(worldNormal);
        tangent     = normalize(tangent);

        const bool diffuseOnly = layered ? transmissionFactor <= 0.0 : celshaded || (materialFlags & kMaterialFlagDiffuseReflectionOnly) != 0u;

        DenoisingLayerMaterialState mtl;
        mtl.flags                          = materialFlags;
        mtl.nestedPriority                 = nestedPriority;
        mtl.activeLobes                    = diffuseOnly ? kLobeTypeDiffuseReflection : kLobeTypeAll;
        mtl.psdExclude                     = psdExclude;
        mtl.psdBlockMotionVectorsAtSurface = psdBlockMotionVectorsAtSurface;
        mtl.psdDominantDeltaLobeP1         = psdDominantDeltaLobeP1;

        ShadingData shadingData;
        shadingData.posW        = worldPos;
        shadingData.N           = worldNormal;
        shadingData.V           = view;
        shadingData.T           = tangent;
        shadingData.B           = normalize(cross(worldNormal, tangent) * tangentSign);
        shadingData.materialID  = materialID;
        shadingData.frontFacing = frontFacing;
        shadingData.mtl         = mtl;
        shadingData.faceNCorrected    = faceNormal;
        shadingData.vertexN           = vertexNormal;
        shadingData.shadowNoLFadeout  = shadowNoLFadeout;
        shadingData.emission          = surfaceEmission;
        const float3 objectExtent = max(abs(V0.position), max(abs(V1.position), abs(V2.position)));
        const float3 extentW = mul(abs((float3x3)ObjectToWorld3x4()), objectExtent);
        shadingData.posErrorScale = max(max(abs(worldPos.x), max(abs(worldPos.y), abs(worldPos.z))),
                                       max(extentW.x, max(extentW.y, extentW.z)));
        shadingData.exteriorIoR = lpfloat(1.0);
        shadingData.interiorIoR = lpfloat(ior);

        CelshadeSurface celshadeSurface = CelshadeSurface::none();
        if (celshaded)
        {
            const bool highlighted  = (materialFlags & kMaterialFlagHasCelshadeMaskTexture) != 0u;
            const bool shadowed     = IsShadowedByCelshadeHair(celshade, path, worldPos, view, RayTCurrent());
            const uint instanceMask = GetInstanceMask(IsViewModelSubInstance(subInstance));
            baseColor               = MixHairWithFace(celshade, path, baseColor, worldPos, rayDir, RayTCurrent());
            celshadeSurface         = ShadeCelshadeSurface(celshade, celshadeMask, highlighted, baseColor, celshadeNormal, shadingData, texCoord.x, shadowed, instanceMask);
            baseColor               = celshadeSurface.albedo;
            // All of the light is reflected diffusely.
            metallic                  = 0.0;
            transmissionFactor        = 0.0;
            diffuseTransmissionFactor = 0.0;
        }

        ActiveBSDF bsdf;
        bsdf.standardData = MakeStandardBSDFData(worldNormal,
                                                 baseColor,
                                                 metallic,
                                                 roughness,
                                                 ior,
                                                 1.0,
                                                 transmissionFactor,
                                                 diffuseTransmissionFactor,
                                                 thinSurface,
                                                 frontFacing,
                                                 mtl.getActiveLobes(),
                                                 mtl.isPSDExclude(),
                                                 mtl.isPSDBlockMotionVectorsAtSurface(),
                                                 mtl.getPSDDominantDeltaLobeP1());
        if (layered)
            bsdf.standardData.SetLayered();
        bsdf.standardData.celshadeEdge   = celshadeSurface.edge;
        bsdf.standardData.celshadeNormal = celshadeNormal;
        if (celshaded)
        {
            bsdf.standardData.celshadeSunHeight = GetStudioCelshadeLightHeight(celshade.params, IsCelshadeFace(celshade));
            bsdf.standardData.ownShadowDistance = HasCelshadeHairShadow(celshade) ? celshade.ownShadowDistance : 0.0;
            bsdf.standardData.celshadeFace      = IsCelshadeFace(celshade);
        }

#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        // M2.4 supports rigid, flat reflectors. A smooth/normal-mapped or deformed reflector cannot use
        // one previous geometric plane, although a deformed terminal surface still has correspondence.
        const float3 localNormal = normalize(cross(V1.position - V0.position, V2.position - V0.position));
        const float planarNormalThreshold = 0.9999;
        const bool planar = abs(dot(normalize(V0.normal), localNormal)) > planarNormalThreshold &&
                            abs(dot(normalize(V1.normal), localNormal)) > planarNormalThreshold &&
                            abs(dot(normalize(V2.normal), localNormal)) > planarNormalThreshold &&
                            abs(dot(worldNormal, geometricNormal)) > planarNormalThreshold;
        float4 previousReflectionPlane = 0.0.xxxx;
        // What a mirror with a scrolling normal map shows moves with the map, even where the map leaves it flat.
        const bool planeKept = planar && !HasScrollingNormalMap(material);
        if (previousSurfaceValid && planeKept && (subInstance.Flags & kSubInstanceFlagPreviousRigidSurface) != 0u &&
            (subInstance.Flags & kSubInstanceFlagPreviousMaterial) != 0u)
        {
            const float3 previousEdge1 = mul(float4(V1.position - V0.position, 0.0), subInstance.PreviousTransform).xyz;
            const float3 previousEdge2 = mul(float4(V2.position - V0.position, 0.0), subInstance.PreviousTransform).xyz;
            const float3 previousNormal = normalize(cross(previousEdge1, previousEdge2));
            if (all(isfinite(previousNormal)))
                previousReflectionPlane = float4(previousNormal, -dot(previousNormal, previousWorldPosition));
        }
#endif

        return SurfaceData::make(shadingData,
                                 bsdf,
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
                                 previousWorldPosition,
                                 hasPreviousSurface,
                                 previousSurfaceValid,
                                 previousUnchanged,
                                 previousReflectionPlane,
                                 previousScrolledNormal,
#endif
                                 neeTriangleLightIndex,
                                 0xFFFFFFFFu,
                                 emissiveLightPdf,
                                 IsViewModelSubInstance(subInstance),
                                 celshadeSurface.gain,
                                 layerGain);
    }

    inline void HandleHit(inout PathState path,
                          BuiltInTriangleIntersectionAttributes Attributes,
                          const WorkingContext workingContext)
    {
        const float3 rayOrigin    = WorldRayOrigin();
        const float3 rayDir       = WorldRayDirection();
        const float  rayTCurrent  = RayTCurrent();
        float3 surfaceEmission;
        // The path is still at the ray origin. UpdatePathTravelled commits this segment once below.
        SurfaceData surfaceData = LoadCurrentSurfaceData(Attributes, path, surfaceEmission);

#if PATH_TRACER_MODE == PATH_TRACER_MODE_REFERENCE && !RTXPT_SHARC_TRAIN
        UpdatePathTravelled(path, rayOrigin, rayDir, rayTCurrent, workingContext);

#if RTXPT_NESTED_DIELECTRICS_QUALITY > 0 || defined(__INTELLISENSE__)
        if (!path.interiorList.isEmpty())
        {
            const HomogeneousVolumeData volume = Bridge::loadHomogeneousVolumeData(path.interiorList.getTopMaterialID());
            const float3 transmittance = HomogeneousVolumeSampler::evalTransmittance(volume, rayTCurrent);
            UpdatePathThroughput(path, transmittance);
        }
#endif

        const bool rejectedFalseHit = !HandleNestedDielectrics(surfaceData, path, workingContext);
        if (rejectedFalseHit)
            return;

        float3 referenceSurfaceEmission = surfaceEmission;
        const NEEBSDFMISInfo prevMISInfo = NEEBSDFMISInfo::Unpack16bit(path.GetPackedMISInfo());
        const bool didEmissiveNEE =
            prevMISInfo.LightSamplingEnabled &&
            prevMISInfo.FullSamples > 0u &&
            Bridge::getEmissiveTriangleCount() > 0u;
        if (didEmissiveNEE && path.GetBsdfScatterPdf() > 0.0)
        {
            referenceSurfaceEmission *= ComputeLightVsBSDFMISForBSDF(path.GetPixelPos(),
                                                                          surfaceData.neeTriangleLightIndex,
                                                                          path.GetBsdfScatterPdf(),
                                                                          surfaceData.emissiveLightPdf,
                                                                          prevMISInfo.CandidateSamples,
                                                                          prevMISInfo.FullSamples,
                                                                          prevMISInfo.LightSamplingIsSSC);
        }
        referenceSurfaceEmission = ApplyEmissionFireflyFilter(referenceSurfaceEmission, path, workingContext);

        if (any(referenceSurfaceEmission > 0.0))
        {
            const float3 radiance = path.GetThp() * referenceSurfaceEmission;
            const float specRadianceAvg =
                path.hasFlag(PathFlags::denoisingLayerBaseScatterDiff) ? 0.0 : Average(radiance);
            AccumulatePathRadiance(workingContext,
                                   path,
                                   radiance,
                                   specRadianceAvg,
                                   path.hasFlag(PathFlags::denoisingLayerOnBranch),
                                   ShouldCollectGISecondaryRadiance(path));
        }

        UpdatePathThroughput(path, surfaceData.GetThroughputGain().xxx);

#if RTXPT_TRACE_EFFECTS
        // The entity lights light the surfaces the camera path reaches through delta lobes alone, beside NEE
        // (PathTracerEntityLights.hlsli).
        if (path.isDeltaOnlyPath())
        {
            const float3 entityLightRadiance = path.GetThp() * EvalEntityLights(surfaceData);
            if (any(entityLightRadiance > 0.0))
                AccumulatePathRadiance(workingContext, path, entityLightRadiance, Average(entityLightRadiance), false, false);
        }
#endif

        const bool pathStopping = path.isTerminatingAtNextBounce();
        // The light feedback and the host's overlay take the distance of the first surface, not of the last bounce.
        if (path.getVertexIndex() == 1)
            Bridge::ExportSurface(path, surfaceData, path.GetSceneLength(), float3(0.0, 0.0, 0.0));

        if (pathStopping)
        {
            path.terminate();
            return;
        }

        UpdatePathThroughput(path, path.GetThpRuRuCorrection().xxx);

        const PathState preScatterPath = path;
        BSDFSample bs;
        const bool scatterValid = GenerateScatterRay(surfaceData, path, workingContext, bs);

        SampleGenerator sgDirect = SampleGenerator_makeStateless(preScatterPath.GetPixelPos(),
                                                                 preScatterPath.getVertexIndex(),
                                                                 Bridge::getSampleIndex(),
                                                                 kSampleEffect_NEELightSampler);
        NEEResult neeResult = HandleNEE(preScatterPath, surfaceData, sgDirect, workingContext);
        path.SetPackedMISInfo_ThpRuRuCorrection(neeResult.BSDFMISInfo.Pack16bit(), path.GetThpRuRuCorrection());
        AccumulateNEERadiance(workingContext, path, preScatterPath, neeResult);

        if (!scatterValid)
        {
            path.terminate();
            return;
        }

        const bool shouldTerminate = HasFinishedSurfaceBounces(path.getVertexIndex() + 1,
                                                               path.getCounter(PackedCounters::DiffuseBounces));
        if (shouldTerminate)
        {
            path.setTerminateAtNextBounce();
        }
        else if (!HandleRussianRoulette(path, preScatterPath, workingContext))
        {
            return;
        }
#else
        HandleHit(path, surfaceData, surfaceEmission, rayOrigin, rayDir, rayTCurrent, workingContext);
        return;
#endif
    }
}

[shader("closesthit")]
void main(inout ActiveRayPayload Payload,
          in BuiltInTriangleIntersectionAttributes Attributes)
{
    PathState path = PathPayload::unpack(Payload);
    PathTracer::WorkingContext workingContext = GetWorkingContext();
    PathTracer::HandleHit(path, Attributes, workingContext);
    Payload = PathPayload::pack(path);
}

// RTXPT-Port Phase R2 (done): emissive triangles feed area-light NEE + MIS with GPU-baked textured radiance
// (EmissiveTriangleBuild.hlsl), are one-sided like RTXPT-fork's TriangleLight (front-face gated NEE/MIS/emission),
// and are importance-sampled per-triangle proportional to power via the GPU proxy build (LightProxyBuild.hlsl).
// Deviations from RTXPT-fork: the per-triangle proxy scatter uses a single atomic running offset instead of
// upstream's prefix-sum + task system (identical proxy distribution); emissive triangles live in a separate
// buffer rather than the unified AnalyticLightData light buffer; and the proxy build runs on scene/lights
// change rather than every frame, so animated emissive radiance is not re-weighted per frame.
