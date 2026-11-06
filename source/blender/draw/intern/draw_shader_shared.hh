/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup draw
 */

#pragma once

#include "GPU_shader_shared_utils.hh"
#ifdef GPU_SHADER
#  include "gpu_shader_math_vector_reduce.bsl.hh"
#endif

#ifndef GPU_SHADER
#  include "BLI_math_vector.hh"
#  include "GPU_shader.hh"
#  include "draw_defines.hh"

#  if defined(__cplusplus) && !defined(GPU_SHADER)

/* Defined on windows in `windows.h`. */
#    undef far
#    undef near

namespace blender {
#  endif

struct ViewCullingData;
struct ViewMatrices;
struct ObjectMatrices;
struct ObjectInfos;
struct ObjectBounds;
struct VolumeInfos;
struct GSplatInfos;
struct CurvesInfos;
struct ObjectAttribute;
struct LayerAttribute;
struct DrawCommand;
struct DispatchCommand;
struct DRWDebugPrintBuffer;
struct DRWDebugVertPair;
struct DRWDebugDrawBuffer;
struct FrustumCorners;
struct FrustumPlanes;

/* __cplusplus is true when compiling with MSL. */
#  if defined(__cplusplus) && !defined(GPU_SHADER)
/* C++ only forward declarations. */
struct Object;
struct Scene;
struct ViewLayer;
struct GPUUniformAttr;
struct GPULayerAttr;

namespace draw {

class ObjectRef;

}  // namespace draw

using namespace math;

#  endif
#endif

#define DRW_SHADER_SHARED_H

[[maybe_unused]] static constexpr int DRW_RESOURCE_CHUNK_LEN = 512;

/* Define the maximum number of grid we allow in a volume UBO. */
[[maybe_unused]] static constexpr int DRW_GRID_PER_VOLUME_MAX = 16;

/* Define the maximum number of attribute we allow in a curves UBO.
 * This should be kept in sync with `GPU_ATTR_MAX` */
[[maybe_unused]] static constexpr int DRW_ATTRIBUTE_PER_CURVES_MAX = 15;

/* -------------------------------------------------------------------- */
/** \name Views
 * \{ */

/* NOTE: Legacy, should be removed after we port everything to BSL. */

/** Global that needs to be set correctly in each shader stage. */
[[maybe_unused]] static uint drw_view_id = 0;

#if !defined(DRW_VIEW_LEN) && !defined(GLSL_CPP_STUBS)
/* Single-view case (default). */
#  define DRW_VIEW_LEN 1
#  define DRW_VIEW_SHIFT 0
#  define DRW_VIEW_FROM_RESOURCE_ID
#else

/* Multi-view case. */
/** This should be already defined at shaderCreateInfo level. */
// #  define DRW_VIEW_LEN 64
/**
 * In order to reduce the memory requirements, the view id is merged with resource id to avoid
 * doubling the memory required only for view indexing.
 */
/** \note This is simply log2(DRW_VIEW_LEN) but making sure it is optimized out. */
#  define DRW_VIEW_SHIFT \
    ((DRW_VIEW_LEN > 32) ? 6 : \
     (DRW_VIEW_LEN > 16) ? 5 : \
     (DRW_VIEW_LEN > 8)  ? 4 : \
     (DRW_VIEW_LEN > 4)  ? 3 : \
     (DRW_VIEW_LEN > 2)  ? 2 : \
                           1)
#  define DRW_VIEW_MASK ~(0xFFFFFFFFu << DRW_VIEW_SHIFT)
#  define DRW_VIEW_FROM_RESOURCE_ID drw_view_id = (drw_resource_id_raw() & DRW_VIEW_MASK)
#endif

struct [[host_shared]] FrustumCorners {
  float4 corners[8];
};

struct [[host_shared]] FrustumPlanes {
  /* [0] left
   * [1] right
   * [2] bottom
   * [3] top
   * [4] near
   * [5] far */
  float4 planes[6];
};

struct [[host_shared]] ViewCullingData {
  /** \note float3 array padded to float4. */
  /** Frustum corners. */
  struct FrustumCorners frustum_corners;
  struct FrustumPlanes frustum_planes;
  float4 bound_sphere;
};

struct [[host_shared]] ViewMatrices {
  float4x4 viewmat;
  float4x4 viewinv;
  float4x4 winmat;
  float4x4 wininv;

  /* Returns true if the current view has a perspective projection matrix. */
  bool is_perspective() const
  {
    return winmat[3][3] == 0.0f;
  }

  /* Returns the view forward vector, going towards the viewer. */
  float3 forward() const
  {
    return viewinv[2].xyz();
  }

  /* Returns the view up vector. */
  float3 up() const
  {
    return viewinv[1].xyz();
  }

  /* Returns the view right vector. */
  float3 right() const
  {
    return viewinv[0].xyz();
  }

  /* Returns the view origin. */
  float3 position() const
  {
    return viewinv[3].xyz();
  }

  /* Positive Z distance from the view origin. Faster than using `drw_point_world_to_view`. */
  float z_distance(float3 P) const
  {
    return dot(P - position(), -forward());
  }

  /* Returns the projection matrix far clip distance. */
  float far() const
  {
    if (is_perspective()) {
      return -winmat[3][2] / (winmat[2][2] + 1.0f);
    }
    return -(winmat[3][2] - 1.0f) / winmat[2][2];
  }

  /* Returns the projection matrix near clip distance. */
  float near() const
  {
    if (is_perspective()) {
      return -winmat[3][2] / (winmat[2][2] - 1.0f);
    }
    return -(winmat[3][2] + 1.0f) / winmat[2][2];
  }

  /**
   * Returns the world incident vector `V` (going towards the viewer)
   * from the world position `P` and the current view.
   */
  float3 world_incident_vector(float3 P) const
  {
    return is_perspective() ? normalize(position() - P) : forward();
  }

  /**
   * Returns the view incident vector `vV` (going towards the viewer)
   * from the view position `vP` and the current view.
   */
  float3 view_incident_vector(float3 vP) const
  {
    return is_perspective() ? normalize(-vP) : float3(0.0f, 0.0f, 1.0f);
  }

  /**
   * Transform position on screen UV space [0..1] to Normalized Device Coordinate space [-1..1].
   */
  template<typename T> T screen_to_ndc(T ss_P) const
  {
    return ss_P * 2.0f - 1.0f;
  }

  /**
   * Transform position in Normalized Device Coordinate [-1..1] to screen UV space [0..1].
   */
  template<typename T> T ndc_to_screen(T ndc_P) const
  {
    return ndc_P * 0.5f + 0.5f;
  }

  /* -------------------------------------------------------------------- */
  /** \name Transform Normal
   * \{ */

#ifdef GPU_SHADER /* `to_float3x3` doesn't exist on CPU side. */
  float3 normal_view_to_world(float3 vN) const
  {
    return (to_float3x3(viewinv) * vN);
  }

  float3 normal_world_to_view(float3 N) const
  {
    return (to_float3x3(viewmat) * N);
  }
#endif

  /** \} */

  /* -------------------------------------------------------------------- */
  /** \name Transform Position
   * \{ */

  float3 perspective_divide(float4 hs_P) const
  {
    return hs_P.xyz() / hs_P.w;
  }

  float3 point_view_to_world(float3 vP) const
  {
    return (viewinv * float4(vP, 1.0f)).xyz();
  }

  float4 point_view_to_homogenous(float3 vP) const
  {
    return (winmat * float4(vP, 1.0f));
  }

  float3 point_homogeneous_to_view(float4 hP) const
  {
    return (wininv * hP).xyz();
  }

  float3 point_view_to_ndc(float3 vP) const
  {
    return perspective_divide(point_view_to_homogenous(vP));
  }

  float3 point_world_to_view(float3 P) const
  {
    return (viewmat * float4(P, 1.0f)).xyz();
  }

  float4 point_world_to_homogenous(float3 P) const
  {
    return (winmat * (viewmat * float4(P, 1.0f)));
  }

  float3 point_homogeneous_to_world(float4 hP) const
  {
    return point_view_to_world(point_homogeneous_to_view(hP));
  }

  float3 point_world_to_ndc(float3 P) const
  {
    return perspective_divide(point_world_to_homogenous(P));
  }

  float3 point_ndc_to_view(float3 ssP) const
  {
    return perspective_divide(wininv * float4(ssP, 1.0f));
  }

  float3 point_ndc_to_world(float3 ssP) const
  {
    return point_view_to_world(point_ndc_to_view(ssP));
  }

  /** \} */

  /* -------------------------------------------------------------------- */
  /** \name Transform Screen Positions
   * \{ */

  float3 point_view_to_screen(float3 vP) const
  {
    return ndc_to_screen(point_view_to_ndc(vP));
  }

  float3 point_world_to_screen(float3 vP) const
  {
    return ndc_to_screen(point_world_to_ndc(vP));
  }

  float3 point_screen_to_view(float3 ssP) const
  {
    return point_ndc_to_view(screen_to_ndc(ssP));
  }

  float3 point_screen_to_world(float3 ssP) const
  {
    return point_view_to_world(point_screen_to_view(ssP));
  }

  float depth_view_to_screen(float v_depth) const
  {
    return point_view_to_screen(float3(0.0f, 0.0f, v_depth)).z;
  }

  float depth_screen_to_view(float ss_depth) const
  {
    return point_screen_to_view(float3(0.0f, 0.0f, ss_depth)).z;
  }

  /** \} */
};

template float ViewMatrices::screen_to_ndc<float>(float ss_P) const;
template float2 ViewMatrices::screen_to_ndc<float2>(float2 ss_P) const;
template float3 ViewMatrices::screen_to_ndc<float3>(float3 ss_P) const;
template float ViewMatrices::ndc_to_screen<float>(float ss_P) const;
template float2 ViewMatrices::ndc_to_screen<float2>(float2 ss_P) const;
template float3 ViewMatrices::ndc_to_screen<float3>(float3 ss_P) const;

/** \} */

/* -------------------------------------------------------------------- */
/** \name Debug draw shapes
 * \{ */

struct [[host_shared]] ObjectMatrices {
  float4x4 model;
  float4x4 model_inverse;

#ifndef GPU_SHADER
  void sync(const Object &object);
  void sync(const float4x4 &model_matrix);
#endif

#ifdef GPU_SHADER /* `to_float3x3` doesn't exist on CPU side. */
  /**
   * Usually Normal matrix is `transpose(inverse(ViewMatrix * ModelMatrix))`.
   *
   * But since it is slow to multiply matrices we decompose it. Decomposing
   * inversion and transposition both invert the product order leaving us with
   * the same original order:
   * transpose(ViewMatrixInverse) * transpose(ModelMatrixInverse)
   *
   * Knowing that the view matrix is orthogonal, the transpose is also the inverse.
   * NOTE: This is only valid because we are only using the mat3 of the ViewMatrixInverse.
   * ViewMatrix * transpose(ModelMatrixInverse)
   */
  float3x3 normal() const
  {
    return transpose(to_float3x3(model_inverse));
  }
  float3x3 normal_inverse() const
  {
    return transpose(to_float3x3(model));
  }
#endif

  /* -------------------------------------------------------------------- */
  /** \name Transform Normal
   *
   * Space conversion helpers for normal vectors.
   * \{ */

#ifdef GPU_SHADER /* `to_float3x3` doesn't exist on CPU side. */
  float3 normal_object_to_world(float3 lN) const
  {
    return normal() * lN;
  }

  float3 normal_world_to_object(float3 N) const
  {
    return normal_inverse() * N;
  }

  float3 normal_object_to_view(ViewMatrices view, float3 lN) const
  {
    return to_float3x3(view.viewmat) * (normal() * lN);
  }

  float3 normal_view_to_object(ViewMatrices view, float3 vN) const
  {
    return normal_inverse() * (to_float3x3(view.viewinv) * vN);
  }
#endif

  /** \} */

  /* -------------------------------------------------------------------- */
  /** \name Transform Point
   *
   * Space conversion helpers for points (coordinates).
   * \{ */

  float3 point_object_to_world(float3 lP) const
  {
    return (model * float4(lP, 1.0f)).xyz();
  }

  float3 point_world_to_object(float3 P) const
  {
    return (model_inverse * float4(P, 1.0f)).xyz();
  }

  float3 point_object_to_view(ViewMatrices view, float3 lP) const
  {
    return (view.viewmat * (model * float4(lP, 1.0f))).xyz();
  }

  float3 point_view_to_object(ViewMatrices view, float3 vP) const
  {
    return (model_inverse * (view.viewinv * float4(vP, 1.0f))).xyz();
  }

  float4 point_object_to_homogenous(ViewMatrices view, float3 lP) const
  {
    return view.winmat * (view.viewmat * (model * float4(lP, 1.0f)));
  }

  float3 point_object_to_ndc(ViewMatrices view, float3 lP) const
  {
    return view.perspective_divide(point_object_to_homogenous(view, lP));
  }

  /** \} */
};

enum [[host_shared]] eObjectInfoFlag : uint32_t {
  OBJECT_SELECTED = (1u << 0u),
  OBJECT_FROM_DUPLI = (1u << 1u),
  OBJECT_FROM_SET = (1u << 2u),
  OBJECT_ACTIVE = (1u << 3u),
  OBJECT_NEGATIVE_SCALE = (1u << 4u),
  OBJECT_HOLDOUT = (1u << 5u),
  /* Implies all objects that match the current active object's mode and able to be edited
   * simultaneously. Currently only applicable for edit mode. */
  OBJECT_ACTIVE_EDIT_MODE = (1u << 6u),
  /* Avoid skipped info to change culling. */
  OBJECT_NO_INFO = ~OBJECT_HOLDOUT
};

#ifndef GPU_SHADER
ENUM_OPERATORS(eObjectInfoFlag);
#endif

struct [[host_shared]] ObjectInfos {
  /** Uploaded as center + size. Converted to mul+bias to local coord. */
  packed_float3 orco_add;
  uint object_attrs_offset;
  packed_float3 orco_mul;
  uint object_attrs_len;

  float4 ob_color;
  uint index;
  /** Used for Light Linking in EEVEE */
  uint light_and_shadow_set_membership;
  float random;
  enum eObjectInfoFlag flag;
  float shadow_terminator_normal_offset;
  float shadow_terminator_geometry_offset;
  float _pad1;
  float _pad2;

#ifndef GPU_SHADER
  void sync();
  void sync(const draw::ObjectRef ref, bool is_active_object, bool is_active_edit_mode);
#endif
};

inline uint receiver_light_set_get(ObjectInfos object_infos)
{
  return object_infos.light_and_shadow_set_membership & 0xFFu;
}

inline uint blocker_shadow_set_get(ObjectInfos object_infos)
{
  return (object_infos.light_and_shadow_set_membership >> 8u) & 0xFFu;
}

struct [[host_shared]] ObjectBounds {
  /**
   * Uploaded as vertex (0, 4, 3, 1) of the bbox in local space, matching XYZ axis order.
   * Then processed by GPU and stored as (0, 4-0, 3-0, 1-0) in world space for faster culling.
   */
  float4 bounding_corners[4];
  /** Bounding sphere derived from the bounding corner. Computed on GPU. */
  float4 bounding_sphere;
  /** Radius of the inscribed sphere derived from the bounding corner. Computed on GPU. */
  float inner_sphere_radius() const
  {
    return bounding_corners[3].w;
  }
  void inner_sphere_radius_set(float value)
  {
    bounding_corners[3].w = value;
  }
  /** World-space AABB min corner decoded from #bounding_corners (origin + 3 corner sides). */
  float3 bounding_min() const
  {
    const float3 origin = bounding_corners[0].xyz();
    const float3 c1 = origin + bounding_corners[1].xyz();
    const float3 c2 = origin + bounding_corners[2].xyz();
    const float3 c3 = origin + bounding_corners[3].xyz();
    return float3(reduce_min(float4(origin.x, c1.x, c2.x, c3.x)),
                  reduce_min(float4(origin.y, c1.y, c2.y, c3.y)),
                  reduce_min(float4(origin.z, c1.z, c2.z, c3.z)));
  }

  /** World-space AABB max corner decoded from #bounding_corners (origin + 3 corner sides). */
  float3 bounding_max() const
  {
    const float3 origin = bounding_corners[0].xyz();
    const float3 c1 = origin + bounding_corners[1].xyz();
    const float3 c2 = origin + bounding_corners[2].xyz();
    const float3 c3 = origin + bounding_corners[3].xyz();
    return float3(reduce_max(float4(origin.x, c1.x, c2.x, c3.x)),
                  reduce_max(float4(origin.y, c1.y, c2.y, c3.y)),
                  reduce_max(float4(origin.z, c1.z, c2.z, c3.z)));
  }

#ifndef GPU_SHADER
  void sync();
  void sync(const Object &ob, float inflate_bounds = 0.0f);
  void sync(const float3 &center, const float3 &size);
#endif
};

/* Return true if `bounding_corners` are valid. Should be checked before accessing them.
 * Does not guarantee that `bounding_sphere` is valid.
 * Converting these bounds to an `IsectBox` may generate invalid clip planes.
 * For safe `IsectBox` generation check `drw_bounds_are_valid`. */
inline bool drw_bounds_corners_are_valid(ObjectBounds bounds)
{
  return bounds.bounding_sphere.w != -1.0f;
}

/* Return true if bounds are ready for culling.
 * In this case, both `bounding_corners` and `bounding_sphere` are valid.
 * These bounds can be safely converted to an `IsectBox` with valid clip planes. */
inline bool drw_bounds_are_valid(ObjectBounds bounds)
{
  return bounds.bounding_sphere.w >= 0.0f;
}

/** \} */

struct [[host_shared]] DrawMeshlet {
  /** First index, or vertex for a non-indexed batch, of this meshlet inside its batch. */
  int vertex_start;
  /** Number of indices, or vertices, in this meshlet. Zero marks an empty meshlet. */
  int vertex_count;
  /** Added to every index read, or -1 for a non-indexed batch. */
  int base_index;
  /** Object-space AABB, DRW_MESHLET_BOUNDS_BITS bits per axis-value quantized against the
   * object's own bounds. */
  uint packed_bounds;
};

#ifndef GPU_SHADER
BLI_STATIC_ASSERT(sizeof(DrawMeshlet) == 16, "DrawMeshlet must be exactly 16 bytes")
#endif

/**
 * Quantization of a meshlet's object-space bounds: six endpoints (min xyz, max xyz), each
 * stored with DRW_MESHLET_BOUNDS_BITS bits, packed in one uint (axis x = bits 0-9, y = 10-19,
 * z = 20-29). Bump the bit count for a finer box; the six endpoints must fit in 32 bits, so
 * 5 bits is the maximum.
 */
static constexpr uint DRW_MESHLET_BOUNDS_BITS = 5u;
static constexpr uint DRW_MESHLET_BOUNDS_MASK = (1u << DRW_MESHLET_BOUNDS_BITS) - 1u;
/* Full-span placeholder packed bounds: a meshlet covering the object's whole bounds
 * (min = 0, max = mask on every axis); decodes against the resource's own bounds. */
static constexpr uint DRW_MESHLET_BOUNDS_FULL =
    (DRW_MESHLET_BOUNDS_MASK << DRW_MESHLET_BOUNDS_BITS) |
    ((DRW_MESHLET_BOUNDS_MASK << DRW_MESHLET_BOUNDS_BITS) << (DRW_MESHLET_BOUNDS_BITS * 2u)) |
    ((DRW_MESHLET_BOUNDS_MASK << DRW_MESHLET_BOUNDS_BITS) << (DRW_MESHLET_BOUNDS_BITS * 4u));

/**
 * Pack one meshlet's object-space AABB into #DrawMeshlet::packed_bounds, quantized against the
 * object's own AABB. Each axis stores its min (rounded down) and max (rounded up) endpoints
 * back to back. Both endpoints round outward so the decoded box always contains the meshlet.
 * A zero-range axis stores the full [0, mask] span.
 */
inline uint drw_meshlet_bounds_pack(float3 meshlet_min,
                                    float3 meshlet_max,
                                    float3 object_min,
                                    float3 object_max)
{
  const float mask = float(DRW_MESHLET_BOUNDS_MASK);
  const uint bits = DRW_MESHLET_BOUNDS_BITS;
  uint result = 0;
  uint min_q;
  uint max_q;
  float range;

  range = object_max.x - object_min.x;
  if (range <= 0.0f) {
    min_q = 0;
    max_q = DRW_MESHLET_BOUNDS_MASK;
  }
  else {
    min_q = uint(clamp(floor((meshlet_min.x - object_min.x) / range * mask), 0.0f, mask));
    max_q = uint(clamp(ceil((meshlet_max.x - object_min.x) / range * mask), 0.0f, mask));
  }
  result |= min_q | (max_q << bits);

  range = object_max.y - object_min.y;
  if (range <= 0.0f) {
    min_q = 0;
    max_q = DRW_MESHLET_BOUNDS_MASK;
  }
  else {
    min_q = uint(clamp(floor((meshlet_min.y - object_min.y) / range * mask), 0.0f, mask));
    max_q = uint(clamp(ceil((meshlet_max.y - object_min.y) / range * mask), 0.0f, mask));
  }
  result |= (min_q | (max_q << bits)) << (bits * 2u);

  range = object_max.z - object_min.z;
  if (range <= 0.0f) {
    min_q = 0;
    max_q = DRW_MESHLET_BOUNDS_MASK;
  }
  else {
    min_q = uint(clamp(floor((meshlet_min.z - object_min.z) / range * mask), 0.0f, mask));
    max_q = uint(clamp(ceil((meshlet_max.z - object_min.z) / range * mask), 0.0f, mask));
  }
  result |= (min_q | (max_q << bits)) << (bits * 4u);

  return result;
}

/**
 * Unpack #DrawMeshlet::packed_bounds into the meshlet's object-space AABB min and max corners.
 */
inline void drw_meshlet_bounds_unpack(
    uint packed_bounds, float3 object_min, float3 object_max, float3 &out_min, float3 &out_max)
{
  const uint bits = DRW_MESHLET_BOUNDS_BITS;
  const float mask = float(DRW_MESHLET_BOUNDS_MASK);
  out_min = float3(object_min.x + float(packed_bounds & DRW_MESHLET_BOUNDS_MASK) *
                                      ((object_max.x - object_min.x) / mask),
                   object_min.y + float((packed_bounds >> (bits * 2u)) & DRW_MESHLET_BOUNDS_MASK) *
                                      ((object_max.y - object_min.y) / mask),
                   object_min.z + float((packed_bounds >> (bits * 4u)) & DRW_MESHLET_BOUNDS_MASK) *
                                      ((object_max.z - object_min.z) / mask));
  out_max = float3(object_min.x + float((packed_bounds >> bits) & DRW_MESHLET_BOUNDS_MASK) *
                                      ((object_max.x - object_min.x) / mask),
                   object_min.y + float((packed_bounds >> (bits * 3u)) & DRW_MESHLET_BOUNDS_MASK) *
                                      ((object_max.y - object_min.y) / mask),
                   object_min.z + float((packed_bounds >> (bits * 5u)) & DRW_MESHLET_BOUNDS_MASK) *
                                      ((object_max.z - object_min.z) / mask));
}

/**
 * Index into the manager's meshlet array. Dense: one entry per distinct meshlet, shared by every
 * instance that draws it.
 */
#ifndef GPU_SHADER
using MeshletID = uint;
#endif

/**
 * One entry per (resource, meshlet) pair; the unit of per-meshlet visibility. The visibility
 * pass culls each instance against its own resource's bounds, and the command generation reads
 * the instance's bit to gate its draw. The #packed_bounds quantization box decodes against
 * ObjectBounds[resource_id].
 */
struct [[host_shared]] MeshletInstance {
  /** First #MeshletID of this instance's meshlet in the dense meshlet array. */
  uint meshlet_id;
  /** Resource this instance (meshlet) belongs to; recovers its bounds + matrix. */
  uint resource_id;
};

#ifndef GPU_SHADER
BLI_STATIC_ASSERT(sizeof(MeshletInstance) == 8, "MeshletInstance must be exactly 8 bytes")
#endif
/* -------------------------------------------------------------------- */
/** \name Data quantization and packing
 * \{ */

/* Struct to scale a value from [0, 1] to a range [M, N]. Can be used for
 * quantized packing if the value's boundaries are known. */
struct [[host_shared]] ScalingRange {
  packed_float3 range_add;
  float _pad0;
  packed_float3 range_mul;
  float _pad1;

  /** Scale from a value in [0, 1] to a value in the scaling range. */
  float3 scale_from_unit(float3 value) const
  {
    return value * range_mul + range_add;
  }

#if !defined(GPU_SHADER)
  /** Scale from a value in the scaling range to a value in[0, 1]. */
  float3 scale_to_unit(float3 value) const
  {
    float3 reciprocal_denom;
    for (int i = 0; i < 3; ++i) {
      reciprocal_denom[i] = range_mul[i] == 0.0f ? 1.0f : (1.0f / range_mul[i]);
    }
    return math::clamp((value - range_add) * reciprocal_denom, float3(0.0f), float3(1.0f));
  }
#endif
};

/** \} */

/* -------------------------------------------------------------------- */
/** \name Object attributes
 * \{ */

struct [[host_shared]] GSplatInfos {
  /* Data ranges for unpacking. */
  struct ScalingRange splat_mean_range;
  struct ScalingRange splat_scale_range;
  struct ScalingRange radiance_base_range;
  struct ScalingRange radiance_sh_range;
};

struct [[host_shared]] VolumeInfos {
  /** Object to grid-space. */
  float4x4 grids_xform[16 /*DRW_GRID_PER_VOLUME_MAX*/];
  /** \note float4 for alignment. Only float3 needed. */
  float4 color_mul;
  float density_scale;
  float temperature_mul;
  float temperature_bias;
  float _pad;
};

struct [[host_shared]] CurvesInfos {
  /* Attribute domain. One bit per attribute. */
  uint is_point_attribute;
  /* Number of vertex in a segment (including restart vertex for cylinder). */
  uint vertex_per_segment;
  /* Edge count for the visible half cylinder. Equal to face count + 1. */
  uint half_cylinder_face_count;
  uint _pad0;
};

#pragma pack(push, 4)
struct [[host_shared]] ObjectAttribute {
  /* Workaround the padding cost from alignment requirements.
   * (see GL spec : 7.6.2.2 Standard Uniform Block Layout) */
  float data_x;
  float data_y;
  float data_z;
  float data_w;
  uint hash_code;

#ifndef GPU_SHADER
  /**
   * Go through all possible source of the given object uniform attribute.
   * Returns true if the attribute was correctly filled.
   *
   * \param instance_index: The index of synced the instance within the ObjectRef::duplis_,
   *                        or just 0 if the ObjectRef doesn't contain any instances.
   */
  bool sync(const draw::ObjectRef &ref, const GPUUniformAttr &attr, int instance_index);
  bool sync(const draw::ObjectRef &ref, const char *name, bool use_dupli, int instance_index);
#endif
};
#pragma pack(pop)
/**
 * \note we only align to 4 bytes and fetch data manually so make sure
 * C++ compiler gives us the same size.
 */
#ifndef GPU_SHADER
BLI_STATIC_ASSERT_ALIGN(ObjectAttribute, 20)
#endif

struct [[host_shared]] LayerAttribute {
  float4 data;
  uint hash_code;
  uint buffer_length; /* Only in the first record. */
  uint _pad1;
  uint _pad2;

#ifndef GPU_SHADER
  bool sync(const Scene *scene, const ViewLayer *layer, const GPULayerAttr &attr);
#endif
};

/** \} */

#if !defined(GPU_SHADER)
}  // namespace blender
#endif
