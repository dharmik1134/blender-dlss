/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "usd_stage_eval.hh"

#include "BLI_set.hh"

#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usdGeom/xformCache.h>
#include <pxr/usd/usdSkel/animation.h>
#include <pxr/usd/usdSkel/binding.h>
#include <pxr/usd/usdSkel/bindingAPI.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/usd/usdSkel/topology.h>
#include <pxr/usd/usdSkel/utils.h>

namespace blender::io::usd {

static void collect_skel_roots(const pxr::UsdPrim &root, Vector<pxr::UsdSkelRoot> &r_roots)
{
  Set<std::string> seen;
  auto add = [&](const pxr::UsdSkelRoot &skel_root) {
    if (skel_root && seen.add(skel_root.GetPath().GetString())) {
      r_roots.append(skel_root);
    }
  };

  add(pxr::UsdSkelRoot::Find(root));
  for (const pxr::UsdPrim &prim : pxr::UsdPrimRange(root)) {
    if (prim.IsA<pxr::UsdSkelRoot>()) {
      add(pxr::UsdSkelRoot(prim));
    }
  }
}

/** The only SkelAnimation below \a search_root whose joints cover \a skel_query's joints. */
static pxr::UsdSkelAnimQuery find_unbound_animation(const pxr::UsdPrim &search_root,
                                                    const pxr::UsdSkelSkeletonQuery &skel_query,
                                                    const pxr::UsdSkelCache &skel_cache,
                                                    pxr::UsdSkelAnimMapper &r_mapper)
{
  const pxr::VtTokenArray skeleton_joints = skel_query.GetJointOrder();
  if (skeleton_joints.empty()) {
    return pxr::UsdSkelAnimQuery();
  }

  pxr::UsdSkelAnimQuery found_query;
  pxr::UsdSkelAnimMapper found_mapper;
  int found_count = 0;
  for (const pxr::UsdPrim &prim : pxr::UsdPrimRange(search_root)) {
    if (!prim.IsA<pxr::UsdSkelAnimation>()) {
      continue;
    }
    const pxr::UsdSkelAnimQuery anim_query = skel_cache.GetAnimQuery(pxr::UsdSkelAnimation(prim));
    if (!anim_query) {
      continue;
    }
    pxr::UsdSkelAnimMapper mapper(anim_query.GetJointOrder(), skeleton_joints);
    if (mapper.IsNull() || mapper.IsSparse()) {
      continue;
    }
    found_query = anim_query;
    found_mapper = mapper;
    found_count++;
  }

  if (found_count != 1) {
    return pxr::UsdSkelAnimQuery();
  }
  r_mapper = found_mapper;
  return found_query;
}

void build_skel_eval_context(const pxr::UsdPrim &root, SkelEvalContext &r_context)
{
  r_context.bindings.clear();
  r_context.binding_index_by_path.clear();
  if (!root) {
    return;
  }

  Vector<pxr::UsdSkelRoot> skel_roots;
  collect_skel_roots(root, skel_roots);

  for (const pxr::UsdSkelRoot &skel_root : skel_roots) {
    if (!r_context.skel_cache.Populate(skel_root, pxr::UsdPrimDefaultPredicate)) {
      continue;
    }
    std::vector<pxr::UsdSkelBinding> skel_bindings;
    if (!r_context.skel_cache.ComputeSkelBindings(
            skel_root, &skel_bindings, pxr::UsdPrimDefaultPredicate))
    {
      continue;
    }

    for (const pxr::UsdSkelBinding &skel_binding : skel_bindings) {
      const pxr::UsdSkelSkeletonQuery skel_query = r_context.skel_cache.GetSkelQuery(
          skel_binding.GetSkeleton());
      if (!skel_query.GetPrim()) {
        continue;
      }

      pxr::UsdSkelAnimQuery fallback_query;
      pxr::UsdSkelAnimMapper fallback_mapper;
      if (!skel_query.GetAnimQuery()) {
        fallback_query = find_unbound_animation(
            skel_root.GetPrim(), skel_query, r_context.skel_cache, fallback_mapper);
      }

      for (const pxr::UsdSkelSkinningQuery &skinning_query : skel_binding.GetSkinningTargets()) {
        if (!skinning_query ||
            !(skinning_query.HasJointInfluences() || skinning_query.HasBlendShapes()))
        {
          continue;
        }
        SkelMeshBinding binding;
        binding.skel_query = skel_query;
        binding.skinning_query = skinning_query;
        binding.fallback_anim_query = fallback_query;
        binding.fallback_anim_mapper = fallback_mapper;
        if (skinning_query.HasBlendShapes()) {
          binding.blend_shape_query = pxr::UsdSkelBlendShapeQuery(
              pxr::UsdSkelBindingAPI(skinning_query.GetPrim()));
          if (binding.blend_shape_query) {
            binding.blend_shape_point_indices =
                binding.blend_shape_query.ComputeBlendShapePointIndices();
            binding.sub_shape_point_offsets =
                binding.blend_shape_query.ComputeSubShapePointOffsets();
          }
        }
        r_context.bindings.append(binding);
        r_context.binding_index_by_path.add_overwrite(
            skinning_query.GetPrim().GetPath().GetString(), int(r_context.bindings.size()) - 1);
      }
    }
  }
}

bool is_skinned_mesh(const SkelEvalContext &context, const pxr::UsdPrim &mesh_prim)
{
  if (!mesh_prim) {
    return false;
  }
  const int *index = context.binding_index_by_path.lookup_ptr(mesh_prim.GetPath().GetString());
  return index != nullptr && context.bindings[*index].skinning_query.HasJointInfluences();
}

/** Skinning transforms from a SkelAnimation that is not the skeleton's bound animation source. */
static bool compute_fallback_skinning_transforms(const SkelMeshBinding &binding,
                                                 const pxr::UsdTimeCode time,
                                                 pxr::VtMatrix4dArray &r_transforms)
{
  const pxr::UsdSkelTopology &topology = binding.skel_query.GetTopology();
  const size_t joints_num = topology.GetNumJoints();

  pxr::VtMatrix4dArray anim_local;
  pxr::VtMatrix4dArray joint_local;
  if (!binding.fallback_anim_query.ComputeJointLocalTransforms(&anim_local, time) ||
      !binding.fallback_anim_mapper.RemapTransforms(anim_local, &joint_local) ||
      joint_local.size() != joints_num)
  {
    return false;
  }

  pxr::VtMatrix4dArray joint_skel(joints_num);
  if (!pxr::UsdSkelConcatJointTransforms(
          topology, pxr::TfMakeConstSpan(joint_local), pxr::TfMakeSpan(joint_skel)))
  {
    return false;
  }

  pxr::VtMatrix4dArray bind_transforms;
  if (!binding.skel_query.GetJointWorldBindTransforms(&bind_transforms) ||
      bind_transforms.size() != joints_num)
  {
    return false;
  }

  r_transforms.resize(joints_num);
  for (const size_t i : IndexRange(joints_num)) {
    r_transforms[i] = bind_transforms[i].GetInverse() * joint_skel[i];
  }
  return true;
}

bool evaluate_skinned_points(const SkelEvalContext &context,
                             const pxr::UsdPrim &mesh_prim,
                             const pxr::UsdTimeCode time,
                             const Span<float3> rest_points,
                             Vector<float3> &r_points)
{
  if (!mesh_prim || rest_points.is_empty()) {
    return false;
  }
  const int *index = context.binding_index_by_path.lookup_ptr(mesh_prim.GetPath().GetString());
  if (index == nullptr) {
    return false;
  }
  const SkelMeshBinding &binding = context.bindings[*index];
  if (!binding.skinning_query.HasJointInfluences() ||
      binding.skel_query.GetTopology().GetNumJoints() == 0)
  {
    return false;
  }

  pxr::VtMatrix4dArray skinning_transforms;
  if (binding.skel_query.GetAnimQuery()) {
    if (!binding.skel_query.ComputeSkinningTransforms(&skinning_transforms, time)) {
      return false;
    }
  }
  else if (!(binding.fallback_anim_query &&
             compute_fallback_skinning_transforms(binding, time, skinning_transforms)) &&
           !binding.skel_query.ComputeSkinningTransforms(&skinning_transforms, time))
  {
    return false;
  }

  pxr::VtVec3fArray points(rest_points.size());
  for (const int64_t i : rest_points.index_range()) {
    points[i] = pxr::GfVec3f(rest_points[i].x, rest_points[i].y, rest_points[i].z);
  }
  if (!binding.skinning_query.ComputeSkinnedPoints(skinning_transforms, &points, time)) {
    return false;
  }

  /* The skinned points are in skeleton space; bring them to the mesh's local space. */
  pxr::UsdGeomXformCache xform_cache(time);
  const pxr::GfMatrix4d skel_to_mesh =
      xform_cache.GetLocalToWorldTransform(binding.skel_query.GetPrim()) *
      xform_cache.GetLocalToWorldTransform(mesh_prim).GetInverse();

  r_points.resize(points.size());
  for (const int64_t i : r_points.index_range()) {
    const pxr::GfVec3d p = skel_to_mesh.Transform(pxr::GfVec3d(points[i]));
    r_points[i] = float3(float(p[0]), float(p[1]), float(p[2]));
  }
  return true;
}

static const SkelMeshBinding *find_blend_shape_binding(const SkelEvalContext &context,
                                                       const pxr::UsdPrim &mesh_prim)
{
  if (!mesh_prim) {
    return nullptr;
  }
  const int *index = context.binding_index_by_path.lookup_ptr(mesh_prim.GetPath().GetString());
  if (index == nullptr) {
    return nullptr;
  }
  const SkelMeshBinding &binding = context.bindings[*index];
  return binding.skinning_query.HasBlendShapes() ? &binding : nullptr;
}

bool has_blend_shapes(const SkelEvalContext &context, const pxr::UsdPrim &mesh_prim)
{
  return find_blend_shape_binding(context, mesh_prim) != nullptr;
}

static pxr::VtVec3fArray to_vt_points(const Span<float3> points)
{
  pxr::VtVec3fArray result(points.size());
  for (const int64_t i : points.index_range()) {
    result[i] = pxr::GfVec3f(points[i].x, points[i].y, points[i].z);
  }
  return result;
}

/** Offset \a points in place by the blend shapes of \a binding. */
static bool apply_blend_shapes(const SkelMeshBinding &binding,
                               const pxr::UsdTimeCode time,
                               pxr::VtVec3fArray &points)
{
  if (!binding.blend_shape_query) {
    return false;
  }
  const pxr::UsdSkelAnimQuery &anim_query = binding.skel_query.GetAnimQuery() ?
                                                binding.skel_query.GetAnimQuery() :
                                                binding.fallback_anim_query;
  pxr::VtFloatArray weights;
  if (!anim_query || !anim_query.ComputeBlendShapeWeights(&weights, time) || weights.empty()) {
    /* No animated weights: all weights are zero. */
    return true;
  }
  if (const pxr::UsdSkelAnimMapperRefPtr &mapper = binding.skinning_query.GetBlendShapeMapper()) {
    pxr::VtFloatArray mapped_weights;
    if (!mapper->Remap(weights, &mapped_weights)) {
      return false;
    }
    weights = mapped_weights;
  }

  pxr::VtFloatArray sub_shape_weights;
  pxr::VtUIntArray blend_shape_indices;
  pxr::VtUIntArray sub_shape_indices;
  if (!binding.blend_shape_query.ComputeSubShapeWeights(pxr::TfMakeConstSpan(weights),
                                                        &sub_shape_weights,
                                                        &blend_shape_indices,
                                                        &sub_shape_indices))
  {
    return false;
  }
  if (sub_shape_weights.empty()) {
    return true;
  }
  return binding.blend_shape_query.ComputeDeformedPoints(pxr::TfMakeConstSpan(sub_shape_weights),
                                                         pxr::TfMakeConstSpan(blend_shape_indices),
                                                         pxr::TfMakeConstSpan(sub_shape_indices),
                                                         binding.blend_shape_point_indices,
                                                         binding.sub_shape_point_offsets,
                                                         pxr::TfMakeSpan(points));
}

static void from_vt_points(const pxr::VtVec3fArray &points, Vector<float3> &r_points)
{
  r_points.resize(points.size());
  for (const int64_t i : r_points.index_range()) {
    r_points[i] = float3(points[i][0], points[i][1], points[i][2]);
  }
}

bool evaluate_blend_shape_points(const SkelEvalContext &context,
                                 const pxr::UsdPrim &mesh_prim,
                                 const pxr::UsdTimeCode time,
                                 const Span<float3> rest_points,
                                 Vector<float3> &r_points)
{
  const SkelMeshBinding *binding = find_blend_shape_binding(context, mesh_prim);
  if (binding == nullptr || rest_points.is_empty()) {
    return false;
  }
  pxr::VtVec3fArray points = to_vt_points(rest_points);
  if (!apply_blend_shapes(*binding, time, points)) {
    return false;
  }
  from_vt_points(points, r_points);
  return true;
}

bool evaluate_deformed_points(const SkelEvalContext &context,
                              const pxr::UsdPrim &mesh_prim,
                              const pxr::UsdTimeCode time,
                              const Span<float3> rest_points,
                              Vector<float3> &r_points)
{
  const bool shaped = has_blend_shapes(context, mesh_prim);
  const bool skinned = is_skinned_mesh(context, mesh_prim);
  if (!shaped && !skinned) {
    return false;
  }
  if (!shaped) {
    return evaluate_skinned_points(context, mesh_prim, time, rest_points, r_points);
  }

  Vector<float3> shaped_points;
  if (!evaluate_blend_shape_points(context, mesh_prim, time, rest_points, shaped_points)) {
    return false;
  }
  if (!skinned) {
    r_points = std::move(shaped_points);
    return true;
  }
  return evaluate_skinned_points(context, mesh_prim, time, shaped_points, r_points);
}

}  // namespace blender::io::usd
