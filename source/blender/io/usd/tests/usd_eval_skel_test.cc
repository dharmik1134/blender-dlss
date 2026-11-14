/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"

#include "usd_stage_eval.hh"

#include "BLI_math_matrix.hh"
#include "BLI_math_vector.hh"

#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdSkel/animation.h>
#include <pxr/usd/usdSkel/bindingAPI.h>
#include <pxr/usd/usdSkel/blendShape.h>
#include <pxr/usd/usdSkel/root.h>
#include <pxr/usd/usdSkel/skeleton.h>

namespace blender::io::usd {

namespace {

const std::vector<pxr::GfVec3f> tri_points = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};

struct SkelFixture {
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();

  /** Add a SkelRoot with one skeleton of a single joint "j" and a triangle skinned to it. */
  void add_rig(const char *root_path,
               const bool bind_animation,
               const pxr::GfVec3f &move,
               const bool joint_influences = true)
  {
    const pxr::SdfPath root(root_path);
    pxr::UsdSkelRoot::Define(stage, root);

    pxr::UsdSkelSkeleton skel = pxr::UsdSkelSkeleton::Define(
        stage, root.AppendChild(pxr::TfToken("Skel")));
    skel.GetJointsAttr().Set(pxr::VtTokenArray({pxr::TfToken("j")}));
    skel.GetBindTransformsAttr().Set(pxr::VtMatrix4dArray({pxr::GfMatrix4d(1.0)}));
    skel.GetRestTransformsAttr().Set(pxr::VtMatrix4dArray({pxr::GfMatrix4d(1.0)}));

    pxr::UsdSkelAnimation anim = pxr::UsdSkelAnimation::Define(
        stage, root.AppendChild(pxr::TfToken("Anim")));
    anim.GetJointsAttr().Set(pxr::VtTokenArray({pxr::TfToken("j")}));
    anim.GetRotationsAttr().Set(pxr::VtQuatfArray({pxr::GfQuatf(1.0f)}));
    anim.GetScalesAttr().Set(pxr::VtVec3hArray({pxr::GfVec3h(1.0f)}));
    anim.GetTranslationsAttr().Set(pxr::VtVec3fArray({pxr::GfVec3f(0.0f)}), pxr::UsdTimeCode(0.0));
    anim.GetTranslationsAttr().Set(pxr::VtVec3fArray({move}), pxr::UsdTimeCode(10.0));

    if (bind_animation) {
      pxr::UsdSkelBindingAPI::Apply(skel.GetPrim())
          .CreateAnimationSourceRel()
          .SetTargets({anim.GetPath()});
    }

    pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage,
                                                     root.AppendChild(pxr::TfToken("Mesh")));
    mesh.GetPointsAttr().Set(pxr::VtVec3fArray(tri_points.begin(), tri_points.end()));
    mesh.GetFaceVertexCountsAttr().Set(pxr::VtIntArray({3}));
    mesh.GetFaceVertexIndicesAttr().Set(pxr::VtIntArray({0, 1, 2}));
    pxr::UsdSkelBindingAPI api = pxr::UsdSkelBindingAPI::Apply(mesh.GetPrim());
    api.CreateSkeletonRel().SetTargets({skel.GetPath()});
    if (joint_influences) {
      api.CreateJointIndicesPrimvar(false, 1).Set(pxr::VtIntArray({0, 0, 0}));
      api.CreateJointWeightsPrimvar(false, 1).Set(pxr::VtFloatArray({1.0f, 1.0f, 1.0f}));
    }
  }

  /** Give the rig's mesh a blend shape that moves point 0 by \a offset, weighted 0 at time 0
   * and \a weight_at_10 at time 10. */
  void add_blend_shape(const char *root_path, const pxr::GfVec3f &offset, const float weight_at_10)
  {
    const pxr::SdfPath root(root_path);
    pxr::UsdSkelBlendShape shape = pxr::UsdSkelBlendShape::Define(
        stage, root.AppendChild(pxr::TfToken("Shape")));
    shape.GetOffsetsAttr().Set(pxr::VtVec3fArray({offset}));
    shape.GetPointIndicesAttr().Set(pxr::VtIntArray({0}));

    pxr::UsdSkelBindingAPI api(stage->GetPrimAtPath(root.AppendChild(pxr::TfToken("Mesh"))));
    api.CreateBlendShapesAttr().Set(pxr::VtTokenArray({pxr::TfToken("Shape")}));
    api.CreateBlendShapeTargetsRel().SetTargets({shape.GetPath()});

    pxr::UsdSkelAnimation anim(stage->GetPrimAtPath(root.AppendChild(pxr::TfToken("Anim"))));
    anim.GetBlendShapesAttr().Set(pxr::VtTokenArray({pxr::TfToken("Shape")}));
    anim.GetBlendShapeWeightsAttr().Set(pxr::VtFloatArray({0.0f}), pxr::UsdTimeCode(0.0));
    anim.GetBlendShapeWeightsAttr().Set(pxr::VtFloatArray({weight_at_10}), pxr::UsdTimeCode(10.0));
  }

  bool deform(const SkelEvalContext &context,
              const char *mesh_path,
              const double time,
              Vector<float3> &r_points)
  {
    return evaluate_deformed_points(
        context, prim(mesh_path), pxr::UsdTimeCode(time), rest_points(), r_points);
  }

  pxr::UsdPrim prim(const char *path)
  {
    return stage->GetPrimAtPath(pxr::SdfPath(path));
  }

  Vector<float3> rest_points() const
  {
    Vector<float3> points;
    for (const pxr::GfVec3f &p : tri_points) {
      points.append(float3(p[0], p[1], p[2]));
    }
    return points;
  }

  bool skin(const SkelEvalContext &context,
            const char *mesh_path,
            const double time,
            Vector<float3> &r_points)
  {
    return evaluate_skinned_points(
        context, prim(mesh_path), pxr::UsdTimeCode(time), rest_points(), r_points);
  }
};

}  // namespace

TEST(usd_eval_skel, skinned_points_follow_joint_animation)
{
  SkelFixture f;
  f.add_rig("/Root", true, pxr::GfVec3f(0, 0, 5));
  SkelEvalContext context;
  build_skel_eval_context(f.stage->GetPseudoRoot(), context);

  Vector<float3> at0, at10;
  ASSERT_TRUE(f.skin(context, "/Root/Mesh", 0.0, at0));
  ASSERT_TRUE(f.skin(context, "/Root/Mesh", 10.0, at10));
  ASSERT_EQ(at10.size(), 3);
  EXPECT_EQ(at0[1], float3(1, 0, 0));
  EXPECT_EQ(at10[0], float3(0, 0, 5));
  EXPECT_EQ(at10[1], float3(1, 0, 5));
  EXPECT_EQ(at10[2], float3(0, 1, 5));
}

TEST(usd_eval_skel, skinned_points_are_in_mesh_local_space)
{
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  stage->SetMetadata(pxr::UsdGeomTokens->upAxis, pxr::UsdGeomTokens->z);
  pxr::UsdSkelRoot::Define(stage, pxr::SdfPath("/Root"));

  /* A two-joint chain: "a" at the origin and "a/b" one unit along X. The skeleton is moved by
   * (10, 0, 0) and turned 90 degrees about Z. */
  pxr::UsdSkelSkeleton skel = pxr::UsdSkelSkeleton::Define(stage, pxr::SdfPath("/Root/Skel"));
  skel.AddTranslateOp().Set(pxr::GfVec3d(10, 0, 0));
  skel.AddRotateZOp().Set(90.0f);
  const pxr::VtTokenArray joints = {pxr::TfToken("a"), pxr::TfToken("a/b")};
  const pxr::GfMatrix4d joint_b = pxr::GfMatrix4d(1.0).SetTranslate(pxr::GfVec3d(1, 0, 0));
  skel.GetJointsAttr().Set(joints);
  skel.GetBindTransformsAttr().Set(pxr::VtMatrix4dArray({pxr::GfMatrix4d(1.0), joint_b}));
  skel.GetRestTransformsAttr().Set(pxr::VtMatrix4dArray({pxr::GfMatrix4d(1.0), joint_b}));

  /* Joint "a" is raised by 3 along Z; joint "b" turns 90 degrees about Z between times 0 and 10.
   */
  pxr::UsdSkelAnimation anim = pxr::UsdSkelAnimation::Define(stage, pxr::SdfPath("/Root/Anim"));
  anim.GetJointsAttr().Set(joints);
  anim.GetTranslationsAttr().Set(pxr::VtVec3fArray({{0, 0, 3}, {1, 0, 0}}));
  anim.GetScalesAttr().Set(pxr::VtVec3hArray({pxr::GfVec3h(1.0f), pxr::GfVec3h(1.0f)}));
  anim.GetRotationsAttr().Set(pxr::VtQuatfArray({pxr::GfQuatf(1.0f), pxr::GfQuatf(1.0f)}),
                              pxr::UsdTimeCode(0.0));
  anim.GetRotationsAttr().Set(
      pxr::VtQuatfArray({pxr::GfQuatf(1.0f), pxr::GfQuatf(M_SQRT1_2, 0, 0, M_SQRT1_2)}),
      pxr::UsdTimeCode(10.0));
  pxr::UsdSkelBindingAPI::Apply(skel.GetPrim())
      .CreateAnimationSourceRel()
      .SetTargets({anim.GetPath()});

  /* The mesh has its own transform, which skinning ignores. All points follow joint "b". */
  pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(stage, pxr::SdfPath("/Root/Mesh"));
  mesh.AddTranslateOp().Set(pxr::GfVec3d(0, 5, 0));
  mesh.AddRotateXOp().Set(45.0f);
  const pxr::VtVec3fArray rest = {{2, 0, 0}, {1, 0, 0}, {1, 1, 0}};
  mesh.GetPointsAttr().Set(rest);
  mesh.GetFaceVertexCountsAttr().Set(pxr::VtIntArray({3}));
  mesh.GetFaceVertexIndicesAttr().Set(pxr::VtIntArray({0, 1, 2}));
  pxr::UsdSkelBindingAPI api = pxr::UsdSkelBindingAPI::Apply(mesh.GetPrim());
  api.CreateSkeletonRel().SetTargets({skel.GetPath()});
  api.CreateJointIndicesPrimvar(false, 1).Set(pxr::VtIntArray({1, 1, 1}));
  api.CreateJointWeightsPrimvar(false, 1).Set(pxr::VtFloatArray({1.0f, 1.0f, 1.0f}));

  SkelEvalContext context;
  build_skel_eval_context(stage->GetPseudoRoot(), context);
  const Vector<float3> rest_points = {float3(2, 0, 0), float3(1, 0, 0), float3(1, 1, 0)};

  /* Expected world positions: a point p bound to "b" lands at
   * skeleton_xform(chain(p - (1, 0, 0)) + (1, 0, 0) + (0, 0, 3)), with chain the rotation of
   * "b" and skeleton_xform (x, y, z) -> (10 - y, x, z). */
  const float3 expected_at_0[3] = {float3(10, 2, 3), float3(10, 1, 3), float3(9, 1, 3)};
  const float3 expected_at_10[3] = {float3(9, 1, 3), float3(10, 1, 3), float3(10, 0, 3)};

  for (const double time : {0.0, 10.0}) {
    Vector<float3> points;
    ASSERT_TRUE(evaluate_skinned_points(
        context, mesh.GetPrim(), pxr::UsdTimeCode(time), rest_points, points));
    ASSERT_EQ(points.size(), 3);
    const float4x4 mesh_world = evaluate_world_matrix(mesh.GetPrim(), time, false);
    const float3 *expected = time == 0.0 ? expected_at_0 : expected_at_10;
    for (const int i : IndexRange(3)) {
      EXPECT_V3_NEAR(math::transform_point(mesh_world, points[i]), expected[i], 1e-5f);
    }
  }
}

TEST(usd_eval_skel, multiple_skeletons_deform_their_own_meshes)
{
  SkelFixture f;
  f.add_rig("/A", true, pxr::GfVec3f(0, 0, 5));
  f.add_rig("/B", true, pxr::GfVec3f(7, 0, 0));
  SkelEvalContext context;
  build_skel_eval_context(f.stage->GetPseudoRoot(), context);

  Vector<float3> a, b;
  ASSERT_TRUE(f.skin(context, "/A/Mesh", 10.0, a));
  ASSERT_TRUE(f.skin(context, "/B/Mesh", 10.0, b));
  EXPECT_EQ(a[0], float3(0, 0, 5));
  EXPECT_EQ(b[0], float3(7, 0, 0));
}

TEST(usd_eval_skel, unbound_sibling_animation_is_used)
{
  SkelFixture f;
  f.add_rig("/Root", false, pxr::GfVec3f(0, 3, 0));
  SkelEvalContext context;
  build_skel_eval_context(f.prim("/Root"), context);

  Vector<float3> points;
  ASSERT_TRUE(f.skin(context, "/Root/Mesh", 10.0, points));
  EXPECT_EQ(points[0], float3(0, 3, 0));
  EXPECT_EQ(points[1], float3(1, 3, 0));
}

TEST(usd_eval_skel, unskinned_mesh_is_reported_as_not_skinned)
{
  SkelFixture f;
  f.add_rig("/Root", true, pxr::GfVec3f(0, 0, 5));
  pxr::UsdGeomMesh plain = pxr::UsdGeomMesh::Define(f.stage, pxr::SdfPath("/Plain"));
  plain.GetPointsAttr().Set(pxr::VtVec3fArray(tri_points.begin(), tri_points.end()));
  SkelEvalContext context;
  build_skel_eval_context(f.stage->GetPseudoRoot(), context);

  EXPECT_TRUE(is_skinned_mesh(context, f.prim("/Root/Mesh")));
  EXPECT_FALSE(is_skinned_mesh(context, f.prim("/Plain")));
  Vector<float3> points;
  points.append(float3(9, 9, 9));
  EXPECT_FALSE(f.skin(context, "/Plain", 0.0, points));
  EXPECT_EQ(points.size(), 1);
}

TEST(usd_eval_skel, context_reuse_gives_same_points_as_fresh_context)
{
  SkelFixture f;
  f.add_rig("/Root", true, pxr::GfVec3f(0, 0, 5));
  SkelEvalContext reused;
  build_skel_eval_context(f.stage->GetPseudoRoot(), reused);

  Vector<float3> first, second;
  ASSERT_TRUE(f.skin(reused, "/Root/Mesh", 3.0, first));
  ASSERT_TRUE(f.skin(reused, "/Root/Mesh", 8.0, second));

  SkelEvalContext fresh;
  build_skel_eval_context(f.stage->GetPseudoRoot(), fresh);
  Vector<float3> fresh_points;
  ASSERT_TRUE(f.skin(fresh, "/Root/Mesh", 3.0, fresh_points));
  EXPECT_EQ(first.as_span(), fresh_points.as_span());
  EXPECT_NE(first[0], second[0]);
}

TEST(usd_eval_skel, blend_shape_weights_offset_points)
{
  SkelFixture f;
  f.add_rig("/Root", true, pxr::GfVec3f(0));
  f.add_blend_shape("/Root", pxr::GfVec3f(0, 0, 2), 1.0f);
  SkelEvalContext context;
  build_skel_eval_context(f.stage->GetPseudoRoot(), context);

  EXPECT_TRUE(has_blend_shapes(context, f.prim("/Root/Mesh")));
  Vector<float3> half, full;
  ASSERT_TRUE(f.deform(context, "/Root/Mesh", 5.0, half));
  ASSERT_TRUE(f.deform(context, "/Root/Mesh", 10.0, full));
  EXPECT_EQ(half[0], float3(0, 0, 1));
  EXPECT_EQ(full[0], float3(0, 0, 2));
  EXPECT_EQ(full[1], float3(1, 0, 0));
}

TEST(usd_eval_skel, blend_shapes_apply_before_skinning)
{
  SkelFixture f;
  f.add_rig("/Root", true, pxr::GfVec3f(0));
  f.add_blend_shape("/Root", pxr::GfVec3f(0, 0, 1), 1.0f);
  pxr::UsdSkelAnimation anim(f.prim("/Root/Anim"));
  anim.GetScalesAttr().Set(pxr::VtVec3hArray({pxr::GfVec3h(2.0f)}));
  SkelEvalContext context;
  build_skel_eval_context(f.stage->GetPseudoRoot(), context);

  Vector<float3> points;
  ASSERT_TRUE(f.deform(context, "/Root/Mesh", 10.0, points));
  /* Scaling after offsetting gives 2, offsetting after scaling would give 1. */
  EXPECT_EQ(points[0], float3(0, 0, 2));
  EXPECT_EQ(points[1], float3(2, 0, 0));
}

TEST(usd_eval_skel, jointless_mesh_deforms_by_blend_shapes_only)
{
  SkelFixture f;
  f.add_rig("/Root", true, pxr::GfVec3f(0, 0, 5), false);
  f.add_blend_shape("/Root", pxr::GfVec3f(0, 0, 2), 1.0f);
  SkelEvalContext context;
  build_skel_eval_context(f.stage->GetPseudoRoot(), context);

  EXPECT_FALSE(is_skinned_mesh(context, f.prim("/Root/Mesh")));
  EXPECT_TRUE(has_blend_shapes(context, f.prim("/Root/Mesh")));
  Vector<float3> points;
  ASSERT_TRUE(f.deform(context, "/Root/Mesh", 10.0, points));
  EXPECT_EQ(points[0], float3(0, 0, 2));
  EXPECT_EQ(points[2], float3(0, 1, 0));
}

TEST(usd_eval_skel, zero_weights_leave_rest_points)
{
  SkelFixture f;
  f.add_rig("/Root", true, pxr::GfVec3f(0));
  f.add_blend_shape("/Root", pxr::GfVec3f(0, 0, 2), 1.0f);
  SkelEvalContext context;
  build_skel_eval_context(f.stage->GetPseudoRoot(), context);

  Vector<float3> points;
  ASSERT_TRUE(f.deform(context, "/Root/Mesh", 0.0, points));
  EXPECT_EQ(points.as_span(), f.rest_points().as_span());
}

}  // namespace blender::io::usd
