/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_stage_eval.hh"

#include <algorithm>
#include <vector>

#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdSkel/animation.h>
#include <pxr/usd/usdSkel/bindingAPI.h>
#include <pxr/usd/usdSkel/blendShape.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/usd/usdSkel/skeleton.h>

namespace blender::io::usd {

static void collect_attribute_samples(const pxr::UsdAttribute &attr, Vector<double> &r_samples)
{
  if (!attr) {
    return;
  }
  std::vector<double> times;
  if (attr.GetTimeSamples(&times)) {
    r_samples.extend(times.data(), int64_t(times.size()));
  }
}

/** Whether the attributes of \a prim drive skeletal animation: skeleton data and meshes bound to
 * a skeleton. */
static bool is_skel_animation_prim(const pxr::UsdPrim &prim)
{
  if (prim.IsA<pxr::UsdSkelSkeleton>() || prim.IsA<pxr::UsdSkelAnimation>() ||
      prim.IsA<pxr::UsdSkelBlendShape>() || prim.IsA<pxr::UsdSkelRoot>())
  {
    return true;
  }
  return prim.IsA<pxr::UsdGeomMesh>() && !prim.IsInstanceProxy() &&
         bool(pxr::UsdSkelBindingAPI(prim).GetInheritedSkeleton());
}

static void collect_prim_samples(const pxr::UsdPrim &prim, Vector<double> &r_samples)
{
  if (is_skel_animation_prim(prim)) {
    for (const pxr::UsdAttribute &attr : prim.GetAttributes()) {
      collect_attribute_samples(attr, r_samples);
    }
  }
  if (prim.IsA<pxr::UsdGeomPointBased>()) {
    const pxr::UsdGeomPointBased point_based(prim);
    collect_attribute_samples(point_based.GetPointsAttr(), r_samples);
    collect_attribute_samples(point_based.GetVelocitiesAttr(), r_samples);
    collect_attribute_samples(point_based.GetAccelerationsAttr(), r_samples);
    collect_attribute_samples(point_based.GetNormalsAttr(), r_samples);
  }
  if (prim.IsA<pxr::UsdGeomMesh>()) {
    const pxr::UsdGeomMesh mesh(prim);
    collect_attribute_samples(mesh.GetFaceVertexCountsAttr(), r_samples);
    collect_attribute_samples(mesh.GetFaceVertexIndicesAttr(), r_samples);
  }
  if (prim.IsA<pxr::UsdGeomPointInstancer>()) {
    const pxr::UsdGeomPointInstancer instancer(prim);
    collect_attribute_samples(instancer.GetPositionsAttr(), r_samples);
    collect_attribute_samples(instancer.GetOrientationsAttr(), r_samples);
    collect_attribute_samples(instancer.GetScalesAttr(), r_samples);
    collect_attribute_samples(instancer.GetProtoIndicesAttr(), r_samples);
    collect_attribute_samples(instancer.GetIdsAttr(), r_samples);
    collect_attribute_samples(instancer.GetInvisibleIdsAttr(), r_samples);
  }
  const pxr::UsdGeomXformable xformable(prim);
  if (xformable) {
    bool reset_xform_stack = false;
    for (const pxr::UsdGeomXformOp &op : xformable.GetOrderedXformOps(&reset_xform_stack)) {
      collect_attribute_samples(op.GetAttr(), r_samples);
    }
  }
}

Vector<double> gather_authored_time_samples(const pxr::UsdPrim &root)
{
  Vector<double> samples;
  if (!root) {
    return samples;
  }
  for (const pxr::UsdPrim &prim : pxr::UsdPrimRange(root)) {
    collect_prim_samples(prim, samples);
  }
  std::sort(samples.begin(), samples.end());
  samples.resize(std::unique(samples.begin(), samples.end()) - samples.begin());
  return samples;
}

/**
 * Snap \a target to the authored sample at or before it when \a prefer_before is set, else at or
 * after it, clamped to the range of \a samples (sorted, not empty).
 */
static double snap_to_authored_sample(const Span<double> samples,
                                      const double target,
                                      const bool prefer_before)
{
  if (target <= samples.first()) {
    return samples.first();
  }
  if (target >= samples.last()) {
    return samples.last();
  }
  const double *after = std::lower_bound(samples.begin(), samples.end(), target);
  if (*after == target || !prefer_before) {
    return *after;
  }
  return *(after - 1);
}

MotionTimeNeighborhood resolve_time_neighborhood(const Span<double> authored_samples,
                                                 const pxr::UsdTimeCode current,
                                                 const MotionShutter &shutter)
{
  MotionTimeNeighborhood result;
  result.previous = current;
  result.current = current;
  result.next = current;

  if (shutter.is_still() || current.IsDefault()) {
    return result;
  }

  const double current_value = current.GetValue();
  double previous_value = current_value + shutter.open;
  double next_value = current_value + shutter.close;
  if (!authored_samples.is_empty()) {
    previous_value = snap_to_authored_sample(authored_samples, previous_value, true);
    next_value = snap_to_authored_sample(authored_samples, next_value, false);
  }
  previous_value = std::min(previous_value, current_value);
  next_value = std::max(next_value, current_value);

  result.previous = pxr::UsdTimeCode(previous_value);
  result.next = pxr::UsdTimeCode(next_value);
  result.count = 1 + int(previous_value != current_value) + int(next_value != current_value);
  return result;
}

struct MeshMotionSample {
  pxr::VtVec3fArray points;
  pxr::VtIntArray face_vertex_counts;
  pxr::VtIntArray face_vertex_indices;
};

static bool read_mesh_motion_sample(const pxr::UsdGeomMesh &mesh,
                                    const pxr::UsdTimeCode time,
                                    MeshMotionSample &r_sample)
{
  r_sample = {};
  return mesh.GetPointsAttr().Get(&r_sample.points, time) && !r_sample.points.empty() &&
         mesh.GetFaceVertexCountsAttr().Get(&r_sample.face_vertex_counts, time) &&
         mesh.GetFaceVertexIndicesAttr().Get(&r_sample.face_vertex_indices, time);
}

static bool same_topology(const MeshMotionSample &a, const MeshMotionSample &b)
{
  return a.points.size() == b.points.size() && a.face_vertex_counts == b.face_vertex_counts &&
         a.face_vertex_indices == b.face_vertex_indices;
}

static void append_vec3f_array(const pxr::VtVec3fArray &values, Vector<float3> &r_values)
{
  r_values.reserve(int64_t(values.size()));
  for (const pxr::GfVec3f &value : values) {
    r_values.append(float3(value[0], value[1], value[2]));
  }
}

MeshMotion evaluate_mesh_motion(const pxr::UsdPrim &mesh_prim,
                                const MotionTimeNeighborhood &neighborhood)
{
  MeshMotion result;
  const pxr::UsdGeomMesh mesh(mesh_prim);
  if (!mesh) {
    return result;
  }

  MeshMotionSample current;
  if (!read_mesh_motion_sample(mesh, neighborhood.current, current)) {
    return result;
  }

  const pxr::UsdAttribute velocities_attr = mesh.GetVelocitiesAttr();
  if (velocities_attr.HasAuthoredValue()) {
    pxr::VtVec3fArray velocities;
    if (velocities_attr.Get(&velocities, neighborhood.current) &&
        velocities.size() == current.points.size())
    {
      append_vec3f_array(velocities, result.velocities);
      result.source = MeshMotionSource::Authored;
      result.missing = MeshMotionMissing::None;

      pxr::VtVec3fArray accelerations;
      if (mesh.GetAccelerationsAttr().HasAuthoredValue() &&
          mesh.GetAccelerationsAttr().Get(&accelerations, neighborhood.current) &&
          accelerations.size() == current.points.size())
      {
        append_vec3f_array(accelerations, result.accelerations);
      }
      return result;
    }
  }

  if (!neighborhood.has_previous() || !neighborhood.has_next()) {
    return result;
  }
  const double delta_time = neighborhood.next.GetValue() - neighborhood.previous.GetValue();
  MeshMotionSample previous;
  MeshMotionSample next;
  if (delta_time == 0.0 || !read_mesh_motion_sample(mesh, neighborhood.previous, previous) ||
      !read_mesh_motion_sample(mesh, neighborhood.next, next))
  {
    return result;
  }
  if (!same_topology(previous, current) || !same_topology(next, current)) {
    result.missing = MeshMotionMissing::TopologyDiffers;
    return result;
  }

  const float velocity_scale = float(1.0 / delta_time);
  result.velocities.reserve(int64_t(current.points.size()));
  for (const int i : IndexRange(int64_t(current.points.size()))) {
    const pxr::GfVec3f velocity = (next.points[i] - previous.points[i]) * velocity_scale;
    result.velocities.append(float3(velocity[0], velocity[1], velocity[2]));
  }
  result.source = MeshMotionSource::Derived;
  result.missing = MeshMotionMissing::None;
  return result;
}

TransformMotion evaluate_transform_motion(const pxr::UsdPrim &prim,
                                          const MotionTimeNeighborhood &neighborhood,
                                          const bool apply_unit_scale)
{
  TransformMotion result;
  result.previous = evaluate_world_matrix(prim, neighborhood.previous, apply_unit_scale);
  result.current = evaluate_world_matrix(prim, neighborhood.current, apply_unit_scale);
  result.next = evaluate_world_matrix(prim, neighborhood.next, apply_unit_scale);
  result.is_static = result.previous == result.current && result.next == result.current;
  return result;
}

static bool matrices_equal(const Span<float4x4> a, const Span<float4x4> b)
{
  return std::equal(a.begin(), a.end(), b.begin(), b.end());
}

PointInstancerMotion evaluate_point_instancer_motion(const pxr::UsdPrim &instancer_prim,
                                                     const MotionTimeNeighborhood &neighborhood,
                                                     const bool apply_unit_scale)
{
  PointInstancerMotion result;
  PointInstancerEvaluation previous = evaluate_point_instancer(
      instancer_prim, neighborhood.previous, apply_unit_scale);
  PointInstancerEvaluation current = evaluate_point_instancer(
      instancer_prim, neighborhood.current, apply_unit_scale);
  PointInstancerEvaluation next = evaluate_point_instancer(
      instancer_prim, neighborhood.next, apply_unit_scale);

  result.prototype_paths = std::move(current.prototype_paths);
  for (const int prototype : current.instance_matrices.index_range()) {
    Vector<float4x4> &current_matrices = current.instance_matrices[prototype];
    const bool counts_match = previous.instance_matrices.size() > prototype &&
                              next.instance_matrices.size() > prototype &&
                              previous.instance_matrices[prototype].size() ==
                                  current_matrices.size() &&
                              next.instance_matrices[prototype].size() == current_matrices.size();
    if (counts_match) {
      result.is_static &= matrices_equal(previous.instance_matrices[prototype],
                                         current_matrices) &&
                          matrices_equal(next.instance_matrices[prototype], current_matrices);
      result.previous_matrices.append(std::move(previous.instance_matrices[prototype]));
      result.next_matrices.append(std::move(next.instance_matrices[prototype]));
    }
    else {
      result.previous_matrices.append(current_matrices);
      result.next_matrices.append(current_matrices);
    }
    result.current_matrices.append(std::move(current_matrices));
  }
  return result;
}

}  // namespace blender::io::usd
