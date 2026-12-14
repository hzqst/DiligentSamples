#ifndef __CONFIG_H__
#define __CONFIG_H__

// Path-tracer compile-time configuration. Values mirror
// D:/RTXPT-fork/Rtxpt/Shaders/PathTracer/Config.h.
#define PATH_TRACER_MODE_REFERENCE              0
#define PATH_TRACER_MODE_BUILD_DENOISING_LAYERS 1
#define PATH_TRACER_MODE_FILL_DENOISING_LAYERS  2

#ifndef PATH_TRACER_MODE
#    define PATH_TRACER_MODE PATH_TRACER_MODE_REFERENCE
#endif

#define RTXPT_PRIMARY_RAY_INDEX    0
#define RTXPT_VISIBILITY_RAY_INDEX 1
#define RTXPT_HIT_GROUP_STRIDE     2

#ifndef RTXPT_ENABLE_RAY_CONE_TEXTURE_LOD
#    define RTXPT_ENABLE_RAY_CONE_TEXTURE_LOD 1
#endif

#ifndef RTXPT_USE_INLINE_VISIBILITY
#    define RTXPT_USE_INLINE_VISIBILITY 0
#endif

#ifndef ENABLE_DEBUG_VIZUALISATIONS
#    define ENABLE_DEBUG_VIZUALISATIONS 0
#endif

#ifndef ENABLE_DEBUG_DELTA_TREE_VIZUALISATION
#    define ENABLE_DEBUG_DELTA_TREE_VIZUALISATION 0
#endif

// C++ supplies MATERIAL_TEXTURE_COUNT and MATERIAL_SAMPLER_COUNT as nonzero bindless table capacities.
// Materials without textures use the same pipelines with placeholder table entries.

#if NON_PATH_TRACING_PASS || defined(__cplusplus) || (__SHADER_TARGET_MAJOR < 6 || __SHADER_TARGET_MINOR < 6)
#    define PAYLOAD_QUALIFIER
#    define PAYLOAD_FIELD_RW_ALL
#    define PAYLOAD_FIELD_READCALLER
#else
#    define PAYLOAD_QUALIFIER [raypayload]
#    define PAYLOAD_FIELD_RW_ALL     : read(caller, closesthit, anyhit, miss) : write(caller, closesthit, anyhit, miss)
#    define PAYLOAD_FIELD_READCALLER : read(caller) : write(closesthit, anyhit, miss)
#endif

#endif // __CONFIG_H__
