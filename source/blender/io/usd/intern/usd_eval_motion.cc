/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_stage_eval.hh"

#include <algorithm>

#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/pointBased.h>
#include <pxr/usd/usdGeom/pointInstancer.h>
#include <pxr/usd/usdGeom/xformable.h>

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

static void collect_prim_samples(const pxr::UsdPrim &prim, Vector<double> &r_samples)
{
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

}  // namespace blender::io::usd
