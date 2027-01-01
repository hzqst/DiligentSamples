#include "Config.h"

#include "PathTracer.hlsli"

using ActiveRayPayload = PathPayload;

[shader("miss")]
void main(inout ActiveRayPayload Payload)
{
    PathState path = PathPayload::unpack(Payload);
    PathTracer::WorkingContext workingContext = GetWorkingContext();
    // Not RayTCurrent(): a ray that ends at a sky occluder sees the environment, which is infinitely far.
    PathTracer::HandleMiss(path, WorldRayOrigin(), WorldRayDirection(), kMaxRayTravel, workingContext);
    Payload = PathPayload::pack(path);
}
