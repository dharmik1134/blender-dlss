/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "testing/testing.h"
#include "tests/blendfile_loading_base_test.h"

#include "usd_stage_eval.hh"

#include "BKE_lib_id.hh"
#include "BKE_main.hh"
#include "BKE_node.hh"
#include "BKE_node_legacy_types.hh"
#include "BKE_node_runtime.hh"

#include "BLI_listbase_iterator.hh"
#include "BLI_math_vector_types.hh"

#include "DNA_image_types.h"
#include "DNA_material_types.h"
#include "DNA_node_types.h"

#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/shader.h>

namespace blender::io::usd {

namespace {

class usd_preview_surface : public BlendfileLoadingBaseTest {};

struct PreviewFixture {
  pxr::UsdStageRefPtr stage = pxr::UsdStage::CreateInMemory();
  pxr::UsdShadeMaterial material = pxr::UsdShadeMaterial::Define(stage, pxr::SdfPath("/Mat"));
  pxr::UsdShadeShader surface = pxr::UsdShadeShader::Define(stage,
                                                            pxr::SdfPath("/Mat/PreviewSurface"));
  USDImportParams params = {};

  PreviewFixture()
  {
    surface.CreateIdAttr(pxr::VtValue(pxr::TfToken("UsdPreviewSurface")));
    material.CreateSurfaceOutput().ConnectToSource(surface.ConnectableAPI(),
                                                   pxr::TfToken("surface"));
    params.import_usd_preview = true;
  }

  void set_float(const char *name, const float value)
  {
    surface.CreateInput(pxr::TfToken(name), pxr::SdfValueTypeNames->Float).Set(value);
  }

  void set_color(const char *name, const pxr::GfVec3f &value)
  {
    surface.CreateInput(pxr::TfToken(name), pxr::SdfValueTypeNames->Color3f).Set(value);
  }

  /** Connect the \a input of the surface to a UsdUVTexture reading \a file. */
  pxr::UsdShadeShader connect_texture(const char *input,
                                      const char *shader_name,
                                      const std::string &file,
                                      const pxr::SdfValueTypeName &type,
                                      const char *output)
  {
    pxr::UsdShadeShader tex = pxr::UsdShadeShader::Define(
        stage, pxr::SdfPath(std::string("/Mat/") + shader_name));
    tex.CreateIdAttr(pxr::VtValue(pxr::TfToken("UsdUVTexture")));
    tex.CreateInput(pxr::TfToken("file"), pxr::SdfValueTypeNames->Asset)
        .Set(pxr::SdfAssetPath(file));
    tex.CreateOutput(pxr::TfToken(output),
                     type == pxr::SdfValueTypeNames->Float3 ? pxr::SdfValueTypeNames->Float3 :
                                                              pxr::SdfValueTypeNames->Float);
    surface.CreateInput(pxr::TfToken(input), type)
        .ConnectToSource(tex.ConnectableAPI(), pxr::TfToken(output));
    return tex;
  }
};

bNode *find_node(bNodeTree *ntree, const int type)
{
  for (bNode *node : ntree->all_nodes()) {
    if (node->type_legacy == type) {
      return node;
    }
  }
  return nullptr;
}

bNodeSocket *in_socket(bNode *node, const char *name)
{
  return bke::node_find_socket(*node, SOCK_IN, UString(name));
}

float float_value(bNode *node, const char *name)
{
  return in_socket(node, name)->default_value_typed<bNodeSocketValueFloat>()->value;
}

float3 color_value(bNode *node, const char *name)
{
  const float *v = in_socket(node, name)->default_value_typed<bNodeSocketValueRGBA>()->value;
  return float3(v[0], v[1], v[2]);
}

/** The node linked into the input \a name of \a node, or null. */
bNode *linked_from(bNodeTree *ntree, bNode *node, const char *name)
{
  const bNodeSocket *sock = in_socket(node, name);
  for (const bNodeLink &link : ntree->links) {
    if (link.tosock == sock) {
      return link.fromnode;
    }
  }
  return nullptr;
}

std::string test_texture(const char *name)
{
  return blender::tests::flags_test_asset_dir() + "/usd/textures/" + name;
}

}  // namespace

TEST_F(usd_preview_surface, scalar_inputs_reach_principled_node)
{
  PreviewFixture f;
  f.set_color("diffuseColor", pxr::GfVec3f(0.2f, 0.4f, 0.6f));
  f.set_color("specularColor", pxr::GfVec3f(0.1f, 0.3f, 0.5f));
  f.set_float("metallic", 0.3f);
  f.set_float("roughness", 0.7f);

  Material *mtl = build_preview_material_nomain(f.material, f.params);
  ASSERT_NE(mtl, nullptr);
  bNode *principled = find_node(mtl->nodetree, SH_NODE_BSDF_PRINCIPLED);
  ASSERT_NE(principled, nullptr);
  ASSERT_NE(find_node(mtl->nodetree, SH_NODE_OUTPUT_MATERIAL), nullptr);

  EXPECT_EQ(color_value(principled, "Base Color"), float3(0.2f, 0.4f, 0.6f));
  EXPECT_EQ(color_value(principled, "Specular Tint"), float3(0.1f, 0.3f, 0.5f));
  EXPECT_FLOAT_EQ(float_value(principled, "Metallic"), 0.3f);
  EXPECT_FLOAT_EQ(float_value(principled, "Roughness"), 0.7f);

  BKE_id_free(nullptr, mtl);
}

TEST_F(usd_preview_surface, expanded_inputs_emission_coat_ior_opacity_threshold)
{
  PreviewFixture f;
  f.set_color("emissiveColor", pxr::GfVec3f(0.9f, 0.8f, 0.7f));
  f.set_float("clearcoat", 0.6f);
  f.set_float("clearcoatRoughness", 0.25f);
  f.set_float("ior", 1.3f);
  f.set_float("opacity", 0.8f);
  f.set_float("opacityThreshold", 0.3f);

  Material *mtl = build_preview_material_nomain(f.material, f.params);
  ASSERT_NE(mtl, nullptr);
  bNode *principled = find_node(mtl->nodetree, SH_NODE_BSDF_PRINCIPLED);
  ASSERT_NE(principled, nullptr);

  EXPECT_EQ(color_value(principled, "Emission Color"), float3(0.9f, 0.8f, 0.7f));
  EXPECT_FLOAT_EQ(float_value(principled, "Emission Strength"), 1.0f);
  EXPECT_FLOAT_EQ(float_value(principled, "Coat Weight"), 0.6f);
  EXPECT_FLOAT_EQ(float_value(principled, "Coat Roughness"), 0.25f);
  EXPECT_FLOAT_EQ(float_value(principled, "IOR"), 1.3f);
  /* A non-zero threshold sends opacity to Alpha instead of Transmission Weight. */
  EXPECT_FLOAT_EQ(float_value(principled, "Alpha"), 0.8f);
  EXPECT_FLOAT_EQ(float_value(principled, "Transmission Weight"), 0.0f);

  BKE_id_free(nullptr, mtl);

  /* Without a threshold, opacity is inverted into Transmission Weight. */
  PreviewFixture g;
  g.set_float("opacity", 0.25f);
  mtl = build_preview_material_nomain(g.material, g.params);
  ASSERT_NE(mtl, nullptr);
  principled = find_node(mtl->nodetree, SH_NODE_BSDF_PRINCIPLED);
  ASSERT_NE(principled, nullptr);
  EXPECT_FLOAT_EQ(float_value(principled, "Transmission Weight"), 0.75f);
  EXPECT_FLOAT_EQ(float_value(principled, "Alpha"), 1.0f);
  BKE_id_free(nullptr, mtl);
}

TEST_F(usd_preview_surface, missing_inputs_use_principled_defaults)
{
  PreviewFixture f;
  Material *mtl = build_preview_material_nomain(f.material, f.params);
  ASSERT_NE(mtl, nullptr);
  bNode *principled = find_node(mtl->nodetree, SH_NODE_BSDF_PRINCIPLED);
  ASSERT_NE(principled, nullptr);

  Material *reference = BKE_id_new_nomain<Material>("Reference");
  bNode *fresh = bke::node_add_static_node(nullptr, *reference->nodetree, SH_NODE_BSDF_PRINCIPLED);

  for (const char *name : {"Metallic", "Roughness", "IOR", "Alpha", "Coat Weight"}) {
    EXPECT_FLOAT_EQ(float_value(principled, name), float_value(fresh, name)) << name;
  }
  EXPECT_EQ(color_value(principled, "Base Color"), color_value(fresh, "Base Color"));
  EXPECT_FLOAT_EQ(float_value(principled, "Emission Strength"), 0.0f);

  BKE_id_free(nullptr, reference);
  BKE_id_free(nullptr, mtl);
}

TEST_F(usd_preview_surface, base_color_and_normal_textures_create_linked_nodes)
{
  PreviewFixture f;
  const std::string color_path = test_texture("test_single.png");
  const std::string normal_path = test_texture("test_normal.exr");
  f.connect_texture(
      "diffuseColor", "ColorTex", color_path, pxr::SdfValueTypeNames->Color3f, "rgb");
  f.connect_texture("normal", "NormalTex", normal_path, pxr::SdfValueTypeNames->Normal3f, "rgb");

  Material *mtl = build_preview_material_nomain(f.material, f.params);
  ASSERT_NE(mtl, nullptr);
  bNodeTree *ntree = mtl->nodetree;
  bNode *principled = find_node(ntree, SH_NODE_BSDF_PRINCIPLED);
  ASSERT_NE(principled, nullptr);

  bNode *color_tex = linked_from(ntree, principled, "Base Color");
  ASSERT_NE(color_tex, nullptr);
  EXPECT_EQ(color_tex->type_legacy, SH_NODE_TEX_IMAGE);
  ASSERT_NE(color_tex->id, nullptr);
  EXPECT_STREQ(reinterpret_cast<Image *>(color_tex->id)->filepath, color_path.c_str());

  bNode *normal_map = linked_from(ntree, principled, "Normal");
  ASSERT_NE(normal_map, nullptr);
  EXPECT_EQ(normal_map->type_legacy, SH_NODE_NORMAL_MAP);
  bNode *normal_tex = linked_from(ntree, normal_map, "Color");
  ASSERT_NE(normal_tex, nullptr);
  EXPECT_EQ(normal_tex->type_legacy, SH_NODE_TEX_IMAGE);
  ASSERT_NE(normal_tex->id, nullptr);
  EXPECT_STREQ(reinterpret_cast<Image *>(normal_tex->id)->filepath, normal_path.c_str());

  /* The images are not in any Main, so the caller owns them. */
  Image *color_image = reinterpret_cast<Image *>(color_tex->id);
  Image *normal_image = reinterpret_cast<Image *>(normal_tex->id);
  BKE_id_free(nullptr, mtl);
  BKE_id_free(nullptr, color_image);
  BKE_id_free(nullptr, normal_image);
}

TEST_F(usd_preview_surface, nomain_build_adds_no_ids_to_main)
{
  Main *bmain = BKE_main_new();
  PreviewFixture f;
  f.set_float("roughness", 0.4f);
  f.connect_texture("diffuseColor",
                    "ColorTex",
                    test_texture("test_single.png"),
                    pxr::SdfValueTypeNames->Color3f,
                    "rgb");

  Material *mtl = build_preview_material_nomain(f.material, f.params);
  ASSERT_NE(mtl, nullptr);
  bNode *tex = linked_from(
      mtl->nodetree, find_node(mtl->nodetree, SH_NODE_BSDF_PRINCIPLED), "Base Color");
  ASSERT_NE(tex, nullptr);
  ASSERT_NE(tex->id, nullptr);

  EXPECT_TRUE(BKE_main_is_empty(bmain));
  EXPECT_TRUE(bmain->materials.is_empty());
  EXPECT_TRUE(bmain->images.is_empty());
  EXPECT_TRUE(bmain->nodetrees.is_empty());

  Image *image = reinterpret_cast<Image *>(tex->id);
  BKE_id_free(nullptr, mtl);
  BKE_id_free(nullptr, image);
  BKE_main_free(bmain);
}

}  // namespace blender::io::usd
