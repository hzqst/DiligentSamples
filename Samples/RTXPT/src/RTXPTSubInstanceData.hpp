/*
 *  Copyright 2026 Diligent Graphics LLC
 *
 *  Licensed under the Apache License, Version 2.0 (the "License");
 */

#pragma once

#include <cstddef>

#include "BasicTypes.h"
#include "BasicMath.hpp"

namespace Diligent
{

// One entry per TLAS geometry; the shaders index it with InstanceID() + GeometryIndex().
struct SubInstanceData
{
    Uint32 MaterialID             = 0;
    Uint32 Flags                  = 0;
    Uint32 IndexOffset            = 0;
    Uint32 IndexCount             = 0;
    Uint32 VertexOffset           = 0;
    Uint32 VertexCount            = 0;
    Uint32 EmissiveTriangleOffset = 0;
    Uint32 DirectionOffset        = 0;
    // Current triangle indices/local positions are also the previous rigid surface when the validity flag is set.
    float4x4 PreviousTransform    = float4x4::Identity();
    Uint32   PreviousVertexOffset = 0;
    // RTXPTInstanceNearFade; NearFadeEnd is 0 for a surface that does not fade.
    float NearFadeStart = 0;
    float NearFadeEnd   = 0;
    // The record of RTXPTSceneFrame::pCelshadeBuffer that cel shades the surface, kRTXPTNoCelshadeIndex for none.
    Uint32 CelshadeIndex = 0;
    // RTXPTInstanceDesc::Opacity; 1 for a transmissive material.
    float Opacity = 1;
    // Up to the 16 byte alignment of PreviousTransform, to which Vulkan rounds the stride.
    Uint32 Padding0 = 0;
    Uint32 Padding1 = 0;
    Uint32 Padding2 = 0;
};
static_assert(sizeof(SubInstanceData) == 128, "SubInstanceData layout must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SubInstanceData, PreviousVertexOffset) == 96, "PreviousVertexOffset must match the shader");
static_assert(offsetof(SubInstanceData, NearFadeStart) == 100, "NearFadeStart must match the shader");
static_assert(offsetof(SubInstanceData, NearFadeEnd) == 104, "NearFadeEnd must match the shader");
static_assert(offsetof(SubInstanceData, CelshadeIndex) == 108, "CelshadeIndex must match the shader");
static_assert(offsetof(SubInstanceData, Opacity) == 112, "Opacity must match the shader");
static_assert(offsetof(SubInstanceData, PreviousTransform) == 32, "PreviousTransform offset must match the shader");
static_assert(offsetof(SubInstanceData, IndexOffset) == 8, "SubInstanceData IndexOffset offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SubInstanceData, VertexOffset) == 16, "SubInstanceData VertexOffset offset must match PathTracer/PathTracerShared.h");
static_assert(offsetof(SubInstanceData, EmissiveTriangleOffset) == 24, "SubInstanceData EmissiveTriangleOffset offset must match PathTracer/PathTracerShared.h");

// Flag bits for SubInstanceData::Flags.
constexpr Uint32 kSubInstanceFlag_Indexed                = 0x1u;
constexpr Uint32 kSubInstanceFlag_Skinned                = 0x2u;
constexpr Uint32 kSubInstanceFlag_PreviousRigidSurface   = 0x4u;
constexpr Uint32 kSubInstanceFlag_PreviousSkinnedSurface = 0x8u;
// Geometric correspondence does not imply that the previous reflector used the same material/normal map.
constexpr Uint32 kSubInstanceFlag_PreviousMaterial = 0x10u;
// The previous surface has the current transform and pose: the surface did not move since the previous frame.
constexpr Uint32 kSubInstanceFlag_UnchangedSurface = 0x20u;
constexpr Uint32 kSubInstanceFlag_Directions       = 0x40u;
// The surface of a view model (RTXPTInstanceDesc::ViewModel).
constexpr Uint32 kSubInstanceFlag_ViewModel = 0x80u;
// The vertices are mirrored (RTXPTInstanceDesc::MirroredVertices).
constexpr Uint32 kSubInstanceFlag_MirroredVertices = 0x100u;

} // namespace Diligent
