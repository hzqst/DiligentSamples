#ifndef __PATH_TRACER_EMISSION_HLSLI__
#define __PATH_TRACER_EMISSION_HLSLI__

// The emission of materials with kMaterialFlagDisplayReferredEmission. As cel shading (PathTracerCelshade.hlsli), it is a
// look for the viewer: only the camera and the paths that leave it through delta lobes alone see it, in mirrors and
// through glass. Every other path, light sampling and SHaRC take the emission of the material, so that the light the
// surface gives the scene does not change with the exposure of the viewer.

#include "PathTracerShared.h"

namespace PathTracer
{
    // The brightest channel of the emission that the viewer sees. The targets that hold it are half precision, up to 65504:
    // this leaves room for the light the surface reflects.
    static const float kMaxVisibleEmission = 60000.0;

    // What path sees of emission, in working units, of a surface with materialFlags: that of a display-referred material
    // over the exposure that tone mapping applies to the view later. The limit of its brightest channel keeps the hue.
    float3 GetVisibleEmission(const PathState path, const uint materialFlags, const float3 emission)
    {
#if RTXPT_SHARC_TRAIN
        return emission;
#else
        if (!HasDisplayReferredEmission(materialFlags) || !path.isDeltaOnlyPath() || g_Const.ptConsts.displayExposure <= 0.0)
            return emission;

        const float exposure = g_Const.ptConsts.displayExposure * t_DisplayExposure.Load(int3(0, 0, 0));
        // The layers hold working units and the HDR of the view scene units: the limit applies to the larger of both.
        const float brightest = max(emission.r, max(emission.g, emission.b)) * max(1.0, 1.0 / g_Const.ptConsts.radianceScale);
        if (exposure <= 0.0 || brightest <= 0.0)
            return emission;

        return emission * min(1.0 / exposure, kMaxVisibleEmission / brightest);
#endif
    }
}

#endif // __PATH_TRACER_EMISSION_HLSLI__
