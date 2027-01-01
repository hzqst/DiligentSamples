#include "Config.h"

#include "PathTracer.hlsli"

using ActiveRayPayload = PathPayload;

[shader("miss")]
void main(inout ActiveRayPayload Payload)
{
    PathState path = PathPayload::unpack(Payload);
    PathTracer::WorkingContext workingContext = GetWorkingContext();
#if RTXPT_ENABLE_SKY_OCCLUDERS && !RTXPT_SHARC_TRAIN
    // Ray generation ended the ray at a sky occluder if it is shorter than it would be otherwise (PathTracerSample.rgen).
#    if PATH_TRACER_MODE == PATH_TRACER_MODE_REFERENCE
    const float sceneTMax = path.getVertexIndex() == 0u ? Bridge::computeCameraRay(path.GetPixelPos()).tMax : kMaxRayTravel;
#    else
    const float sceneTMax = kMaxRayTravel;
#    endif
    if (RayTCurrent() < sceneTMax)
        PathTracer::AbsorbToSkyOccluder(path, RayTCurrent());
#endif
    // Not RayTCurrent(): a ray that ends at a sky occluder sees the environment, which is infinitely far.
    PathTracer::HandleMiss(path, WorldRayOrigin(), WorldRayDirection(), kMaxRayTravel, workingContext);
    Payload = PathPayload::pack(path);
}
