#ifndef __PATH_TRACER_HLSLI__
#define __PATH_TRACER_HLSLI__

#include "Config.h"
#include "PathTracerBridge.hlsli"
#include "PathTracerVisibility.hlsli"
#include "PathTracerHelpers.hlsli"
#include "Lighting/EnvMap.hlsli"
#include "Lighting/LightSampler.hlsli"
#include "BSDFs/BxDF.hlsli"
#include "Utils/StatelessSampleGenerators.hlsli"
#include "Rendering/Volumes/HomogeneousVolumeSampler.hlsli"
#include "PathTracerNestedDielectrics.hlsli"

#include "PathState.hlsli"
#include "PathPayload.hlsli"
#include "PathTracerSHaRC.hlsli"

#if PATH_TRACER_MODE != PATH_TRACER_MODE_REFERENCE || defined(__INTELLISENSE__)
#    include "PathTracerDenoisingLayers.hlsli"
#endif

static const float kVisibilityRayTMin = 0.0;
static const float kVisibilityRayTMax = 1e30;
// The occluder distance of an unoccluded sun shadow ray, NRD_FP16_MAX: SIGMA reads at least this as no occluder.
static const float kSunShadowMissDistance = 65504.0;

// Production pipelines specialize these settings, as in RTXPT-fork. Retain
// runtime defaults for shader consumers that do not supply the permutation.
#ifndef RTXPT_NEE_FULL_SAMPLE_COUNT
#define RTXPT_NEE_FULL_SAMPLE_COUNT min(RTXPT_LIGHTING_MAX_SAMPLE_COUNT, g_Const.ptConsts.NEEFullSamples)
#endif
#ifndef RTXPT_NEE_TOTAL_CANDIDATE_SAMPLE_COUNT
#define RTXPT_NEE_TOTAL_CANDIDATE_SAMPLE_COUNT max(1u, min(RTXPT_LIGHTING_MAX_SAMPLE_COUNT, g_Const.ptConsts.NEECandidateSamples))
#endif

namespace PathTracer
{
    static const float kSpecularRoughnessThreshold = 0.25;

    inline PathState EmptyPathInitialize(uint2 pixelPos, float pixelConeSpreadAngle);

    // The TLAS instance mask of the rays leaving a vertex: the rays leaving the camera or a view model see view models
    // (PathFlags::seesViewModels), the others do not, so a view model shows in its own reflections and shadows but not
    // in those of the rest of the scene.
    inline uint GetInstanceMask(bool seesViewModels)
    {
        return seesViewModels ? g_Const.ptConsts.cameraInstanceInclusionMask : g_Const.ptConsts.worldInstanceInclusionMask;
    }

    // instanceMask without what the view hides from its camera only (RTXPTViewInstanceMasks), such as the body of a first
    // person view. The surfaces that body covers show, those under its feet nearly black where the ambient light meets it:
    // it casts the shadows of lights and shows in reflections, but takes no ambient light.
    inline uint GetAmbientInstanceMask(uint instanceMask)
    {
        return instanceMask & g_Const.ptConsts.cameraInstanceInclusionMask;
    }

    // The TLAS instance mask of the next ray of path, which leaves the camera or was scattered. A path only transmitted since
    // the camera, as into water, does not meet what the view hides from its camera only; one reflected on its way does.
    inline uint GetScatterInstanceMask(const PathState path)
    {
        const uint instanceMask     = GetInstanceMask(path.hasFlag(PathFlags::seesViewModels));
        const bool scatteredDiffuse = !path.wasScatterSpecular() && !path.wasScatterDelta();
        const bool seenByCamera     = path.isTransmissionOnlyPath();
        return (scatteredDiffuse || seenByCamera) ? GetAmbientInstanceMask(instanceMask) : instanceMask;
    }

#if !RTXPT_USE_INLINE_VISIBILITY
    inline PathPayload MakeVisibilityPayload(uint2 pixelPos)
    {
        PathState visibilityPath = EmptyPathInitialize(pixelPos, 0.0);
        visibilityPath.setActive();
        visibilityPath.clearHit();
#if PATH_TRACER_MODE != PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        visibilityPath.SetL(float4(0.0, 0.0, 0.0, 0.0));
#endif
        visibilityPath.SetThp(float3(0.0, 0.0, 0.0));
        return PathPayload::pack(visibilityPath);
    }
#endif

    // Whether nothing shadows origin from a light tMax away in direction dir. Occluders nearer than ownShadowDistance
    // (SurfaceBSDFData::ownShadowDistance) are ignored, so a light nearer than it is visible.
    bool TraceVisibilityRay(float3 origin, float3 dir, float ownShadowDistance, float tMax, uint instanceMask)
    {
        if (tMax <= kVisibilityRayTMin)
            return false;
        if (tMax <= ownShadowDistance)
            return true;

        RayDesc ray;
        ray.Origin    = origin;
        ray.Direction = dir;
        ray.TMin      = max(kVisibilityRayTMin, ownShadowDistance);
        ray.TMax      = tMax;

#if RTXPT_USE_INLINE_VISIBILITY
        return Bridge::traceVisibilityRay(ray, instanceMask);
#else
        PathPayload payload = MakeVisibilityPayload(Bridge::getPixelPosition());
        TraceRay(t_SceneBVH,
                 RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER,
                 instanceMask,
                 RTXPT_VISIBILITY_RAY_INDEX,
                 RTXPT_HIT_GROUP_STRIDE,
                 RTXPT_VISIBILITY_RAY_INDEX,
                 ray,
                 payload);
        return !PathPayload::unpack(payload).isActive();
#endif
    }

#if PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS || defined(__INTELLISENSE__)
    // The distance to the closest occluder of a visibility ray, or kSunShadowMissDistance when nothing occludes it.
    // visible is false for any occluder, including one beyond kSunShadowMissDistance whose distance is clamped. Occluders
    // nearer than ownShadowDistance (SurfaceBSDFData::ownShadowDistance) are ignored.
    float TraceVisibilityRayHitDistance(float3 origin, float3 dir, float ownShadowDistance, float tMax, uint instanceMask, out bool visible)
    {
        RayDesc ray;
        ray.Origin    = origin;
        ray.Direction = dir;
        ray.TMin      = max(kVisibilityRayTMin, ownShadowDistance);
        ray.TMax      = tMax;

#if RTXPT_USE_INLINE_VISIBILITY
        return Bridge::traceVisibilityRayHitDistance(ray, instanceMask, kSunShadowMissDistance, visible);
#else
        // Unlike TraceVisibilityRay, the closest hit runs: it stores the hit distance in the first payload word.
        PathPayload payload = MakeVisibilityPayload(Bridge::getPixelPosition());
        TraceRay(t_SceneBVH,
                 RAY_FLAG_NONE,
                 instanceMask,
                 RTXPT_VISIBILITY_RAY_INDEX,
                 RTXPT_HIT_GROUP_STRIDE,
                 RTXPT_VISIBILITY_RAY_INDEX,
                 ray,
                 payload);
        visible = !PathPayload::unpack(payload).isActive();
        return visible ? kSunShadowMissDistance : min(asfloat(payload.packed[0].x), kSunShadowMissDistance);
#endif
    }
#endif

    float3 MakeVisibilityOrigin(float3 hitPos, float3 faceNormal, float3 shadingNormal, float3 dir, float posErrorScale)
    {
        const float side = dot(shadingNormal, dir) >= 0.0 ? 1.0 : -1.0;
        return ComputeRayOrigin(hitPos, faceNormal * side, posErrorScale);
    }

    // The shading normal by which a visibility ray toward a light picks its side of the surface (MakeVisibilityOrigin): of
    // a cel shaded surface, the one EvalLightBSDFValueComponents lights it by, for a light that BSDF rays cannot hit. A
    // face may take light from behind its normals (GetLocalLightShare): the ray leaves the side of the triangle, whose normal
    // is faceNormal, that it goes to, so that it does not meet the triangle itself.
    float3 GetLightVisibilityNormal(SurfaceBSDFData bsdfData, float3 faceNormal, bool sampleableByBSDF)
    {
        if (!bsdfData.IsCelshaded() || sampleableByBSDF)
            return bsdfData.N;

        return bsdfData.celshadeFace ? faceNormal : bsdfData.celshadeNormal;
    }

    float ComputeShadowNoLFadeout(float3 lightDir, float3 vertexNormal, float shadowNoLFadeout)
    {
        return shadowNoLFadeout > 0.0 ?
            ComputeLowGrazingAngleFalloff(lightDir, vertexNormal, shadowNoLFadeout, 2.0 * shadowNoLFadeout) :
            1.0;
    }

    // ComputeShadowNoLFadeout for a local light: none on a face, which may take light from behind its triangle
    // (GetLocalLightShare), unless BSDF rays hit the light too.
    float ComputeLocalLightNoLFadeout(SurfaceBSDFData bsdfData, float3 lightDir, float3 vertexNormal, float shadowNoLFadeout, bool sampleableByBSDF)
    {
        const bool lightsFace = bsdfData.celshadeFace && !sampleableByBSDF;
        return lightsFace ? 1.0 : ComputeShadowNoLFadeout(lightDir, vertexNormal, shadowNoLFadeout);
    }

    // The sun of RTXPTSunConstants as a directional light. The sun is neither in the environment nor in the light list:
    // every surface that runs NEE samples it on its own, and BSDF rays see its disk only where their vertex did not
    // (EvalSunDisk), so its samples need no BSDF MIS.
    AnalyticLightData LoadSunLight()
    {
        PolymorphicLightInfoFull light = (PolymorphicLightInfoFull)0;
        light.Base                     = Bridge::getSun().Light;
        return UnpackAnalyticLight(light);
    }

    // The irradiance that the whole disk of sun gives a surface facing it, in scene units.
    float3 GetSunIrradiance(AnalyticLightData sun)
    {
        return max(sun.colorType.rgb, float3(0.0, 0.0, 0.0)) * max(sun.shaping.w, 0.0);
    }

    // Whether a ray leaving the scene sees the sun disk: rays from the camera, from a delta scatter or from a vertex
    // that did not sample the sun (no NEE, or past the NEE bounces of Reference), because NEE gives the sunlight of
    // the other scatters. BUILD follows camera and delta rays alone.
    bool SeesSunDisk(const PathState path)
    {
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        return true;
#else
        return path.hasFlag(PathFlags::delta) || !NEEBSDFMISInfo::Unpack16bit(path.GetPackedMISInfo()).SunSampled;
#endif
    }

    // The radiance of the sun disk in the direction of a ray that leaves the scene and SeesSunDisk.
    float3 EvalSunDisk(const PathState path, float3 rayDir)
    {
        if (Bridge::getSun().Enabled == 0u || !SeesSunDisk(path))
            return float3(0.0, 0.0, 0.0);

        const AnalyticLightData sun = LoadSunLight();
        float3                  axis;
        if (!tryNormalize(-sun.directionRange.xyz, axis))
            return float3(0.0, 0.0, 0.0);

        const bool bInDisk = IsInDirectionalLightDisk(sun, axis, rayDir);
        return bInDisk ? max(sun.colorType.rgb, float3(0.0, 0.0, 0.0)) * g_Const.ptConsts.radianceScale : float3(0.0, 0.0, 0.0);
    }

    // Whether the path is at the surface of layer 0, where Fill starts: on the ray Fill replays to it
    // (FirstHitFromVBuffer) or at its hit, before a scatter leaves the layer. Never outside Fill.
    bool IsAtLayer0Surface(const PathState path)
    {
#if PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS
        return path.hasFlag(PathFlags::denoisingLayerOnPlane) && path.getDenoisingLayerIndex() == 0u &&
            path.getCounter(PackedCounters::BouncesFromDenoisingLayer) == 0u;
#else
        return false;
#endif
    }

#if PATH_TRACER_MODE != PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
    float ComputeLightVsBSDFMISForLightSample(DirectLightSample sample, uint fullSamples, uint candidates, float thisPdf, float otherPdf, float bsdfPdf)
    {
        if (!sample.sampleableByBSDF || bsdfPdf <= 0.0)
            return 1.0;

        if (UseApproximateLightMIS())
            return LightVsBSDFMISApprox(bsdfPdf, candidates, fullSamples, true);
        const float lightPdf = (thisPdf + otherPdf) * float(fullSamples) * sample.solidAnglePdf;
        return EvalLightSamplingMIS(1.0, lightPdf, 1.0, bsdfPdf);
    }

    // The components of the BSDF for the light of a sample: one that BSDF rays can hit too takes EvalBSDFValueComponents, any
    // other one EvalLightBSDFValueComponents.
    void EvalSampledLightBSDFValueComponents(SurfaceBSDFData bsdfData, float3 wo, DirectLightSample sample, out float3 diffuse, out float3 specular)
    {
        if (sample.sampleableByBSDF)
            EvalBSDFValueComponents(bsdfData, wo, sample.dir, diffuse, specular);
        else
            EvalLightBSDFValueComponents(bsdfData, wo, sample.dir, diffuse, specular);
    }

    DirectLightSample GenerateDirectLightSample(SurfaceBSDFData bsdfData, float3 hitPos, float3 wo,
                                                uint2 pixelPos, bool coherent, uint candidateSamples, inout SampleGenerator sg)
    {
        uint localCount, globalCount;
        GetCandidateSampleCounts(Bridge::getLightingControl(), coherent && HasLocalLightSampling(Bridge::getLightingControl()),
                                 candidateSamples, localCount, globalCount);

        NEEWeightedReservoirSampler wrs = NEEWeightedReservoirSampler::make();
        for (uint candidateIndex = 0u; candidateIndex < candidateSamples; ++candidateIndex)
        {
            DirectLightSample candidate = GenerateDirectLightCandidate(hitPos, pixelPos, candidateIndex >= globalCount, sg);
            const float weight = EvalDirectLightCandidateWeight(candidate, bsdfData, wo);
            wrs.Add(sampleNext1D(sg), candidate, weight);
        }

        const float candidateProbability = wrs.CandidateProbability();
        if (candidateProbability <= 0.0)
            return DirectLightSample_make_empty();

        // Match RTXPT-fork GenerateLightSample: finish reservoir normalization here.
        DirectLightSample picked = wrs.candidate;
        picked.radianceOverPdf /= candidateProbability;
        return picked;
    }

    float3 SampleDirectLightNEE(SurfaceBSDFData bsdfData, float3 hitPos, float3 faceNormal, float3 vertexNormal,
                                float posErrorScale, float shadowNoLFadeout, float3 wo, uint2 pixelPos, inout SampleGenerator sg,
                                float fireflyFilterK, bool coherent, float3 pathThroughput, uint instanceMask, out float specularRadianceAvg)
    {
        specularRadianceAvg = 0.0;

        const uint fullSamples = RTXPT_NEE_FULL_SAMPLE_COUNT;
        if (fullSamples == 0u || Bridge::getTotalLightCount() == 0u)
            return float3(0.0, 0.0, 0.0);

        const uint candidateSamples = RTXPT_NEE_TOTAL_CANDIDATE_SAMPLE_COUNT;
        float3 result = float3(0.0, 0.0, 0.0);
        for (uint sampleIndex = 0u; sampleIndex < fullSamples; ++sampleIndex)
        {
            DirectLightSample picked = GenerateDirectLightSample(bsdfData, hitPos, wo, pixelPos, coherent, candidateSamples, sg);
            if (!picked.Valid())
                continue;

            const LightingControlData ctrl = Bridge::getLightingControl();
            const bool isEmissiveTriangle = picked.index >= ctrl.EnvmapQuadNodeCount + ctrl.AnalyticLightCount;
            const float visibilityDistance =
                isEmissiveTriangle ? picked.distance * 0.9985 : picked.distance;
            const float3 visibilityNormal = GetLightVisibilityNormal(bsdfData, faceNormal, picked.sampleableByBSDF);
            const float3 visibilityOrigin = MakeVisibilityOrigin(hitPos, faceNormal, visibilityNormal, picked.dir, posErrorScale);
            // The lights that BSDF rays hit too keep the shadow of the own model, which those rays meet.
            const float ownShadowDistance = picked.sampleableByBSDF ? 0.0 : bsdfData.ownShadowDistance;
            const bool isEnvironment = picked.index < ctrl.EnvmapQuadNodeCount;
            const uint visibilityMask = isEnvironment ? GetAmbientInstanceMask(instanceMask) : instanceMask;
            const bool visible = TraceVisibilityRay(visibilityOrigin, picked.dir, ownShadowDistance, visibilityDistance, visibilityMask);
            if (!visible)
                continue;

            uint localCount, globalCount;
            GetCandidateSampleCounts(Bridge::getLightingControl(), coherent && HasLocalLightSampling(Bridge::getLightingControl()),
                                     candidateSamples, localCount, globalCount);
            float thisPdf, otherPdf, thisCount;
            ComputeLightSelectionPdfs(picked, localCount, globalCount, pixelPos, thisPdf, otherPdf, thisCount);
            const float wrsScale = EvalLightSamplingMIS(1.0, thisPdf, 1.0, otherPdf) / thisCount;
            // Recompute the selected PDF after visibility, as in RTXPT-fork ProcessLightSample.
            const float bsdfPdf = EvalBSDFPdf(bsdfData, wo, picked.dir);
            const float misWeight  = ComputeLightVsBSDFMISForLightSample(picked, fullSamples, candidateSamples, thisPdf, otherPdf, bsdfPdf);
            const float fadeOut    = ComputeLocalLightNoLFadeout(bsdfData, picked.dir, faceNormal, shadowNoLFadeout, picked.sampleableByBSDF);
            float3 diffuse, specular;
            EvalSampledLightBSDFValueComponents(bsdfData, wo, picked, diffuse, specular);
            // Reflections of the environment show what visibilityMask leaves out, as the rays that specular lobes scatter do.
            const uint reflectedOnlyMask = instanceMask & ~visibilityMask;
            if (reflectedOnlyMask != 0u && any(specular > 0.0) &&
                !TraceVisibilityRay(visibilityOrigin, picked.dir, ownShadowDistance, visibilityDistance, reflectedOnlyMask))
                specular = float3(0.0, 0.0, 0.0);
            // Light records stay in scene units; the radiance of the path is in working units from here on.
            const float3 incidentRadiance = picked.radianceOverPdf * (g_Const.ptConsts.radianceScale * fadeOut * wrsScale * misWeight / float(fullSamples));
            float3 contribution = (diffuse + specular) * incidentRadiance;
            const float specularContribution = Average(specular) * Average(incidentRadiance) * Average(pathThroughput);
            const float3 feedbackContribution = contribution * Average(pathThroughput);

            const float ffThreshold = g_Const.ptConsts.fireflyFilterThreshold;
            if (ffThreshold != 0.0)
            {
                const float proposalPdf = picked.selectionPdf * picked.solidAnglePdf;
                const float neeK = ComputeNewScatterFireflyFilterK(fireflyFilterK, proposalPdf, 1.0);
                const float filter = FireflyFilterShort(Average(contribution), ffThreshold, neeK);
                contribution *= filter;
            }

            // picked.index is the unified global light index for both analytic lights and emissive triangles.
            InsertFeedbackFromNEE(pixelPos, picked.index, feedbackContribution, sampleNext1D(sg), coherent);
            specularRadianceAvg += specularContribution;
            result += contribution;
        }

        return result;
    }

#if PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS || defined(__INTELLISENSE__)
    // Whether the sun shadow denoiser takes the diffuse sunlight of this NEE vertex: the surface of layer 0 itself.
    bool IsSunShadowDenoiserSurface(const PathState preScatterPath)
    {
        return Bridge::getSun().ShadowDenoising != 0u && IsAtLayer0Surface(preScatterPath);
    }

    // Stores the diffuse inputs of the sun shadow denoiser; SampleSunNEE keeps the specular of the same sun sample:
    //  - u_SunDirectLighting: the diffuse sunlight of the disk centre without shadow, with the path throughput, in
    //    working units. The final merge of layer 0 adds it times the denoised shadow.
    //  - u_SunHitDistance: hitDistance of the ray of that sample, 0 where the surface gets no sunlight and
    //    kSunShadowMissDistance when nothing occludes it. Prepare packs it as penumbra.
    void StoreSunShadowDenoiserInputs(AnalyticLightData sun, SurfaceBSDFData bsdfData, float3 faceNormal, float shadowNoLFadeout,
                                      float3 wo, float3 pathThroughput, uint2 pixelPos, float hitDistance)
    {
        float3 directLighting = float3(0.0, 0.0, 0.0);
        float3 axis;
        if (tryNormalize(-sun.directionRange.xyz, axis))
        {
            float3 diffuse, specular;
            EvalSunBSDFValueComponents(bsdfData, wo, axis, diffuse, specular);
            const float  fadeOut    = ComputeShadowNoLFadeout(axis, faceNormal, shadowNoLFadeout);
            directLighting          = pathThroughput * diffuse * GetSunIrradiance(sun) * (g_Const.ptConsts.radianceScale * fadeOut);
        }

        u_SunDirectLighting[pixelPos] = float4(min(directLighting, kSunShadowMissDistance), 0.0);
        u_SunHitDistance[pixelPos]    = any(directLighting > 0.0) ? hitDistance : 0.0;
    }
#endif

    // One shadowed sample of the sun disk, without the path throughput. SIGMA takes only its diffuse component:
    // specular keeps the sampled direction and its visibility, since a disk-centre BRDF times shadow is not its integral.
    float3 SampleSunNEE(SurfaceBSDFData bsdfData, float3 hitPos, float3 faceNormal, float posErrorScale, float shadowNoLFadeout,
                        float3 wo, inout SampleGenerator sg, float fireflyFilterK, float3 pathThroughput,
                        bool sunShadowDenoiser, uint2 pixelPos, uint instanceMask, out float specularRadianceAvg)
    {
        specularRadianceAvg         = 0.0;
        const AnalyticLightData sun = LoadSunLight();
        const LightSample       ls  = SampleDirectionalLight(sun, sampleNext2D(sg));
        // Without a sample, the sun shadow denoiser inputs keep the zeros that StartPixel stored in the Build pass.
        if (!ls.valid || ls.solidAnglePdf <= 0.0)
            return float3(0.0, 0.0, 0.0);

        // A cel shaded surface may face the sun by its flattened direction or by turned normals where its triangle does not:
        // the ray leaves the side of the triangle it goes to, so that it does not meet the triangle itself.
        const float3 visibilityNormal = bsdfData.IsCelshaded() ? faceNormal : bsdfData.N;
        const float3 visibilityOrigin = MakeVisibilityOrigin(hitPos, faceNormal, visibilityNormal, ls.dir, posErrorScale);
        bool visible;
#if PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS
        if (sunShadowDenoiser)
        {
            // One nearest-hit query supplies both SIGMA's occluder distance and the specular sample's visibility.
            const float hitDistance = TraceVisibilityRayHitDistance(visibilityOrigin, ls.dir, bsdfData.ownShadowDistance, ls.distance, instanceMask, visible);
            StoreSunShadowDenoiserInputs(sun, bsdfData, faceNormal, shadowNoLFadeout, wo, pathThroughput, pixelPos, hitDistance);
        }
        else
#endif
        {
            visible = TraceVisibilityRay(visibilityOrigin, ls.dir, bsdfData.ownShadowDistance, ls.distance, instanceMask);
        }
        if (!visible)
            return float3(0.0, 0.0, 0.0);

        float3 diffuse, specular;
        EvalSunBSDFValueComponents(bsdfData, wo, ls.dir, diffuse, specular);
        const float  fadeOut          = ComputeShadowNoLFadeout(ls.dir, faceNormal, shadowNoLFadeout);
        const float3 incidentRadiance = ls.radiance * (g_Const.ptConsts.radianceScale * fadeOut / ls.solidAnglePdf);
        const float3 bsdfValue        = sunShadowDenoiser ? specular : diffuse + specular;
        float3       contribution     = bsdfValue * incidentRadiance;

        const float ffThreshold = g_Const.ptConsts.fireflyFilterThreshold;
        if (ffThreshold != 0.0)
        {
            const float neeK = ComputeNewScatterFireflyFilterK(fireflyFilterK, ls.solidAnglePdf, 1.0);
            contribution *= FireflyFilterShort(Average(contribution), ffThreshold, neeK);
        }
        // With SIGMA the signal is entirely specular, including colored throughput and any filtering: take its actual
        // value so that none of it leaks to diffuse. Otherwise keep the estimate of the light-list NEE.
        specularRadianceAvg = sunShadowDenoiser ?
            Average(contribution * pathThroughput) :
            Average(specular) * Average(incidentRadiance) * Average(pathThroughput);
        return contribution;
    }

#endif

    inline bool ReferenceShouldRunNEE(const PathState preScatterPath, const WorkingContext workingContext)
    {
#if PATH_TRACER_MODE == PATH_TRACER_MODE_REFERENCE
        const uint maxBounces    = max(workingContext.PtConsts.bounceCount, 1u);
        const uint maxNEEBounces = min(workingContext.PtConsts.maxNEEBounceCount, maxBounces);
        return preScatterPath.getVertexIndex() <= maxNEEBounces;
#else
        return true;
#endif
    }

    inline float3 ApplyEmissionFireflyFilter(float3 radiance, const PathState path, const WorkingContext workingContext)
    {
#if PATH_TRACER_MODE != PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        const float ffThreshold = workingContext.PtConsts.fireflyFilterThreshold;
        if (ffThreshold != 0.0)
            radiance = FireflyFilter(radiance, ffThreshold, path.GetFireflyFilterK());
#endif
        return radiance;
    }

    inline bool HasFinishedSurfaceBounces(uint vertexIndex, uint diffuseBounces)
    {
        if (g_Const.ptConsts.bounceCount < vertexIndex)
            return true;
        return diffuseBounces > g_Const.ptConsts.diffuseBounceCount;
    }

    inline PathState EmptyPathInitialize(uint2 pixelPos, float pixelConeSpreadAngle)
    {
        PathState path;
        path.SetId(PathIDFromPixel(pixelPos));
        path.flagsAndVertexIndex = 0;
        path.SetSceneLength(0.0);
        path.packedCounters = 0;

#if RTXPT_NESTED_DIELECTRICS_QUALITY > 0 || defined(__INTELLISENSE__)
        for (uint i = 0; i < INTERIOR_LIST_SLOT_COUNT; ++i)
            path.interiorList.slots[i] = 0;
#endif

        path.SetOrigin(float3(0.0, 0.0, 0.0));
        path.SetDir(float3(0.0, 0.0, 0.0));
        path.SetThp(float3(1.0, 1.0, 1.0));
        path.setActive();
        path.setDeltaOnlyPath(true);
        path.setDeltaTransmissionPath(true);
        path.setTransmissionOnlyPath(true);
        path.setFlag(PathFlags::seesViewModels);
        path.rayCone = RayCone::make(0.0, pixelConeSpreadAngle);

#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        path.SetImageXform(float3x3(1.0, 0.0, 0.0,
                                    0.0, 1.0, 0.0,
                                    0.0, 0.0, 1.0));
        path.setFlag(PathFlags::denoisingLayerOnDominantBranch, true);
        path.SetMotionVectorSceneLength(0.0);
        path.previousReflectionPlane = 0.0.xxxx;
#else
        path.SetL(float4(0.0, 0.0, 0.0, 0.0));
        path.SetFireflyFilterK_BsdfScatterPdf(1.0, 0.0);
        path.SetPackedMISInfo_ThpRuRuCorrection(NEEBSDFMISInfo::empty().Pack16bit(), 1.0);
#endif

        path.setDenoisingLayerIndex(0);
        path.stableBranchID = 1u;

        if (HasFinishedSurfaceBounces(path.getVertexIndex() + 1,
                                      path.getCounter(PackedCounters::DiffuseBounces)))
            path.setTerminateAtNextBounce();

        return path;
    }

    // Fills the camera path's interior list with the medium the camera starts inside and marks the path as inside a
    // dielectric volume. Visibility paths start at a surface, so only the camera path calls this.
    inline void InitializeCameraMedium(inout PathState path)
    {
#if RTXPT_NESTED_DIELECTRICS_QUALITY > 0 || defined(__INTELLISENSE__)
        const uint initialCount = min(g_Const.initialMediumCount, uint(INTERIOR_LIST_SLOT_COUNT));
        for (uint i = 0; i < initialCount; ++i)
            path.interiorList.slots[i] = g_Const.initialMediumSlots[i];
        if (initialCount > 0u)
            path.interiorList.sortSlots();
        path.setInsideDielectricVolume(!path.interiorList.isEmpty());
#endif
    }

    inline void StartPixel(const PathState path, const WorkingContext workingContext)
    {
#if PATH_TRACER_MODE != PATH_TRACER_MODE_REFERENCE || defined(__INTELLISENSE__)
        workingContext.DenoisingLayers.StartPixel(path.GetPixelPos());
#endif
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        // Pixels without a surface of layer 0 keep no sunlight and no occluder.
        if (Bridge::getSun().ShadowDenoising != 0u)
        {
            u_SunDirectLighting[path.GetPixelPos()] = float4(0.0, 0.0, 0.0, 0.0);
            u_SunHitDistance[path.GetPixelPos()]    = 0.0;
        }
#endif

#if PATH_TRACER_MODE == PATH_TRACER_MODE_REFERENCE || PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        Bridge::ExportSurfaceInit(path.GetPixelPos());
#endif
    }

    inline void SetupPathPrimaryRay(inout PathState path, const Ray ray)
    {
        path.SetOrigin(ray.origin);
        path.SetDir(ray.dir);
    }

    inline void UpdatePathThroughput(inout PathState path, const float3 weight)
    {
        path.SetThp(path.GetThp() * weight);
    }

    inline bool ShouldCollectGISecondaryRadiance(const PathState path)
    {
        return false;
    }

    inline void UpdateSurfaceOutsideIoR(inout SurfaceData surfaceData, const float outsideIoR)
    {
        const float safeOutsideIoR  = max(outsideIoR, 1.0);
        surfaceData.shadingData.exteriorIoR = lpfloat(safeOutsideIoR);
        const float safeInteriorIoR = max(surfaceData.shadingData.interiorIoR, 1.0);
        surfaceData.bsdf.standardData.SetEta(ComputeSurfaceEta(safeOutsideIoR,
                                                               safeInteriorIoR,
                                                               surfaceData.shadingData.mtl.isThinSurface(),
                                                               surfaceData.shadingData.frontFacing));
    }

    inline bool HandleNestedDielectrics(inout SurfaceData surfaceData,
                                        inout PathState path,
                                        const WorkingContext workingContext)
    {
#if RTXPT_NESTED_DIELECTRICS_QUALITY > 0 || defined(__INTELLISENSE__)
        // A thin surface bounds no medium: it neither rejects hits nor takes the medium outside it, as upstream.
        if (surfaceData.shadingData.mtl.isThinSurface())
            return true;

        const uint nestedPriority = surfaceData.shadingData.mtl.getNestedPriority();
        const float outsideIoR = ComputeOutsideIoR(path.interiorList,
                                                   surfaceData.shadingData.materialID,
                                                   surfaceData.shadingData.frontFacing);
        const bool trueIntersection = path.interiorList.isTrueIntersection(nestedPriority);

        if (!trueIntersection)
        {
            if (path.getCounter(PackedCounters::RejectedHits) < kMaxRejectedDielectricHits)
            {
                path.incrementCounter(PackedCounters::RejectedHits);
                path.interiorList.handleIntersection(surfaceData.shadingData.materialID,
                                                     nestedPriority,
                                                     surfaceData.shadingData.frontFacing);
                // The ray goes on past the boundary, seeing what it saw from its origin (PathFlags::seesViewModels).
                path.SetOrigin(surfaceData.shadingData.computeNewRayOrigin(false));
                path.decrementVertexIndex();
                return false;
            }
#if !NESTED_DIELECTRICS_AVOID_TERMINATION
            else
            {
                path.terminate();
                return false;
            }
#endif
        }

        UpdateSurfaceOutsideIoR(surfaceData, outsideIoR);
#endif
        return true;
    }

#if PATH_TRACER_MODE != PATH_TRACER_MODE_BUILD_DENOISING_LAYERS || defined(__INTELLISENSE__)
    inline BSDFSample MakeBSDFSample(uint lobe, float pdf, float lobeP, float3 weight, float3 wi)
    {
        BSDFSample bs;
        bs.lobe           = lobe;
        // Match upstream IBSDF::getDeltaLobeIndex(): a NON-delta lobe must map to the invalid sentinel
        // (0xFFFFFFFF), not 0. DenoisingLayersOnScatter feeds this into DenoisingLayersAdvanceBranchID on every
        // FILL scatter; for a non-delta bounce the advanced branchID must become cDenoisingLayerInvalidBranchID
        // so the path cleanly leaves the stable-plane branch. The previous value (0) produced a valid-looking
        // branchID on non-delta scatters, corrupting FILL branch tracking so transmission radiance was
        // committed onto a mis-tracked plane and dropped (black glass).
        bs.deltaLobeIndex = ((lobe & kBSDFLobeDelta) == 0u) ? 0xFFFFFFFFu :
            (((lobe & kBSDFLobeTransmission) == 0u) ? 1u : 0u);
        bs.pdf            = pdf;
        bs.lobeP          = lobeP;
        bs.weight         = weight;
        bs.wi             = wi;
        return bs;
    }

    inline void UpdateNestedDielectricsOnScatterTransmission(const ShadingData shadingData,
                                                             inout PathState path,
                                                             const WorkingContext workingContext)
    {
#if RTXPT_NESTED_DIELECTRICS_QUALITY > 0 || defined(__INTELLISENSE__)
        if (!shadingData.mtl.isThinSurface())
        {
            const uint nestedPriority = shadingData.mtl.getNestedPriority();
            path.interiorList.handleIntersection(shadingData.materialID, nestedPriority, shadingData.frontFacing);
            path.setInsideDielectricVolume(!path.interiorList.isEmpty());
        }
#endif
    }

    inline NEEResult HandleNEE(const PathState preScatterPath,
                               const SurfaceData surfaceData,
                               inout SampleGenerator sgDirect,
                               const WorkingContext workingContext)
    {
        NEEResult result = NEEResult::empty();

        const bool enableNEE     = workingContext.PtConsts.NEEEnabled != 0u;
        const uint fullSamples   = RTXPT_NEE_FULL_SAMPLE_COUNT;
        const bool bNonDelta     = (FalcorBSDF::getLobes(surfaceData.bsdf.standardData) & kLobeTypeNonDelta) != 0u;
        if (!enableNEE || !bNonDelta || !ReferenceShouldRunNEE(preScatterPath, workingContext))
            return result;

        const uint instanceMask = GetInstanceMask(surfaceData.viewModel);

        // The sun has its own sample sequence, so that the light-list samples do not change with it.
        if (Bridge::getSun().Enabled != 0u)
        {
            result.BSDFMISInfo.SunSampled = true;
            SampleGenerator sgSun = SampleGenerator_makeStateless(preScatterPath.GetPixelPos(),
                                                                  preScatterPath.getVertexIndex(),
                                                                  Bridge::getSampleIndex(),
                                                                  kSampleEffect_SunLightSampler);
#if PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS
            const bool bSunShadowDenoiser = IsSunShadowDenoiserSurface(preScatterPath);
#else
            const bool bSunShadowDenoiser = false;
#endif
            float        sunSpecularRadianceAvg = 0.0;
            const float3 sunRadiance            = SampleSunNEE(surfaceData.bsdf.standardData,
                                                               surfaceData.shadingData.posW,
                                                               surfaceData.shadingData.faceNCorrected,
                                                               surfaceData.shadingData.posErrorScale,
                                                               surfaceData.shadingData.shadowNoLFadeout,
                                                               surfaceData.shadingData.V,
                                                               sgSun,
                                                               preScatterPath.GetFireflyFilterK(),
                                                               preScatterPath.GetThp(),
                                                               bSunShadowDenoiser,
                                                               preScatterPath.GetPixelPos(),
                                                               instanceMask,
                                                               sunSpecularRadianceAvg) *
                preScatterPath.GetThp();
            if (any(sunRadiance > 0.0))
                result.AccumulateRadiance(sunRadiance, sunSpecularRadianceAvg);
        }

        const LightingControlData ctrl = Bridge::getLightingControl();
        if (fullSamples == 0u || ctrl.TotalLightCount == 0u || (ctrl.ImportanceSamplingType != 0u && ctrl.SamplingProxyCount == 0u))
            return result;
        const bool coherent = IsScreenSpaceCoherent(ctrl, preScatterPath.rayCone.getWidth(), preScatterPath.GetSceneLength());

        result.BSDFMISInfo.LightSamplingEnabled = true;
        result.BSDFMISInfo.LightSamplingIsSSC   = coherent;
        result.BSDFMISInfo.CandidateSamples     = min(NEEBSDFMISInfo::SampleCountLimit(), RTXPT_NEE_TOTAL_CANDIDATE_SAMPLE_COUNT);
        result.BSDFMISInfo.FullSamples          = min(NEEBSDFMISInfo::SampleCountLimit(), fullSamples);

        const float3 wo = surfaceData.shadingData.V;
        float specularRadianceAvg = 0.0;
        float3 directRadiance = SampleDirectLightNEE(surfaceData.bsdf.standardData,
                                                     surfaceData.shadingData.posW,
                                                     surfaceData.shadingData.faceNCorrected,
                                                     surfaceData.shadingData.vertexN,
                                                     surfaceData.shadingData.posErrorScale,
                                                     surfaceData.shadingData.shadowNoLFadeout,
                                                     wo,
                                                     preScatterPath.GetPixelPos(),
                                                     sgDirect,
                                                     preScatterPath.GetFireflyFilterK(),
                                                     coherent,
                                                     preScatterPath.GetThp(),
                                                     instanceMask,
                                                     specularRadianceAvg);
        directRadiance *= preScatterPath.GetThp();

        if (any(directRadiance > 0.0))
        {
            result.AccumulateRadiance(directRadiance, specularRadianceAvg);
        }

        return result;
    }

    inline bool GenerateScatterRay(const BSDFSample bs,
                                   const SurfaceData surfaceData,
                                   inout PathState path,
                                   const WorkingContext workingContext)
    {
        const uint  lobe           = bs.lobe;
        const float pdf            = bs.pdf;
        const float lobeP          = bs.lobeP;
        const bool  isTransmission = (lobe & kBSDFLobeTransmission) != 0u;
        const float3 scatterOrigin = surfaceData.shadingData.computeNewRayOrigin(!isTransmission);

        path.clearScatterEventFlags();
        path.SetOrigin(scatterOrigin);
        path.setFlag(PathFlags::seesViewModels, surfaceData.viewModel);
        path.SetDir(bs.wi);
        path.SetThp(path.GetThp() * bs.weight);
        path.SetFireflyFilterK_BsdfScatterPdf(ComputeNewScatterFireflyFilterK(path.GetFireflyFilterK(), pdf, lobeP), pdf);
        path.setScatterTransmission(isTransmission);
        path.setScatterSpecular((lobe & (kBSDFLobeSpecularReflection | kBSDFLobeSpecularTransmission | kBSDFLobeDeltaReflection | kBSDFLobeDeltaTransmission)) != 0u);
        path.setScatterDelta((lobe & kBSDFLobeDelta) != 0u);
        path.setDeltaOnlyPath(path.isDeltaOnlyPath() && ((lobe & kBSDFLobeDelta) != 0u));
        path.setDeltaTransmissionPath(path.isDeltaTransmissionPath() && ((lobe & kBSDFLobeDeltaTransmission) != 0u));
        path.setTransmissionOnlyPath(path.isTransmissionOnlyPath() && isTransmission);

        if (isTransmission)
            UpdateNestedDielectricsOnScatterTransmission(surfaceData.shadingData, path, workingContext);

        const bool isDiffuseBounce =
            ((lobe & (kBSDFLobeDiffuseReflection | kBSDFLobeDiffuseTransmission)) != 0u) ||
            surfaceData.bsdf.standardData.Roughness() > kSpecularRoughnessThreshold;
        if (isDiffuseBounce &&
            !(((lobe & kBSDFLobeDiffuseTransmission) != 0u) && ((path.getVertexIndex() % 2u) == 1u)))
            path.incrementCounter(PackedCounters::DiffuseBounces);

        if ((lobe & kBSDFLobeDelta) == 0u)
        {
            path.rayCone = RayCone::make(path.rayCone.getWidth(),
                                         min(path.rayCone.getSpreadAngle() +
                                                 ComputeRayConeSpreadAngleExpansionByScatterPDF(pdf),
                                             6.28318530717958647692));
        }

#if PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS || defined(__INTELLISENSE__)
        const bool onDominantDenoisingLayer = path.hasFlag(PathFlags::denoisingLayerOnDominantBranch);
        const bool isDiffuseForSpecHitT =
            ((lobe & (kBSDFLobeDiffuseReflection | kBSDFLobeDiffuseTransmission)) != 0u) ||
            surfaceData.bsdf.standardData.Roughness() > 0.35;
        if (onDominantDenoisingLayer && !isDiffuseForSpecHitT)
        {
            if (!surfaceData.shadingData.mtl.isPSDBlockMotionVectorsAtSurface())
            {
                path.setFlag(PathFlags::exportSpecHitTQueued, true);
                Bridge::ExportSpecHitTStart(path);
            }
        }
        else if (path.hasFlag(PathFlags::exportSpecHitTQueued))
        {
            const bool hasNonDeltaLobes =
                (surfaceData.bsdf.standardData.DiffuseTransmission() > 0.0) ||
                any(surfaceData.bsdf.standardData.Diffuse() > 0.0) ||
                surfaceData.bsdf.standardData.Roughness() > 0.0;
            const int maxHitTSpecBounces = 4;
            if (hasNonDeltaLobes || path.getCounter(PackedCounters::BouncesFromDenoisingLayer) > maxHitTSpecBounces)
            {
                Bridge::ExportSpecHitTStop(path);
                path.setFlag(PathFlags::exportSpecHitTQueued, false);
            }
        }

        DenoisingLayersOnScatter(path, bs, workingContext);
#endif
        path.setFlag(PathFlags::enableThreadReorder, true);

        return true;
    }

    inline bool GenerateScatterRay(const SurfaceData surfaceData,
                                   inout PathState path,
                                   const WorkingContext workingContext,
                                   out BSDFSample bs)
    {
        bs = MakeBSDFSample(0u, 0.0, 0.0, 0.xxx, 0.xxx);

        const float3 wo = surfaceData.shadingData.V;
        const SampleGeneratorVertexBase sgBase = SampleGeneratorVertexBase::make(path.GetPixelPos(), path.getVertexIndex(), Bridge::getSampleIndex());
        const uint diffuseBounces = path.getCounter(PackedCounters::DiffuseBounces);
        float3 preGeneratedSamples;

#if RTXPT_ENABLE_LOW_DISCREPANCY_SAMPLER_FOR_BSDF
        [branch]
        if (diffuseBounces < workingContext.PtConsts.diffuseBounceCount)
            preGeneratedSamples = SampleSequenceGenerator::Generate(3u, sgBase, kSampleEffect_ScatterBSDF).xyz;
        else
#endif
            preGeneratedSamples = UniformSampleSequenceGenerator::Generate(3u, sgBase, kSampleEffect_ScatterBSDF).xyz;

        float3 wi;
        float3 weight;
        float  pdf;
        uint   lobe;
        float  lobeP;
        if (!SampleBSDF(surfaceData.bsdf.standardData, wo, preGeneratedSamples, wi, weight, pdf, lobe, lobeP))
            return false;

        bs = MakeBSDFSample(lobe, pdf, lobeP, weight, wi);
        return GenerateScatterRay(bs, surfaceData, path, workingContext);
    }
#endif

    inline void AccumulatePathRadiance(const WorkingContext workingContext,
                                       inout PathState path,
                                       float3 radiance,
                                       const float specularRadianceAvg,
                                       bool denoisingLayerOnBranch,
                                       bool collectGISecondaryRadiance)
    {
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        workingContext.DenoisingLayers.AccumulateStableRadiance(path.GetPixelPos(), radiance);
#elif PATH_TRACER_MODE == PATH_TRACER_MODE_REFERENCE
        float4 newL = path.GetL();
        newL.rgb += radiance;
        path.SetL(newL);
#elif PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS
        if (!denoisingLayerOnBranch)
        {
            float4 newL = float4(radiance, specularRadianceAvg) * Bridge::getNoisyRadianceAttenuation();
            path.SetL(path.GetL() + newL);
        }
#else
#    error Unsupported PATH_TRACER_MODE.
#endif
    }

    inline void AccumulateNEERadiance(const WorkingContext workingContext,
                                      inout PathState path,
                                      const PathState preScatterPath,
                                      const NEEResult neeResult)
    {
        float4 neeRadianceAndSpecAvg = neeResult.GetRadianceAndSpecAvg();
        if (any(neeRadianceAndSpecAvg > 0.0))
        {
            const int bouncesFromDenoisingLayer = preScatterPath.getCounter(PackedCounters::BouncesFromDenoisingLayer) + 1;
            float specRadianceAvg = 0.0;
            if (!preScatterPath.hasFlag(PathFlags::denoisingLayerBaseScatterDiff))
            {
                const bool pathIsDeltaOnlyPath = preScatterPath.isDeltaOnlyPath();
                const bool specialCondition = (bouncesFromDenoisingLayer == 1) || (pathIsDeltaOnlyPath && bouncesFromDenoisingLayer <= 3);
                specRadianceAvg = specialCondition ? neeRadianceAndSpecAvg.w : Average(neeRadianceAndSpecAvg.rgb);
            }

            AccumulatePathRadiance(workingContext,
                                   path,
                                   neeRadianceAndSpecAvg.rgb,
                                   specRadianceAvg,
                                   false,
                                   ShouldCollectGISecondaryRadiance(preScatterPath));
        }
    }

    // Adds the light sampled at a surface to path, which has scattered from there since (preScatterPath: before that). Where
    // the scatter moved the path on to another denoising layer, the light stays with the layer of the surface, whose
    // albedo it is divided by for the denoiser.
    inline void AccumulateNEERadianceAfterScatter(const WorkingContext workingContext,
                                                  inout PathState path,
                                                  const PathState preScatterPath,
                                                  const NEEResult neeResult)
    {
#if PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS
        if (path.getDenoisingLayerIndex() != preScatterPath.getDenoisingLayerIndex())
        {
            // The scatter has committed what the path gathered before.
            PathState surfacePath = preScatterPath;
            surfacePath.SetL(float4(0.0, 0.0, 0.0, 0.0));
            AccumulateNEERadiance(workingContext, surfacePath, preScatterPath, neeResult);
            workingContext.DenoisingLayers.CommitDenoiserRadiance(surfacePath);
            return;
        }
#endif
        AccumulateNEERadiance(workingContext, path, preScatterPath, neeResult);
    }

    inline void CommitPixel(const PathState path, const WorkingContext workingContext)
    {
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        // Stable radiance and stable-plane data are committed incrementally while tracing.
#elif PATH_TRACER_MODE == PATH_TRACER_MODE_REFERENCE
        workingContext.OutputColor[path.GetPixelPos()] = float4(path.GetL().rgb, 1.0);
#elif PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS
        workingContext.DenoisingLayers.CommitDenoiserRadiance(path);
#else
#    error Unsupported PATH_TRACER_MODE.
#endif
    }

    inline bool HandleRussianRoulette(inout PathState path,
                                      const PathState preScatterPath,
                                      const WorkingContext workingContext)
    {
#if PATH_TRACER_MODE == PATH_TRACER_MODE_REFERENCE
        if (preScatterPath.getVertexIndex() <= workingContext.PtConsts.minBounceCount)
            return true;

        SampleGenerator sgRR = SampleGenerator_makeStateless(preScatterPath.GetPixelPos(),
                                                             preScatterPath.getVertexIndex(),
                                                             Bridge::getSampleIndex(),
                                                             kSampleEffect_RussianRoulette);
        const float3 thp     = path.GetThp();
        const float  survive = clamp(max(thp.x, max(thp.y, thp.z)), 0.05, 1.0);
        if (sampleNext1D(sgRR) > survive)
        {
            path.terminate();
            return false;
        }

        path.SetThp(thp / survive);
#endif
        return true;
    }

    // FILL restores the distance before the replayed segment. The stable prefix contains only
    // delta bounces, so it has the original camera spread throughout.
    inline void UpdatePathTravelledLengthOnly(inout PathState path, const float rayTCurrent)
    {
        path.rayCone = RayCone::make(path.rayCone.widthAt(rayTCurrent), path.rayCone.getSpreadAngle());
        path.SetSceneLength(min(path.GetSceneLength() + rayTCurrent, kMaxRayTravel));
    }

    inline void UpdatePathTravelled(inout PathState path,
                                    const float3 rayOrigin,
                                    const float3 rayDir,
                                    const float rayTCurrent,
                                    const WorkingContext workingContext)
    {
        path.incrementVertexIndex();
        UpdatePathTravelledLengthOnly(path, rayTCurrent);
    }

    // Applies to path the absorption of the medium it is in along a segment of length distance that ends at a sky occluder
    // (PathTracerSky.hlsli), before HandleMiss. A ray that leaves the scene is not absorbed: it has no end.
    inline void AbsorbToSkyOccluder(inout PathState path, const float distance)
    {
#if RTXPT_NESTED_DIELECTRICS_QUALITY > 0 || defined(__INTELLISENSE__)
        // Fill replays the ray to layer 0 with the throughput Build stored, which holds the absorption along it.
        if (path.interiorList.isEmpty() || IsAtLayer0Surface(path))
            return;

        const HomogeneousVolumeData volume = Bridge::loadHomogeneousVolumeData(path.interiorList.getTopMaterialID());
        UpdatePathThroughput(path, HomogeneousVolumeSampler::evalTransmittance(volume, distance));
#endif
    }

    inline void HandleMiss(inout PathState path,
                           const float3 rayOrigin,
                           const float3 rayDir,
                           const float rayTCurrent,
                           const WorkingContext workingContext)
    {
        UpdatePathTravelled(path, rayOrigin, rayDir, rayTCurrent, workingContext);

#if PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS
        workingContext.DenoisingLayers.CompleteHitDistance(path, true);
        if (path.hasFlag(PathFlags::exportSpecHitTQueued))
        {
            Bridge::ExportSpecHitTStop(path);
            path.setFlag(PathFlags::exportSpecHitTQueued, false);
        }
#endif

        EnvMapSampler envSampler = RTXPTCreateEnvMapSampler(Bridge::getEnvMapConstants());
        // RTXPT-fork defaults to MIP 2 after more than one diffuse bounce.
        const float environmentMip = path.getCounter(PackedCounters::DiffuseBounces) > 1u ? 2.0 : 0.0;
        float3 environmentEmission = envSampler.Eval(rayDir, environmentMip) * workingContext.PtConsts.radianceScale;

#if PATH_TRACER_MODE != PATH_TRACER_MODE_BUILD_DENOISING_LAYERS
        const NEEBSDFMISInfo prevMISInfo = NEEBSDFMISInfo::Unpack16bit(path.GetPackedMISInfo());
        const bool didEnvNEE =
            prevMISInfo.LightSamplingEnabled &&
            ((workingContext.PtConsts.environmentNEEEnabled & 1u) != 0u) && Bridge::getLightingControl().EnvmapQuadNodeCount > 0u;
        if (didEnvNEE && path.GetBsdfScatterPdf() > 0.0)
        {
            uint lightIndex = RTXPT_INVALID_LIGHT_INDEX;
            float solidAnglePdf = 0.0;
            if (!UseApproximateLightMIS())
            {
                uint width, height;
                t_EnvironmentLightLookup.GetDimensions(width, height);
                const uint2 texel = min(uint2(RTXPTDirToOctEqualArea(envSampler.ToLocal(rayDir)) * float2(width, height)), uint2(width, height) - 1u);
                lightIndex = t_EnvironmentLightLookup.Load(int3(texel, 0));
                solidAnglePdf = EnvironmentQuadSolidAnglePdf(Bridge::getEnvironmentLight(lightIndex));
            }
            environmentEmission *= ComputeLightVsBSDFMISForBSDF(path.GetPixelPos(), lightIndex, path.GetBsdfScatterPdf(),
                solidAnglePdf, prevMISInfo.CandidateSamples, prevMISInfo.FullSamples, prevMISInfo.LightSamplingIsSSC);
        }
        environmentEmission += EvalSunDisk(path, rayDir);
        environmentEmission = ApplyEmissionFireflyFilter(environmentEmission, path, workingContext);
#else
        environmentEmission += EvalSunDisk(path, rayDir);
#endif
#if !RTXPT_SHARC_TRAIN
        // The camera sees the background instead of the environment directly and through mirrors and glass; the rays
        // that bounce off the scene still see the environment.
        const float4 backgroundColor = Bridge::getBackgroundColor();
        if (backgroundColor.w != 0.0 && path.isDeltaOnlyPath())
            environmentEmission = backgroundColor.rgb * workingContext.PtConsts.radianceScale;
#endif

#if PATH_TRACER_MODE != PATH_TRACER_MODE_REFERENCE || defined(__INTELLISENSE__)
        DenoisingLayersHandleMiss(path, environmentEmission, rayOrigin, rayDir, rayTCurrent, workingContext);
#else
#if !RTXPT_SHARC_TRAIN
        // A ray that leaves the scene after a bounce keeps the distance of the first surface (PathTracerClosestHit.rchit).
        if (path.getVertexIndex() == 1)
            Bridge::ExportNonSurface(path, rayOrigin + rayDir * rayTCurrent, float3(0.0, 0.0, 0.0));
#endif
#endif

#if RTXPT_SHARC_TRAIN
        SharcThroughputCheckpoint(path);
        SharcBackPropagate(environmentEmission);
#endif
        if (any(environmentEmission > 0.0))
        {
            const float3 radiance = path.GetThp() * environmentEmission;
            const float specRadianceAvg =
                path.hasFlag(PathFlags::denoisingLayerBaseScatterDiff) ? 0.0 : Average(radiance);
            AccumulatePathRadiance(workingContext,
                                   path,
                                   radiance,
                                   specRadianceAvg,
                                   path.hasFlag(PathFlags::denoisingLayerOnBranch),
                                   ShouldCollectGISecondaryRadiance(path));
        }

        path.clearHit();
        path.terminate();
    }

} // namespace PathTracer

#include "PathTracerEntityLights.hlsli"
#include "PathTracerHandleHit.hlsli"

#endif // __PATH_TRACER_HLSLI__
