#ifndef __PATH_TRACER_EMISSION_HLSLI__
#define __PATH_TRACER_EMISSION_HLSLI__

// The emission of materials with kMaterialFlagDisplayReferredEmission. As cel shading (PathTracerCelshade.hlsli), it is a
// look for the viewer: only the camera and the paths that leave it through delta lobes alone see it, in mirrors and
// through glass. Every other path, light sampling and SHaRC take the emission of the material, so that the light the
// surface gives the scene does not change with the exposure of the viewer.

#include "PathTracerShared.h"

namespace PathTracer
{
    // The largest value of the half precision targets that hold the radiance: the layers in working units, and the HDR of the
    // view in scene units.
    static const float kMaxHalfRadiance = 65504.0;

    // What path sees of emission, in working units, of a surface with materialFlags: that of a display-referred material
    // without the exposure that tone mapping applies to the view later. A color beyond the targets keeps its hue.
    float3 GetVisibleEmission(const PathState path, const uint materialFlags, const float3 emission)
    {
#if RTXPT_SHARC_TRAIN
        return emission;
#else
        const bool displayReferred = (materialFlags & kMaterialFlagDisplayReferredEmission) != 0u;
        if (!displayReferred || !path.isDeltaOnlyPath() || g_Const.ptConsts.displayExposure <= 0.0)
            return emission;

        const float exposure = g_Const.ptConsts.displayExposure * t_DisplayExposure.Load(int3(0, 0, 0));
        const float peak     = max(emission.r, max(emission.g, emission.b)) * max(1.0, 1.0 / g_Const.ptConsts.radianceScale);
        if (!(exposure > 0.0) || !(peak > 0.0))
            return emission;

        return emission * min(1.0 / exposure, kMaxHalfRadiance / peak);
#endif
    }
}

#endif // __PATH_TRACER_EMISSION_HLSLI__
