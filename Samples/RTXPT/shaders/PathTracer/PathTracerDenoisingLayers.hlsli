#ifndef __PATH_TRACER_DENOISING_LAYERS_HLSLI__
#define __PATH_TRACER_DENOISING_LAYERS_HLSLI__

#include "PathTracerTypes.hlsli"
#include "DenoisingLayers.hlsli"

static const float kSpecularRoughnessThreshold = 0.25;

namespace PathTracer
{
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS || defined(__INTELLISENSE__)
    // The host passes the previous view unchanged when the camera did not move.
    inline bool DenoisingLayersCameraUnchanged()
    {
        const float4x4 current  = g_Const.view.MatWorldToClipNoOffset;
        const float4x4 previous = g_Const.previousView.MatWorldToClipNoOffset;
        return all(current[0] == previous[0]) && all(current[1] == previous[1]) &&
            all(current[2] == previous[2]) && all(current[3] == previous[3]);
    }

    // A ray is unbent when the cosine of its angle to the camera ray is at least this: about a quarter of a degree, which
    // the rounding of the directions stays well within.
    static const float kUnbentRayCosine = 0.99999;

    // Whether previousReflectionPlane of the path holds the previous ray of DenoisingLayersGetPreviousRay, not a plane.
    inline bool DenoisingLayersHasPreviousRay(const PathState path)
    {
        const float3 previousDir = path.previousReflectionPlane.xyz;
        return path.hasFlag(PathFlags::unsupportedMotionPath) && dot(previousDir, previousDir) > 0.5;
    }

    // Whether the path, whose last ray has direction rayDir, shows a surface through panes of glass alone: it left every
    // volume it entered, in the direction of the camera ray. The surface then moves on screen as it does without the glass;
    // a thick pane only shifts it a little. Not through ripples that bent the ray in the previous frame.
    inline bool DenoisingLayersSeesThroughPanes(const PathState path, const float3 rayDir, const float3 cameraDir)
    {
        const bool bentBefore = DenoisingLayersHasPreviousRay(path) && dot(path.previousReflectionPlane.xyz, cameraDir) < kUnbentRayCosine;
        return !bentBefore && path.getVertexIndex() > 1 && path.isDeltaTransmissionPath() && !path.isInsideDielectricVolume() &&
            dot(rayDir, cameraDir) >= kUnbentRayCosine;
    }

    // Stores the interior list of a path whose layer Build stores, hit or miss, when it is layer 0: Fill replays only
    // the ray to that layer inside these media (FirstHitFromVBuffer), and traces the rays after it itself.
    inline void StoreDenoisingLayerInteriorList(const PathState path, const WorkingContext workingContext)
    {
#if RTXPT_NESTED_DIELECTRICS_QUALITY > 0 || defined(__INTELLISENSE__)
        if (path.getDenoisingLayerIndex() == 0u)
            workingContext.DenoisingLayers.StoreBaseInteriorList(path.GetPixelPos(), path.interiorList.slots);
#endif
    }

    // The previous ray of path once the delta lobe of surfaceData has sent it on, for PathState::previousReflectionPlane. Only the
    // ripples of the last surface that bends the path are in it. Its direction is zero without such ripples, and where the lobe did
    // not exist in the previous frame, as by total internal reflection.
    inline float4 DenoisingLayersGetPreviousRay(const PathState path, const float3 rayDir, const SurfaceData surfaceData, const DeltaLobe lobe)
    {
        const ShadingData shadingData = surfaceData.shadingData;
        // A pane lets the ray straight through, whatever its normal map.
        if (lobe.transmission != 0 && shadingData.mtl.isThinSurface())
            return DenoisingLayersHasPreviousRay(path) ? path.previousReflectionPlane : 0.0.xxxx;

        const float3 normal = surfaceData.previousScrolledNormal;
        if (dot(normal, normal) < 0.5)
            return 0.0.xxxx;
        const float  eta         = shadingData.frontFacing ? shadingData.exteriorIoR / shadingData.interiorIoR : shadingData.interiorIoR / shadingData.exteriorIoR;
        const float3 previousDir = lobe.transmission == 0 ? reflect(rayDir, normal) : refract(rayDir, normal, eta);
        return float4(previousDir, path.GetSceneLength());
    }

    // How far a scrolling normal map has moved the image of the surface that the path, whose last ray has direction rayDir, ends at
    // since the previous frame, in the plane of that surface: the previous ray of the pixel met the plane somewhere else, and as the
    // map turns neighboring rays about alike, the surface showed as far from the pixel, the other way. Zero without such a map.
    inline float3 DenoisingLayersGetScrolledMotion(const PathState path, const float3 rayDir, const float3 faceNormal)
    {
        if (!DenoisingLayersHasPreviousRay(path))
            return 0.0.xxx;
        const float4 previousRay = path.previousReflectionPlane;
        const float3 toPosition  = rayDir * (path.GetSceneLength() - previousRay.w);
        const float  cosine      = dot(previousRay.xyz, faceNormal);
        const float  hitT        = dot(toPosition, faceNormal) / cosine;
        // A ray along the plane, or away from it, showed another surface.
        const float kMaxLengthRatio = 2.0;
        if (!(hitT > 0.0) || hitT > kMaxLengthRatio * length(toPosition))
            return 0.0.xxx;
        return toPosition - previousRay.xyz * hitT;
    }

    inline PathState SplitDeltaPath(const PathState oldPath,
                                    const float3 rayDir,
                                    const SurfaceData surfaceData,
                                    const DeltaLobe lobe,
                                    const uint deltaLobeIndex,
                                    const bool verifyDominantFlag,
                                    const WorkingContext workingContext)
    {
        const ShadingData shadingData = surfaceData.shadingData;
        PathState newPath                       = oldPath;
        newPath.SetDir(lobe.dir);
        newPath.SetThp(newPath.GetThp() * lobe.thp * surfaceData.layerGain);
        newPath.SetOrigin(shadingData.computeNewRayOrigin(lobe.transmission == 0));
        newPath.setFlag(PathFlags::seesViewModels, surfaceData.viewModel);
        newPath.setDeltaTransmissionPath(oldPath.isDeltaTransmissionPath() && lobe.transmission != 0);
        newPath.setTransmissionOnlyPath(oldPath.isTransmissionOnlyPath() && lobe.transmission != 0);
        newPath.stableBranchID = DenoisingLayersAdvanceBranchID(oldPath.stableBranchID, deltaLobeIndex);
        newPath.setScatterDelta();
        const bool supportedReflection = oldPath.getVertexIndex() == 1 && lobe.transmission == 0 &&
            oldPath.GetMotionVectorSceneLength() == 0 &&
            dot(surfaceData.previousReflectionPlane.xyz, surfaceData.previousReflectionPlane.xyz) > 0.5;
        newPath.setFlag(PathFlags::unsupportedMotionPath,
            oldPath.hasFlag(PathFlags::unsupportedMotionPath) || !supportedReflection);
        newPath.setFlag(PathFlags::changedMotionPath,
            oldPath.hasFlag(PathFlags::changedMotionPath) || !surfaceData.previousSurfaceUnchanged);
        newPath.setFlag(PathFlags::lostSurfacePath,
            oldPath.hasFlag(PathFlags::lostSurfacePath) || !surfaceData.hasPreviousSurface);
        newPath.previousReflectionPlane = supportedReflection ? surfaceData.previousReflectionPlane :
            DenoisingLayersGetPreviousRay(oldPath, rayDir, surfaceData, lobe);

        if (lobe.transmission == 0)
        {
            newPath.setScatterSpecular();
        }
        else
        {
            newPath.setScatterTransmission();
#if RTXPT_NESTED_DIELECTRICS_QUALITY > 0 || defined(__INTELLISENSE__)
            if (!shadingData.mtl.isThinSurface())
            {
                uint nestedPriority = shadingData.mtl.getNestedPriority();
                newPath.interiorList.handleIntersection(shadingData.materialID, nestedPriority, shadingData.frontFacing);
                newPath.setInsideDielectricVolume(!newPath.interiorList.isEmpty());
            }
#endif
        }

        if (newPath.GetMotionVectorSceneLength() == 0)
        {
            lpfloat3x3 localT;
            if (lobe.transmission != 0)
            {
                localT = (lpfloat3x3)MatrixRotateFromTo(lobe.dir, rayDir);
            }
            else
            {
                const lpfloat3x3 toTangent = lpfloat3x3(shadingData.T, shadingData.B, shadingData.N);
                const lpfloat3x3 mirror    = lpfloat3x3(1, 0, 0, 0, 1, 0, 0, 0, -1);
                localT = mul(mirror, toTangent);
                localT = mul(transpose(toTangent), localT);
            }
            newPath.SetImageXform(mul(newPath.GetImageXform(), localT));
        }

        if (verifyDominantFlag && newPath.hasFlag(PathFlags::denoisingLayerOnDominantBranch))
        {
            int psdDominantDeltaLobeIndex = int(shadingData.mtl.getPSDDominantDeltaLobeP1()) - 1;
            if (deltaLobeIndex != psdDominantDeltaLobeIndex)
                newPath.setFlag(PathFlags::denoisingLayerOnDominantBranch, false);
        }

        return newPath;
    }
#endif

#if PATH_TRACER_MODE != PATH_TRACER_MODE_REFERENCE
    // Returns whether the surface became the base of its denoising layer, which BuildDenoisingLayers stores; never in
    // another mode.
    inline bool DenoisingLayersHandleHit(inout PathState path,
                                      const float3 rayOrigin,
                                      const float3 rayDir,
                                      const float rayTCurrent,
                                      const WorkingContext workingContext,
                                      const SurfaceData surfaceData,
                                      float volumeAbsorption,
                                      float3 surfaceEmission,
                                      bool pathStopping)
    {
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS || defined(__INTELLISENSE__)
        const uint  vertexIndex    = path.getVertexIndex();
        const uint  currentSPIndex = path.getDenoisingLayerIndex();
        const uint2 pixelPos       = path.GetPixelPos();

        if (surfaceData.shadingData.mtl.isPSDBlockMotionVectorsAtSurface() &&
            path.GetMotionVectorSceneLength() == 0)
        {
            path.SetMotionVectorSceneLength(path.GetSceneLength());
        }

        if (vertexIndex == 1)
            workingContext.DenoisingLayers.StoreFirstHitRayLengthAndClearDominantToZero(pixelPos, path.GetSceneLength());

        bool  setAsBase          = true;
        float passthroughOverride = 0.0;
        if ((vertexIndex < workingContext.PtConsts.maxDenoisingLayerVertexDepth) && !pathStopping)
        {
            DeltaLobe deltaLobes[cMaxDeltaLobes];
            uint      deltaLobeCount;
            float     nonDeltaPart;
            surfaceData.bsdf.evalDeltaLobes(surfaceData.shadingData, deltaLobes, deltaLobeCount, nonDeltaPart);
            deltaLobeCount = max(cMaxDeltaLobes - 1, deltaLobeCount);

            bool  potentiallyVolumeTransmission = false;
            float pathThp                       = Average(path.GetThp());
            const float nonDeltaIgnoreThreshold = 1e-5;
            const float deltaIgnoreThreshold    = 0.001f;
            bool hasNonDeltaLobes               = nonDeltaPart > nonDeltaIgnoreThreshold;
            passthroughOverride                 = saturate(1.0 - nonDeltaPart * 10.0);

            uint nonZeroDeltaLobes     = 0u; // packed indices (AppendPackedIndex)
            int  nonZeroDeltaLobeCount = 0;
            for (int k = 0; k < deltaLobeCount; k++)
            {
                DeltaLobe lobe = deltaLobes[k];
                const float thp = Average(lobe.thp);
                if (thp > deltaIgnoreThreshold)
                {
                    AppendPackedIndex(nonZeroDeltaLobes, nonZeroDeltaLobeCount, uint(k));
                    potentiallyVolumeTransmission |= lobe.transmission != 0;
                }
            }

            if (nonZeroDeltaLobeCount > 0)
            {
                bool allowPSR = workingContext.PtConsts.allowPrimarySurfaceReplacement != 0 &&
                    (nonZeroDeltaLobeCount == 1) &&
                    (currentSPIndex == 0) &&
                    !potentiallyVolumeTransmission;
                allowPSR &= !surfaceData.shadingData.mtl.isPSDBlockMotionVectorsAtSurface();

                bool canReuseExisting = (currentSPIndex != 0) && (nonZeroDeltaLobeCount > 0);
                canReuseExisting |= allowPSR;
                canReuseExisting &= !hasNonDeltaLobes;

                int  availablePlaneCount;
                uint availablePlanes;
                workingContext.DenoisingLayers.GetAvailableEmptyPlanes(pixelPos, availablePlaneCount, availablePlanes);

                canReuseExisting &= (currentSPIndex == 0) ||
                    (surfaceData.shadingData.mtl.getPSDDominantDeltaLobeP1() > 0);
                nonZeroDeltaLobeCount = min(nonZeroDeltaLobeCount, availablePlaneCount + canReuseExisting);

                int lobeForReuse = -1;
                if (canReuseExisting)
                {
                    lobeForReuse = int(GetPackedIndex(nonZeroDeltaLobes, nonZeroDeltaLobeCount - 1));
                    nonZeroDeltaLobeCount--;
                }

                for (int i = 0; i < nonZeroDeltaLobeCount; i++)
                {
                    const int  lobeToExplore = int(GetPackedIndex(nonZeroDeltaLobes, i));
                    const uint planeIndex    = GetPackedIndex(availablePlanes, i);
                    PathState splitPath = PathTracer::SplitDeltaPath(
                        path, rayDir, surfaceData, GetDeltaLobe(deltaLobes, lobeToExplore), lobeToExplore, true, workingContext);
                    splitPath.setDenoisingLayerIndex(planeIndex);
                    PathPayload splitPayload = PathPayload::pack(splitPath);
                    workingContext.DenoisingLayers.StoreExplorationStart(
                        pixelPos, planeIndex, splitPayload.packed);
                }

                if (lobeForReuse != -1)
                {
                    setAsBase = false;
                    path = PathTracer::SplitDeltaPath(
                        path, rayDir, surfaceData, GetDeltaLobe(deltaLobes, lobeForReuse), lobeForReuse, nonZeroDeltaLobeCount > 0, workingContext);
                }
            }
        }

        if (setAsBase)
        {
            const Ray cameraRay = Bridge::computeCameraRay(pixelPos);
            const float3x3 imageXform = path.GetImageXform();
            const bool blockedAtSurface = path.GetMotionVectorSceneLength() != 0;

            float sceneLengthForMVs = blockedAtSurface ? path.GetMotionVectorSceneLength() : path.GetSceneLength();
            float3 virtualWorldPos  = cameraRay.origin + cameraRay.dir * sceneLengthForMVs;
            float3 worldMotion      = surfaceData.prevPosW - surfaceData.shadingData.posW;
            // The history stays unsupported: the motion follows the ripples of water only where they do not fold the image. It is
            // for DLSS RR, which takes the history of such a path all the same (DenoisingGuidesRR.hlsli).
            if (!blockedAtSurface)
                worldMotion += DenoisingLayersGetScrolledMotion(path, rayDir, surfaceData.shadingData.faceNCorrected);
            float3 virtualWorldMotion = mul(imageXform, worldMotion);
            const bool singleReflection = vertexIndex == 2 && !blockedAtSurface &&
                !path.hasFlag(PathFlags::unsupportedMotionPath);
            const bool throughPanes = !blockedAtSurface && !path.hasFlag(PathFlags::lostSurfacePath) &&
                DenoisingLayersSeesThroughPanes(path, rayDir, cameraRay.dir);
            bool historyValid = surfaceData.previousSurfaceValid && (vertexIndex == 1 || singleReflection || throughPanes);
            // A path without supported motion still reprojects onto itself when neither the camera nor any surface
            // along it changed since the previous frame: its motion is zero.
            historyValid = historyValid || (surfaceData.previousSurfaceUnchanged &&
                !path.hasFlag(PathFlags::changedMotionPath) && DenoisingLayersCameraUnchanged());
            float3 previousVirtualPos = virtualWorldPos + virtualWorldMotion;
            if (singleReflection)
            {
                const float4 plane = path.previousReflectionPlane;
                previousVirtualPos = surfaceData.prevPosW -
                    2.0 * (dot(plane.xyz, surfaceData.prevPosW) + plane.w) * plane.xyz;
                virtualWorldMotion = previousVirtualPos - virtualWorldPos;
            }
            historyValid = historyValid && all(isfinite(previousVirtualPos)) &&
                all(isfinite(virtualWorldMotion)) && all(abs(virtualWorldMotion) <= HLF_MAX);
            float3 motionVectors      = Bridge::computeMotionVector(virtualWorldPos, virtualWorldPos + virtualWorldMotion);
            historyValid = historyValid && all(isfinite(motionVectors)) && all(abs(motionVectors) <= HLF_MAX) &&
                mul(float4(previousVirtualPos, 1.0), g_Const.previousView.MatWorldToClipNoOffset).w > 0.0;
            motionVectors = all(isfinite(motionVectors)) ? clamp(motionVectors, -HLF_MAX, HLF_MAX) : 0.0.xxx;
            const bool lostSurface = !surfaceData.hasPreviousSurface || path.hasFlag(PathFlags::lostSurfacePath);
            const float history = historyValid ? kLayerHistoryValid : lostSurface ? kLayerHistoryLostSurface : kLayerHistoryUnsupported;

            float roughness    = saturate(surfaceData.bsdf.standardData.Roughness());
            float3 worldNormal = normalize(mul((float3x3)imageXform, surfaceData.shadingData.N));

            float3 diffBSDFEstimate;
            float3 specBSDFEstimate;
            surfaceData.bsdf.estimateSpecDiffBSDF(
                diffBSDFEstimate, specBSDFEstimate, surfaceData.shadingData.N, surfaceData.shadingData.V);

            if (blockedAtSurface)
                roughness *= kSpecularRoughnessThreshold * 0.95;

            bool isDominant = path.hasFlag(PathFlags::denoisingLayerOnDominantBranch);
            workingContext.DenoisingLayers.StoreDenoisingLayer(pixelPos,
                                                         currentSPIndex,
                                                         vertexIndex,
                                                         rayOrigin,
                                                         rayDir,
                                                         path.stableBranchID,
                                                         path.GetSceneLength(),
                                                         rayTCurrent,
                                                         path.GetThp(),
                                                         virtualWorldMotion,
                                                         roughness,
                                                         worldNormal,
                                                         diffBSDFEstimate,
                                                         specBSDFEstimate,
                                                         isDominant,
                                                         path.flagsAndVertexIndex,
                                                         path.packedCounters,
                                                         float4(previousVirtualPos, history));
            StoreDenoisingLayerInteriorList(path, workingContext);

            if (isDominant)
            {
                Bridge::ExportSurface(path, surfaceData, sceneLengthForMVs, motionVectors);
                u_MotionVectors[pixelPos].w = historyValid ? 1.0 : 0.0;
            }

            path.terminate();
        }
        return setAsBase;
#else
        return false;
#endif
    }

#if PATH_TRACER_MODE == PATH_TRACER_MODE_FILL_DENOISING_LAYERS || defined(__INTELLISENSE__)
    inline void DenoisingLayersOnScatter(inout PathState path, const BSDFSample bs, const WorkingContext workingContext)
    {
        const uint2 pixelPos = path.GetPixelPos();
        const bool wasOnDenoisingLayer = path.hasFlag(PathFlags::denoisingLayerOnPlane);
        if (wasOnDenoisingLayer)
            path.setFlag(PathFlags::denoisingLayerBaseScatterDiff,
                         (bs.lobe & (kBSDFLobeDiffuseReflection | kBSDFLobeDiffuseTransmission)) != 0);
        path.setFlag(PathFlags::denoisingLayerOnPlane, false);

        const uint nextVertexIndex = path.getVertexIndex() + 1;
        if (path.hasFlag(PathFlags::denoisingLayerOnBranch) && nextVertexIndex <= cDenoisingLayerMaxVertexIndex)
        {
            path.stableBranchID = DenoisingLayersAdvanceBranchID(path.stableBranchID, bs.getDeltaLobeIndex());
            bool onStablePath   = false;
            for (uint spi = 0; spi < cDenoisingLayerCount; spi++)
            {
                const uint planeBranchID = workingContext.DenoisingLayers.GetBranchID(pixelPos, spi);
                if (planeBranchID == cDenoisingLayerInvalidBranchID)
                    continue;

                if (DenoisingLayerIsOnPlane(planeBranchID, path.stableBranchID))
                {
                    workingContext.DenoisingLayers.CommitDenoiserRadiance(path);
                    path.setDenoisingLayerIndex(spi);
                    path.setFlag(PathFlags::denoisingLayerOnDominantBranch,
                                 spi == workingContext.DenoisingLayers.LoadDominantIndex(pixelPos));
                    path.setFlag(PathFlags::denoisingLayerOnPlane, true);
                    path.setCounter(PackedCounters::BouncesFromDenoisingLayer, 0);
                    onStablePath = true;
                    break;
                }

                onStablePath |= DenoisingLayerIsOnStablePath(planeBranchID,
                                                          DenoisingLayersVertexIndexFromBranchID(planeBranchID),
                                                          path.stableBranchID,
                                                          nextVertexIndex);
            }
            path.setFlag(PathFlags::denoisingLayerOnBranch, onStablePath);
        }
        else
        {
            path.stableBranchID = cDenoisingLayerInvalidBranchID;
            path.setFlag(PathFlags::denoisingLayerOnBranch, false);
            path.incrementCounter(PackedCounters::BouncesFromDenoisingLayer);
        }

        if (!path.hasFlag(PathFlags::denoisingLayerOnPlane))
            path.incrementCounter(PackedCounters::BouncesFromDenoisingLayer);

        // A delta transition to another retained plane replaces the current surface;
        // only start a guide when stochastic continuation leaves this layer itself.
        if (wasOnDenoisingLayer && !path.hasFlag(PathFlags::denoisingLayerOnPlane))
        {
            const uint lobe = path.hasFlag(PathFlags::denoisingLayerBaseScatterDiff) ?
                kDenoisingHitDistanceDiffuse : kDenoisingHitDistanceSpecular;
            workingContext.DenoisingLayers.BeginHitDistance(path, lobe);
        }
    }
#endif

    inline void DenoisingLayersHandleMiss(inout PathState path,
                                       float3 emission,
                                       const float3 rayOrigin,
                                       const float3 rayDir,
                                       const float rayTCurrent,
                                       const WorkingContext workingContext)
    {
        const uint2 pixelPos = path.GetPixelPos();
#if PATH_TRACER_MODE == PATH_TRACER_MODE_BUILD_DENOISING_LAYERS || defined(__INTELLISENSE__)
        const uint vertexIndex = path.getVertexIndex();
        if (vertexIndex == 1)
            workingContext.DenoisingLayers.StoreFirstHitRayLengthAndClearDominantToZero(pixelPos, kMaxRayTravel);

        const Ray cameraRay = Bridge::computeCameraRay(pixelPos);
        const bool blockedAtSurface = path.GetMotionVectorSceneLength() != 0;
        const float sceneLengthForMVs = blockedAtSurface ?
            path.GetMotionVectorSceneLength() :
            kEnvironmentMapSceneDistance;
        const float3 virtualWorldPos = cameraRay.origin + cameraRay.dir * sceneLengthForMVs;
        // What DenoisingLayersGetScrolledMotion is for a surface, for the sky, which the turn of the ray alone moves.
        float3 previousVirtualPos = virtualWorldPos;
        if (!blockedAtSurface && DenoisingLayersHasPreviousRay(path))
            previousVirtualPos += mul(path.GetImageXform(), rayDir - path.previousReflectionPlane.xyz) * sceneLengthForMVs;
        float3 motionVectors = Bridge::computeMotionVector(virtualWorldPos, previousVirtualPos);
        motionVectors = all(isfinite(motionVectors)) ? clamp(motionVectors, -HLF_MAX, HLF_MAX) : 0.0.xxx;

        bool isDominant = path.hasFlag(PathFlags::denoisingLayerOnDominantBranch);
        float3 skyAlbedo = sqrt(ReinhardMax(emission));
        const float missSceneLength = blockedAtSurface ? sceneLengthForMVs : asfloat(0x7f800000);
        const float history = path.hasFlag(PathFlags::lostSurfacePath) ? kLayerHistoryLostSurface : kLayerHistoryUnsupported;

        workingContext.DenoisingLayers.StoreDenoisingLayer(pixelPos,
                                                     path.getDenoisingLayerIndex(),
                                                     vertexIndex,
                                                     rayOrigin,
                                                     rayDir,
                                                     path.stableBranchID,
                                                     missSceneLength,
                                                     0.0,
                                                     path.GetThp(),
                                                     0.0.xxx,
                                                     blockedAtSurface ? 0.1 : 1.0,
                                                     -rayDir,
                                                     skyAlbedo,
                                                     blockedAtSurface ? 0.5.xxx : 0.xxx,
                                                     isDominant,
                                                     path.flagsAndVertexIndex,
                                                     path.packedCounters,
                                                     float4(previousVirtualPos, history));
        StoreDenoisingLayerInteriorList(path, workingContext);

        if (isDominant)
            Bridge::ExportNonSurface(path, virtualWorldPos, motionVectors);
#endif
    }
#endif
}

#endif // __PATH_TRACER_DENOISING_LAYERS_HLSLI__
