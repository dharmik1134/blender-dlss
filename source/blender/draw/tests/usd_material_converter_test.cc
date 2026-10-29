/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#if defined(WITH_USD_DIRECT_VIEWPORT)

#  include "testing/testing.h"

#  include "CLG_log.h"

#  include "BKE_collection.hh"
#  include "BKE_global.hh"
#  include "BKE_idtype.hh"
#  include "BKE_lib_id.hh"
#  include "BKE_main.hh"
#  include "BKE_material.hh"
#  include "BKE_node.hh"
#  include "BKE_node_legacy_types.hh"

#  include "BLI_fileops.hh"
#  include "BLI_listbase.hh"
#  include "BLI_path_utils.hh"
#  include "BLI_string.hh"
#  include "BLI_tempfile.hh"

#  include "DNA_material_types.h"
#  include "DNA_node_types.h"
#  include "DNA_scene_types.h"
#  include "DNA_usd_types.h"

#  include "GHOST_ISystemPaths.hh"
#  include "GPU_context.hh"
#  include "GPU_material.hh"
#  include "GPU_pass.hh"
#  include "GPU_texture.hh"
#  include "GPU_vertex_buffer.hh"
#  include "GPU_vertex_format.hh"
#  include "IMB_imbuf.hh"
#  include "MEM_guardedalloc.h"

#  include "RNA_define.hh"

#  if defined(WITH_USD)
#    include <pxr/base/gf/vec3f.h>
#    include <pxr/base/tf/token.h>
#    include <pxr/base/vt/value.h>
#    include <pxr/usd/sdf/assetPath.h>
#    include <pxr/usd/sdf/path.h>
#    include <pxr/usd/usd/stage.h>
#    include <pxr/usd/usdGeom/mesh.h>
#    include <pxr/usd/usdGeom/xform.h>
#    include <pxr/usd/usdShade/material.h>
#    include <pxr/usd/usdShade/materialBindingAPI.h>
#    include <pxr/usd/usdShade/shader.h>
#  endif

#  include "draw_shader.hh"
#  include "draw_testing.hh"

#  include "engines/eevee/eevee_material.hh"
#  include "engines/eevee/eevee_shader.hh"
#  include "engines/eevee/eevee_sync.hh"
#  include "engines/usd_direct/usd_direct_draw.hh"
#  include "engines/usd_direct/usd_material_converter.hh"
#  include "engines/usd_direct/usd_resource_cache.hh"
#  include "engines/workbench/workbench_private.hh"
#  include "usd_direct_test_utils.hh"

namespace blender::draw::usd_direct {

#  if defined(WITH_USD)

namespace {

/* An absolute path prefix on every platform: Windows paths need a drive. */
#    ifdef _WIN32
#      define TEST_ABS_ROOT "C:"
#    else
#      define TEST_ABS_ROOT ""
#    endif

namespace usdtokens {
static const pxr::TfToken UsdPreviewSurface("UsdPreviewSurface", pxr::TfToken::Immortal);
static const pxr::TfToken UsdUVTexture("UsdUVTexture", pxr::TfToken::Immortal);
static const pxr::TfToken a("a", pxr::TfToken::Immortal);
static const pxr::TfToken clearcoat("clearcoat", pxr::TfToken::Immortal);
static const pxr::TfToken clearcoatRoughness("clearcoatRoughness", pxr::TfToken::Immortal);
static const pxr::TfToken diffuseColor("diffuseColor", pxr::TfToken::Immortal);
static const pxr::TfToken emissiveColor("emissiveColor", pxr::TfToken::Immortal);
static const pxr::TfToken file("file", pxr::TfToken::Immortal);
static const pxr::TfToken ior("ior", pxr::TfToken::Immortal);
static const pxr::TfToken metallic("metallic", pxr::TfToken::Immortal);
static const pxr::TfToken normal("normal", pxr::TfToken::Immortal);
static const pxr::TfToken opacity("opacity", pxr::TfToken::Immortal);
static const pxr::TfToken opacityThreshold("opacityThreshold", pxr::TfToken::Immortal);
static const pxr::TfToken rgb("rgb", pxr::TfToken::Immortal);
static const pxr::TfToken roughness("roughness", pxr::TfToken::Immortal);
static const pxr::TfToken specularColor("specularColor", pxr::TfToken::Immortal);
static const pxr::TfToken surface("surface", pxr::TfToken::Immortal);
}  // namespace usdtokens

struct TestPreviewSurface {
  pxr::UsdStageRefPtr stage;
  pxr::UsdShadeMaterial material;
  pxr::UsdShadeShader shader;
};

static TestPreviewSurface create_test_preview_surface()
{
  TestPreviewSurface network;
  network.stage = pxr::UsdStage::CreateInMemory();
  network.material = pxr::UsdShadeMaterial::Define(network.stage, pxr::SdfPath("/Material"));
  network.shader = pxr::UsdShadeShader::Define(network.stage,
                                               pxr::SdfPath("/Material/PreviewSurface"));
  network.shader.CreateIdAttr(pxr::VtValue(usdtokens::UsdPreviewSurface));
  network.shader.CreateOutput(usdtokens::surface, pxr::SdfValueTypeNames->Token);
  network.material.CreateSurfaceOutput().ConnectToSource(network.shader.ConnectableAPI(),
                                                         usdtokens::surface);
  return network;
}

static pxr::UsdShadeShader connect_texture(TestPreviewSurface &network,
                                           const pxr::TfToken &preview_input_name,
                                           const pxr::SdfValueTypeName &preview_input_type,
                                           const StringRefNull texture_path,
                                           const StringRefNull shader_path)
{
  pxr::UsdShadeShader texture_shader = pxr::UsdShadeShader::Define(
      network.stage, pxr::SdfPath(shader_path.c_str()));
  texture_shader.CreateIdAttr(pxr::VtValue(usdtokens::UsdUVTexture));
  texture_shader.CreateInput(usdtokens::file, pxr::SdfValueTypeNames->Asset)
      .Set(pxr::SdfAssetPath(texture_path.c_str()));
  texture_shader.CreateOutput(usdtokens::rgb, pxr::SdfValueTypeNames->Float3);

  network.shader.CreateInput(preview_input_name, preview_input_type)
      .ConnectToSource(texture_shader.ConnectableAPI(), usdtokens::rgb);
  return texture_shader;
}

static pxr::UsdShadeShader connect_base_color_texture(TestPreviewSurface &network,
                                                      const StringRefNull texture_path)
{
  return connect_texture(network,
                         usdtokens::diffuseColor,
                         pxr::SdfValueTypeNames->Color3f,
                         texture_path,
                         "/Material/BaseColorTexture");
}

static void connect_opacity_to_texture_alpha(TestPreviewSurface &network,
                                             pxr::UsdShadeShader &texture_shader)
{
  texture_shader.CreateOutput(usdtokens::a, pxr::SdfValueTypeNames->Float);
  network.shader.CreateInput(usdtokens::opacity, pxr::SdfValueTypeNames->Float)
      .ConnectToSource(texture_shader.ConnectableAPI(), usdtokens::a);
}

static pxr::UsdShadeShader connect_normal_texture(TestPreviewSurface &network,
                                                  const StringRefNull texture_path)
{
  return connect_texture(network,
                         usdtokens::normal,
                         pxr::SdfValueTypeNames->Normal3f,
                         texture_path,
                         "/Material/NormalTexture");
}

static void connect_st_reader(TestPreviewSurface &network, pxr::UsdShadeShader &texture_shader)
{
  pxr::UsdShadeShader reader = pxr::UsdShadeShader::Define(network.stage,
                                                           pxr::SdfPath("/Material/StReader"));
  reader.CreateIdAttr(pxr::VtValue(pxr::TfToken("UsdPrimvarReader_float2")));
  reader.CreateInput(pxr::TfToken("varname"), pxr::SdfValueTypeNames->Token)
      .Set(pxr::TfToken("st"));
  reader.CreateOutput(pxr::TfToken("result"), pxr::SdfValueTypeNames->Float2);
  texture_shader.CreateInput(pxr::TfToken("st"), pxr::SdfValueTypeNames->Float2)
      .ConnectToSource(reader.ConnectableAPI(), pxr::TfToken("result"));
}

static void expect_color_eq(const float3 &color, const float r, const float g, const float b)
{
  EXPECT_FLOAT_EQ(color.x, r);
  EXPECT_FLOAT_EQ(color.y, g);
  EXPECT_FLOAT_EQ(color.z, b);
}

static std::string texture_test_dir()
{
  return blender::tests::flags_test_asset_dir() + SEP_STR "imbuf_io" SEP_STR "reference";
}

static std::string texture_test_filepath()
{
  return texture_test_dir() + SEP_STR "png-rgba-08-15__from__rgba08.png";
}

class ImBufModuleScope {
 public:
  ImBufModuleScope()
  {
    IMB_init();
  }

  ~ImBufModuleScope()
  {
    IMB_exit();
    GHOST_ISystemPaths::dispose();
  }
};

class ScopedLogging {
 public:
  ScopedLogging()
  {
    CLG_init();
  }

  ~ScopedLogging()
  {
    CLG_exit();
  }
};

}  // namespace

TEST(usd_material_converter, workbench_mapping_uses_base_color_and_draws_opaque)
{
  MaterialData data;
  data.base_color = float3(0.2f, 0.4f, 0.6f);
  data.opacity = 0.35f;

  const WorkbenchMaterialData workbench_data = usd_direct_workbench_material_from_data(data);

  expect_color_eq(workbench_data.base_color, 0.2f, 0.4f, 0.6f);
  EXPECT_FALSE(workbench_data.is_transparent());
  EXPECT_FALSE(workbench_data.has_base_color_texture());
}

TEST(usd_material_converter, workbench_mapping_missing_texture_uses_solid_fallback)
{
  MaterialData data;
  data.base_color = float3(0.15f, 0.25f, 0.35f);
  data.has_base_color_texture = true;
  data.base_color_texture_path = "missing-base-color.png";

  const WorkbenchMaterialData workbench_data = usd_direct_workbench_material_from_data(data);

  expect_color_eq(workbench_data.base_color, 0.15f, 0.25f, 0.35f);
  EXPECT_FALSE(workbench_data.has_base_color_texture());
}

TEST(usd_material_converter, material_cache_key_resolves_blend_relative_stage_path)
{
  const MaterialCacheKey absolute_key(TEST_ABS_ROOT "/tmp/usd-material-cache/assets/stage.usda",
                                      "/Materials/Preview");
  const MaterialCacheKey relative_key("//assets/stage.usda",
                                      TEST_ABS_ROOT "/tmp/usd-material-cache/project.blend",
                                      "/Materials/Preview");

  EXPECT_EQ(relative_key.absolute_stage_filepath, absolute_key.absolute_stage_filepath);
  EXPECT_FALSE(BLI_path_is_rel(relative_key.absolute_stage_filepath.c_str()));
  EXPECT_TRUE(BLI_path_is_abs_from_cwd(relative_key.absolute_stage_filepath.c_str()));
  EXPECT_EQ(relative_key, absolute_key);
  EXPECT_EQ(relative_key.hash(), absolute_key.hash());
}

#  endif

TEST(usd_material_converter, material_cache_reuses_data_per_stage_and_material_path)
{
  material_cache_clear_for_tests();

  const MaterialCacheKey key("/tmp/usd-material-cache/stage.usda", "/Materials/Preview");
  int create_count = 0;

  MaterialData *first = material_cache_get_or_create(key, [&]() {
    create_count++;
    MaterialData data;
    data.has_preview_surface = true;
    data.base_color = float3(0.1f, 0.2f, 0.3f);
    return data;
  });
  MaterialData *second = material_cache_get_or_create(key, [&]() {
    create_count++;
    return MaterialData();
  });

  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first, second);
  EXPECT_EQ(create_count, 1);
  EXPECT_EQ(first->base_color, float3(0.1f, 0.2f, 0.3f));

  material_cache_release(key);
  material_cache_release(key);
  material_cache_clear_for_tests();
}

TEST(usd_material_converter, material_cache_stage_invalidation_rebuilds_unreferenced_entries)
{
  material_cache_clear_for_tests();

  const MaterialCacheKey key("/tmp/usd-material-cache/stage.usda", "/Materials/Preview");
  int create_count = 0;

  MaterialData *first = material_cache_get_or_create(key, [&]() {
    create_count++;
    MaterialData data;
    data.has_preview_surface = true;
    data.base_color = float3(1.0f, 0.0f, 0.0f);
    return data;
  });
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(first->base_color, float3(1.0f, 0.0f, 0.0f));

  const MaterialCacheKey live_key(key.absolute_stage_filepath, "/Materials/Live");
  MaterialData *live = material_cache_get_or_create(live_key, []() {
    MaterialData data;
    data.has_preview_surface = true;
    return data;
  });
  ASSERT_NE(live, nullptr);

  int live_create_count = 0;
  auto count_live = [&]() {
    live_create_count++;
    return MaterialData();
  };

  /* The referenced entry survives the stage invalidation. */
  material_cache_release(key);
  material_cache_invalidate_stage(key.absolute_stage_filepath);
  EXPECT_EQ(material_cache_get_or_create(live_key, count_live), live);
  EXPECT_EQ(live_create_count, 0);
  material_cache_release(live_key);

  /* Once unreferenced, it is dropped too. */
  material_cache_release(live_key);
  material_cache_invalidate_stage(key.absolute_stage_filepath);
  material_cache_get_or_create(live_key, count_live);
  EXPECT_EQ(live_create_count, 1);
  material_cache_release(live_key);

  MaterialData *rebuilt = material_cache_get_or_create(key, [&]() {
    create_count++;
    MaterialData data;
    data.has_preview_surface = true;
    data.base_color = float3(0.0f, 1.0f, 0.0f);
    return data;
  });
  ASSERT_NE(rebuilt, nullptr);
  EXPECT_EQ(create_count, 2);
  EXPECT_EQ(rebuilt->base_color, float3(0.0f, 1.0f, 0.0f));

  material_cache_release(key);
  material_cache_clear_for_tests();
}

class MaterialBuildScope {
 private:
  bool initialized_ = false;
  Main *test_main_ = nullptr;

 public:
  MaterialBuildScope()
  {
    if (G_MAIN == nullptr) {
      test_main_ = BKE_main_new();
      G_MAIN = test_main_;
    }
    if (BKE_material_default_surface() == nullptr) {
      BKE_idtype_init();
      RNA_init();
      bke::node_system_init();
      BKE_materials_init();
      initialized_ = true;
    }
  }

  ~MaterialBuildScope()
  {
    if (test_main_ != nullptr) {
      G_MAIN = nullptr;
      BKE_main_free(test_main_);
    }
    if (initialized_) {
      BKE_materials_exit();
      bke::node_system_exit();
      RNA_exit();
    }
  }
};

class DefaultMaterialScope : public MaterialBuildScope {
 public:
  ~DefaultMaterialScope()
  {
    usd_direct_eevee_material_cache_clear_for_tests();
    BKE_material_defaults_free_gpu();
    eevee::ShaderModule::module_free();
    GPU_pass_cache_free();
    GPU_pass_cache_init();
  }
};

static bNode *node_for_type(Material &material, const int node_type)
{
  for (bNode &node : material.nodetree->nodes) {
    if (node.type_legacy == node_type) {
      return &node;
    }
  }
  return nullptr;
}

static bNode *default_principled_bsdf_node(Material &material)
{
  return node_for_type(material, SH_NODE_BSDF_PRINCIPLED);
}

static bNode *texture_image_node(Material &material)
{
  return node_for_type(material, SH_NODE_TEX_IMAGE);
}

static bNode *uv_map_node(Material &material)
{
  return node_for_type(material, SH_NODE_UVMAP);
}

static bNode *normal_map_node(Material &material)
{
  return node_for_type(material, SH_NODE_NORMAL_MAP);
}

static const bNodeSocket *input_socket(const bNode &node, const char *name)
{
  return bke::node_find_socket(const_cast<bNode &>(node), SOCK_IN, UString(name));
}

static const float *rgba_input_value(const bNode &node, const char *name)
{
  const bNodeSocket *socket = input_socket(node, name);
  return socket == nullptr ?
             nullptr :
             static_cast<const bNodeSocketValueRGBA *>(socket->default_value)->value;
}

static const float *float_input_value(const bNode &node, const char *name)
{
  const bNodeSocket *socket = input_socket(node, name);
  return socket == nullptr ?
             nullptr :
             &static_cast<const bNodeSocketValueFloat *>(socket->default_value)->value;
}

static void expect_rgba_input_value(const bNode &node,
                                    const char *name,
                                    const float r,
                                    const float g,
                                    const float b,
                                    const float a)
{
  const float *value = rgba_input_value(node, name);
  ASSERT_NE(value, nullptr);
  EXPECT_FLOAT_EQ(value[0], r);
  EXPECT_FLOAT_EQ(value[1], g);
  EXPECT_FLOAT_EQ(value[2], b);
  EXPECT_FLOAT_EQ(value[3], a);
}

static void expect_principled_inputs(const bNode &principled,
                                     const float3 &base_color,
                                     const float metallic,
                                     const float roughness)
{
  const float *base_color_value = rgba_input_value(principled, "Base Color");
  ASSERT_NE(base_color_value, nullptr);
  EXPECT_FLOAT_EQ(base_color_value[0], base_color.x);
  EXPECT_FLOAT_EQ(base_color_value[1], base_color.y);
  EXPECT_FLOAT_EQ(base_color_value[2], base_color.z);
  EXPECT_FLOAT_EQ(base_color_value[3], 1.0f);

  const float *metallic_value = float_input_value(principled, "Metallic");
  ASSERT_NE(metallic_value, nullptr);
  EXPECT_FLOAT_EQ(*metallic_value, metallic);

  const float *roughness_value = float_input_value(principled, "Roughness");
  ASSERT_NE(roughness_value, nullptr);
  EXPECT_FLOAT_EQ(*roughness_value, roughness);
}

static void expect_default_surface_pbr_inputs(Material &material)
{
  bNode *principled = default_principled_bsdf_node(material);
  ASSERT_NE(principled, nullptr);

  expect_principled_inputs(*principled, float3(material.r, material.g, material.b), 0.0f, 0.5f);
}

static bool node_link_exists(const bNodeTree &node_tree,
                             const bNode &from_node,
                             const char *from_socket_name,
                             const bNode &to_node,
                             const char *to_socket_name)
{
  const bNodeSocket *from_socket = bke::node_find_socket(
      const_cast<bNode &>(from_node), SOCK_OUT, UString(from_socket_name));
  const bNodeSocket *to_socket = bke::node_find_socket(
      const_cast<bNode &>(to_node), SOCK_IN, UString(to_socket_name));
  if (from_socket == nullptr || to_socket == nullptr) {
    return false;
  }

  for (const bNodeLink &link : node_tree.links) {
    if (link.fromnode == &from_node && link.fromsock == from_socket && link.tonode == &to_node &&
        link.tosock == to_socket)
    {
      return true;
    }
  }
  return false;
}

static void test_usd_direct_default_eevee_material()
{
  DefaultMaterialScope default_material_scope;
  Material *default_surface = BKE_material_default_surface();
  ASSERT_NE(default_surface, nullptr);

  expect_default_surface_pbr_inputs(*default_surface);

  GPU_render_begin();
  GPUMaterial *material = usd_direct_default_eevee_material();
  EXPECT_NE(material, nullptr);
  if (material == nullptr) {
    GPU_render_end();
    return;
  }

  EXPECT_EQ(GPU_material_status(material), GPU_MAT_SUCCESS);
  EXPECT_EQ(GPU_material_get_material(material), default_surface);
  EXPECT_TRUE(GPU_material_has_surface_output(material));
  EXPECT_TRUE(GPU_material_flag_get(material, GPU_MATFLAG_DIFFUSE));
  EXPECT_TRUE(GPU_material_flag_get(material, GPU_MATFLAG_GLOSSY));
  EXPECT_FALSE(GPU_material_flag_get(material, GPU_MATFLAG_TRANSPARENT));

  DRW_shaders_free();
  GPU_render_end();
}
DRAW_TEST(usd_direct_default_eevee_material)

static void test_usd_direct_eevee_mapping_missing_material_uses_default()
{
  DefaultMaterialScope default_material_scope;
  MaterialData data;
  data.base_color = float3(1.0f, 0.0f, 0.0f);
  data.metallic = 1.0f;
  data.roughness = 0.0f;

  GPU_render_begin();
  GPUMaterial *mapped_material = usd_direct_eevee_material_from_data(data);
  GPUMaterial *default_material = usd_direct_default_eevee_material();

  EXPECT_NE(mapped_material, nullptr);
  EXPECT_EQ(mapped_material, default_material);

  DRW_shaders_free();
  GPU_render_end();
}
DRAW_TEST(usd_direct_eevee_mapping_missing_material_uses_default)

#  if defined(WITH_USD)

static pxr::UsdPrim material_prim(TestPreviewSurface &network)
{
  return network.material.GetPrim();
}

TEST(usd_material_converter, missing_texture_uses_fallback)
{
  ScopedLogging logging;
  ImBufModuleScope imbuf_scope;
  MaterialBuildScope build_scope;
  TestPreviewSurface network = create_test_preview_surface();
  network.shader.CreateInput(usdtokens::diffuseColor, pxr::SdfValueTypeNames->Color3f)
      .Set(pxr::GfVec3f(0.15f, 0.25f, 0.35f));
  connect_base_color_texture(network, texture_test_dir() + SEP_STR "missing-base-color.png");

  USDMaterialConverter converter;
  const MaterialData first = converter.convert(material_prim(network));

  EXPECT_TRUE(first.has_preview_surface);
  EXPECT_FALSE(first.has_base_color_texture);
  EXPECT_FALSE(first.has_loaded_base_color_texture());
  EXPECT_EQ(first.base_color_texture, nullptr);
  expect_color_eq(first.base_color, 0.15f, 0.25f, 0.35f);
}

static void test_usd_direct_base_color_texture_loads_and_can_be_released()
{
  ImBufModuleScope imbuf_scope;
  DefaultMaterialScope default_material_scope;
  const std::string texture_path = texture_test_filepath();
  if (!BLI_is_file(texture_path.c_str())) {
    GTEST_SKIP() << "Missing texture test asset: " << texture_path;
  }

  TestPreviewSurface network = create_test_preview_surface();
  connect_base_color_texture(network, texture_path);
  connect_normal_texture(network, texture_path);

  USDMaterialConverter converter;
  GPU_render_begin();
  MaterialData data = converter.convert(material_prim(network));

  EXPECT_TRUE(data.has_normal_texture);
  EXPECT_EQ(BLI_path_cmp_normalized(data.normal_texture_path.c_str(), texture_path.c_str()), 0)
      << data.normal_texture_path;
  ASSERT_TRUE(data.has_loaded_normal_texture());
  ASSERT_NE(data.normal_texture, nullptr);
  EXPECT_GT(GPU_texture_width(data.normal_texture), 0);
  EXPECT_GT(GPU_texture_height(data.normal_texture), 0);

  EXPECT_TRUE(data.has_base_color_texture);
  EXPECT_EQ(BLI_path_cmp_normalized(data.base_color_texture_path.c_str(), texture_path.c_str()), 0)
      << data.base_color_texture_path;
  ASSERT_TRUE(data.has_loaded_base_color_texture());
  ASSERT_NE(data.base_color_texture, nullptr);
  EXPECT_GT(GPU_texture_width(data.base_color_texture), 0);
  EXPECT_GT(GPU_texture_height(data.base_color_texture), 0);

  gpu::Texture *adopted_texture = data.release_base_color_texture();
  ASSERT_NE(adopted_texture, nullptr);
  EXPECT_FALSE(data.has_loaded_base_color_texture());
  EXPECT_EQ(data.base_color_texture, nullptr);
  GPU_texture_free(adopted_texture);

  gpu::Texture *adopted_normal_texture = data.release_normal_texture();
  ASSERT_NE(adopted_normal_texture, nullptr);
  EXPECT_FALSE(data.has_loaded_normal_texture());
  EXPECT_EQ(data.normal_texture, nullptr);
  GPU_texture_free(adopted_normal_texture);
  GPU_render_end();
}
DRAW_TEST(usd_direct_base_color_texture_loads_and_can_be_released)

static void test_usd_direct_eevee_mapping_uses_preview_surface_values()
{
  DefaultMaterialScope default_material_scope;
  TestPreviewSurface network = create_test_preview_surface();
  network.shader.CreateInput(usdtokens::diffuseColor, pxr::SdfValueTypeNames->Color3f)
      .Set(pxr::GfVec3f(0.2f, 0.4f, 0.6f));
  network.shader.CreateInput(usdtokens::opacity, pxr::SdfValueTypeNames->Float).Set(0.35f);
  network.shader.CreateInput(usdtokens::metallic, pxr::SdfValueTypeNames->Float).Set(0.75f);
  network.shader.CreateInput(usdtokens::roughness, pxr::SdfValueTypeNames->Float).Set(0.25f);

  USDMaterialConverter converter;
  MaterialData data = converter.convert(material_prim(network));
  EXPECT_TRUE(data.has_preview_surface);
  expect_color_eq(data.base_color, 0.2f, 0.4f, 0.6f);
  EXPECT_FLOAT_EQ(data.opacity, 0.35f);
  EXPECT_FLOAT_EQ(data.metallic, 0.75f);
  EXPECT_FLOAT_EQ(data.roughness, 0.25f);

  GPU_render_begin();
  GPUMaterial *gpu_material = usd_direct_eevee_material_from_data(data);
  EXPECT_NE(gpu_material, nullptr);
  if (gpu_material != nullptr) {
    EXPECT_EQ(GPU_material_status(gpu_material), GPU_MAT_SUCCESS);
    EXPECT_FALSE(GPU_material_flag_get(gpu_material, GPU_MATFLAG_TRANSPARENT));
  }

  Material *material = gpu_material == nullptr ? nullptr : GPU_material_get_material(gpu_material);
  EXPECT_NE(material, nullptr);
  EXPECT_NE(material, BKE_material_default_surface());

  if (material != nullptr) {
    EXPECT_EQ(material, data.material);
    EXPECT_EQ(material->surface_render_method, MA_SURFACE_METHOD_DEFERRED);
    EXPECT_FLOAT_EQ(material->a, 1.0f);
    bNode *principled = default_principled_bsdf_node(*material);
    EXPECT_NE(principled, nullptr);
    if (principled != nullptr) {
      expect_principled_inputs(*principled, data.base_color, data.metallic, data.roughness);
      const float *alpha_value = float_input_value(*principled, "Alpha");
      ASSERT_NE(alpha_value, nullptr);
      EXPECT_FLOAT_EQ(*alpha_value, 1.0f);
    }
  }
  EXPECT_EQ(eevee::external_mesh_passes_from_material(gpu_material),
            eevee::EXTERNAL_MESH_PASS_DEFERRED_PREPASS |
                eevee::EXTERNAL_MESH_PASS_DEFERRED_SHADING | eevee::EXTERNAL_MESH_PASS_SHADOW);

  data.reset_eevee_material();
  DRW_shaders_free();
  GPU_render_end();
}
DRAW_TEST(usd_direct_eevee_mapping_uses_preview_surface_values)

static void test_usd_direct_eevee_mapping_uses_expanded_preview_surface_values()
{
  ImBufModuleScope imbuf_scope;
  DefaultMaterialScope default_material_scope;
  const std::string texture_path = texture_test_filepath();
  if (!BLI_is_file(texture_path.c_str())) {
    GTEST_SKIP() << "Missing texture test asset: " << texture_path;
  }

  TestPreviewSurface network = create_test_preview_surface();
  network.shader.CreateInput(usdtokens::diffuseColor, pxr::SdfValueTypeNames->Color3f)
      .Set(pxr::GfVec3f(0.2f, 0.4f, 0.6f));
  network.shader.CreateInput(usdtokens::emissiveColor, pxr::SdfValueTypeNames->Color3f)
      .Set(pxr::GfVec3f(0.1f, 0.3f, 0.5f));
  network.shader.CreateInput(usdtokens::clearcoat, pxr::SdfValueTypeNames->Float).Set(0.65f);
  network.shader.CreateInput(usdtokens::clearcoatRoughness, pxr::SdfValueTypeNames->Float)
      .Set(0.2f);
  network.shader.CreateInput(usdtokens::ior, pxr::SdfValueTypeNames->Float).Set(1.15f);
  network.shader.CreateInput(usdtokens::opacityThreshold, pxr::SdfValueTypeNames->Float)
      .Set(0.25f);
  pxr::UsdShadeShader texture_shader = connect_base_color_texture(network, texture_path);
  connect_opacity_to_texture_alpha(network, texture_shader);

  USDMaterialConverter converter;
  GPU_render_begin();
  MaterialData data = converter.convert(material_prim(network));
  EXPECT_TRUE(data.has_opacity_threshold);
  EXPECT_FLOAT_EQ(data.opacity_threshold, 0.25f);

  GPUMaterial *gpu_material = usd_direct_eevee_material_from_data(data);
  EXPECT_NE(gpu_material, nullptr);
  if (gpu_material != nullptr) {
    EXPECT_EQ(GPU_material_status(gpu_material), GPU_MAT_SUCCESS);
  }

  Material *material = gpu_material == nullptr ? nullptr : GPU_material_get_material(gpu_material);
  EXPECT_NE(material, nullptr);
  if (material != nullptr) {
    EXPECT_FLOAT_EQ(material->alpha_threshold, data.opacity_threshold);
    bNode *principled = default_principled_bsdf_node(*material);
    EXPECT_NE(principled, nullptr);
    if (principled != nullptr) {
      expect_rgba_input_value(*principled, "Emission Color", 0.1f, 0.3f, 0.5f, 1.0f);

      const float *emission_strength = float_input_value(*principled, "Emission Strength");
      ASSERT_NE(emission_strength, nullptr);
      EXPECT_FLOAT_EQ(*emission_strength, 1.0f);

      const float *coat = float_input_value(*principled, "Coat Weight");
      ASSERT_NE(coat, nullptr);
      EXPECT_FLOAT_EQ(*coat, 0.65f);

      const float *coat_roughness = float_input_value(*principled, "Coat Roughness");
      ASSERT_NE(coat_roughness, nullptr);
      EXPECT_FLOAT_EQ(*coat_roughness, 0.2f);

      const float *ior = float_input_value(*principled, "IOR");
      ASSERT_NE(ior, nullptr);
      EXPECT_FLOAT_EQ(*ior, 1.15f);
    }
  }

  data.reset_eevee_material();
  GPU_texture_free(data.release_base_color_texture());
  DRW_shaders_free();
  GPU_render_end();
}
DRAW_TEST(usd_direct_eevee_mapping_uses_expanded_preview_surface_values)

static void test_usd_direct_eevee_mapping_uses_loaded_base_color_texture()
{
  ImBufModuleScope imbuf_scope;
  DefaultMaterialScope default_material_scope;
  const std::string texture_path = texture_test_filepath();
  if (!BLI_is_file(texture_path.c_str())) {
    GTEST_SKIP() << "Missing texture test asset: " << texture_path;
  }

  TestPreviewSurface network = create_test_preview_surface();
  network.shader.CreateInput(usdtokens::diffuseColor, pxr::SdfValueTypeNames->Color3f)
      .Set(pxr::GfVec3f(0.1f, 0.2f, 0.3f));
  pxr::UsdShadeShader texture_shader = connect_base_color_texture(network, texture_path);
  connect_st_reader(network, texture_shader);

  USDMaterialConverter converter;
  GPU_render_begin();
  MaterialData data = converter.convert(material_prim(network));
  EXPECT_TRUE(data.has_base_color_texture);

  GPUMaterial *gpu_material = usd_direct_eevee_material_from_data(data);
  EXPECT_NE(gpu_material, nullptr);
  if (gpu_material != nullptr) {
    EXPECT_EQ(GPU_material_status(gpu_material), GPU_MAT_SUCCESS);
  }

  Material *material = gpu_material == nullptr ? nullptr : GPU_material_get_material(gpu_material);
  EXPECT_NE(material, nullptr);
  if (material != nullptr) {
    bNode *texture = texture_image_node(*material);
    bNode *uv_map = uv_map_node(*material);
    bNode *principled = default_principled_bsdf_node(*material);
    EXPECT_NE(texture, nullptr);
    EXPECT_NE(uv_map, nullptr);
    EXPECT_NE(principled, nullptr);
    if (texture != nullptr && principled != nullptr) {
      EXPECT_NE(texture->id, nullptr);
      EXPECT_TRUE(
          node_link_exists(*material->nodetree, *texture, "Color", *principled, "Base Color"));
    }
    if (uv_map != nullptr && texture != nullptr) {
      EXPECT_TRUE(node_link_exists(*material->nodetree, *uv_map, "UV", *texture, "Vector"));
    }
  }

  data.reset_eevee_material();
  GPU_texture_free(data.release_base_color_texture());
  DRW_shaders_free();
  GPU_render_end();
}
DRAW_TEST(usd_direct_eevee_mapping_uses_loaded_base_color_texture)

static void test_usd_direct_eevee_mapping_links_base_color_alpha_to_opacity()
{
  ImBufModuleScope imbuf_scope;
  DefaultMaterialScope default_material_scope;
  const std::string texture_path = texture_test_filepath();
  if (!BLI_is_file(texture_path.c_str())) {
    GTEST_SKIP() << "Missing texture test asset: " << texture_path;
  }

  TestPreviewSurface network = create_test_preview_surface();
  pxr::UsdShadeShader texture_shader = connect_base_color_texture(network, texture_path);
  connect_opacity_to_texture_alpha(network, texture_shader);

  USDMaterialConverter converter;
  GPU_render_begin();
  MaterialData data = converter.convert(material_prim(network));
  EXPECT_TRUE(data.uses_base_color_alpha_for_opacity);

  GPUMaterial *gpu_material = usd_direct_eevee_material_from_data(data);
  EXPECT_NE(gpu_material, nullptr);
  if (gpu_material != nullptr) {
    EXPECT_EQ(GPU_material_status(gpu_material), GPU_MAT_SUCCESS);
  }

  Material *material = gpu_material == nullptr ? nullptr : GPU_material_get_material(gpu_material);
  EXPECT_NE(material, nullptr);
  if (material != nullptr) {
    EXPECT_EQ(material->blend_method, MA_BM_CLIP);
    EXPECT_FLOAT_EQ(material->alpha_threshold, 0.1f);
    bNode *texture = texture_image_node(*material);
    bNode *principled = default_principled_bsdf_node(*material);
    EXPECT_NE(texture, nullptr);
    EXPECT_NE(principled, nullptr);
    if (texture != nullptr && principled != nullptr) {
      EXPECT_TRUE(
          node_link_exists(*material->nodetree, *texture, "Color", *principled, "Base Color"));
      EXPECT_TRUE(node_link_exists(*material->nodetree, *texture, "Alpha", *principled, "Alpha"));
    }
  }

  data.reset_eevee_material();
  GPU_texture_free(data.release_base_color_texture());
  DRW_shaders_free();
  GPU_render_end();
}
DRAW_TEST(usd_direct_eevee_mapping_links_base_color_alpha_to_opacity)

static void test_usd_direct_eevee_mapping_uses_loaded_normal_texture()
{
  ImBufModuleScope imbuf_scope;
  DefaultMaterialScope default_material_scope;
  const std::string texture_path = texture_test_filepath();
  if (!BLI_is_file(texture_path.c_str())) {
    GTEST_SKIP() << "Missing texture test asset: " << texture_path;
  }

  TestPreviewSurface network = create_test_preview_surface();
  network.shader.CreateInput(usdtokens::diffuseColor, pxr::SdfValueTypeNames->Color3f)
      .Set(pxr::GfVec3f(0.1f, 0.2f, 0.3f));
  pxr::UsdShadeShader texture_shader = connect_normal_texture(network, texture_path);
  connect_st_reader(network, texture_shader);

  USDMaterialConverter converter;
  GPU_render_begin();
  MaterialData data = converter.convert(material_prim(network));
  EXPECT_TRUE(data.has_normal_texture);

  GPUMaterial *gpu_material = usd_direct_eevee_material_from_data(data);
  EXPECT_NE(gpu_material, nullptr);
  if (gpu_material != nullptr) {
    EXPECT_EQ(GPU_material_status(gpu_material), GPU_MAT_SUCCESS);
  }

  Material *material = gpu_material == nullptr ? nullptr : GPU_material_get_material(gpu_material);
  EXPECT_NE(material, nullptr);
  if (material != nullptr) {
    bNode *texture = texture_image_node(*material);
    bNode *uv_map = uv_map_node(*material);
    bNode *normal_map = normal_map_node(*material);
    bNode *principled = default_principled_bsdf_node(*material);
    EXPECT_NE(texture, nullptr);
    EXPECT_NE(uv_map, nullptr);
    EXPECT_NE(normal_map, nullptr);
    EXPECT_NE(principled, nullptr);
    if (texture != nullptr && normal_map != nullptr) {
      EXPECT_NE(texture->id, nullptr);
      EXPECT_TRUE(node_link_exists(*material->nodetree, *texture, "Color", *normal_map, "Color"));
    }
    if (normal_map != nullptr && principled != nullptr) {
      EXPECT_TRUE(
          node_link_exists(*material->nodetree, *normal_map, "Normal", *principled, "Normal"));
    }
    if (uv_map != nullptr && texture != nullptr) {
      EXPECT_TRUE(node_link_exists(*material->nodetree, *uv_map, "UV", *texture, "Vector"));
    }
  }

  data.reset_eevee_material();
  GPU_texture_free(data.release_normal_texture());
  DRW_shaders_free();
  GPU_render_end();
}
DRAW_TEST(usd_direct_eevee_mapping_uses_loaded_normal_texture)

static void test_usd_direct_eevee_mapping_uv_less_textured_mesh_keeps_scalar_material()
{
  ImBufModuleScope imbuf_scope;
  DefaultMaterialScope default_material_scope;
  const std::string texture_path = texture_test_filepath();
  if (!BLI_is_file(texture_path.c_str())) {
    GTEST_SKIP() << "Missing texture test asset: " << texture_path;
  }

  /* A triangle without UVs bound to a material with a base color texture. */
  TestPreviewSurface network = create_test_preview_surface();
  network.shader.CreateInput(usdtokens::metallic, pxr::SdfValueTypeNames->Float).Set(0.7f);
  pxr::UsdShadeShader texture_shader = connect_base_color_texture(network, texture_path);
  connect_st_reader(network, texture_shader);
  const pxr::UsdGeomXform world = pxr::UsdGeomXform::Define(network.stage, pxr::SdfPath("/World"));
  network.stage->SetDefaultPrim(world.GetPrim());
  const pxr::UsdGeomMesh mesh = pxr::UsdGeomMesh::Define(network.stage,
                                                         pxr::SdfPath("/World/Mesh"));
  pxr::VtArray<pxr::GfVec3f> points;
  points.push_back(pxr::GfVec3f(0.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(1.0f, 0.0f, 0.0f));
  points.push_back(pxr::GfVec3f(0.0f, 1.0f, 0.0f));
  mesh.CreatePointsAttr().Set(points);
  mesh.CreateFaceVertexCountsAttr().Set(pxr::VtArray<int>{3});
  mesh.CreateFaceVertexIndicesAttr().Set(pxr::VtArray<int>{0, 1, 2});
  pxr::UsdShadeMaterialBindingAPI::Apply(mesh.GetPrim()).Bind(network.material);

  char temp_dir[FILE_MAX];
  BLI_temp_directory_path_get(temp_dir);
  const std::string stage_path = std::string(temp_dir) + SEP_STR +
                                 "usd_direct_uv_less_textured_mesh.usda";
  ASSERT_TRUE(network.stage->GetRootLayer()->Export(stage_path));

  Main *bmain = BKE_main_new();
  Collection *collection = make_usd_collection_source(bmain, stage_path.c_str(), "/World");
  collection->importer->draw_mode = USD_DIRECT_DRAW_MATERIAL;
  Scene *scene = MEM_new<Scene>(__func__);
  scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
  scene->usd_background_collection = collection;
  scene->r.cfra = 1;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  GPU_render_begin();
  {
    USDDirectDraw direct_draw;
    const Span<DrawInstance> instances = direct_draw.debug_reload_source(scene,
                                                                         USDSourceKey{collection});
    ASSERT_EQ(instances.size(), 1);
    const DrawInstance &instance = instances.first();
    ASSERT_NE(instance.geometry, nullptr);
    EXPECT_FALSE(instance.geometry->has_uv);
    ASSERT_NE(instance.cached_material_data, nullptr);
    EXPECT_TRUE(instance.cached_material_data->has_loaded_base_color_texture());

    /* Geometry without UVs is shaded with the scalar material data of the instance. */
    const MaterialData &scalar_data = instance.material_data;
    EXPECT_TRUE(scalar_data.has_preview_surface);
    EXPECT_FALSE(scalar_data.has_loaded_base_color_texture());
    EXPECT_TRUE(scalar_data.images.is_empty());
    ASSERT_NE(scalar_data.material, nullptr);
    Material &material = *scalar_data.material;
    EXPECT_EQ(texture_image_node(material), nullptr);
    EXPECT_EQ(uv_map_node(material), nullptr);
    bNode *principled = default_principled_bsdf_node(material);
    ASSERT_NE(principled, nullptr);
    const float *metallic_value = float_input_value(*principled, "Metallic");
    ASSERT_NE(metallic_value, nullptr);
    EXPECT_FLOAT_EQ(*metallic_value, 0.7f);

    GPUMaterial *gpu_material = usd_direct_eevee_material_from_data(scalar_data);
    ASSERT_NE(gpu_material, nullptr);
    EXPECT_EQ(GPU_material_status(gpu_material), GPU_MAT_SUCCESS);

    direct_draw.clear_scene(scene);
  }
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  usd_stage_cache_clear();
  DRW_shaders_free();
  GPU_render_end();
  MEM_delete(scene);
  BKE_main_free(bmain);
  BLI_delete(stage_path.c_str(), false, false);
}
DRAW_TEST(usd_direct_eevee_mapping_uv_less_textured_mesh_keeps_scalar_material)

/* A texture whose UV reader names a primvar other than `st` is sampled with the UVs the geometry
 * batch holds: every attribute the EEVEE material reads is a vertex attribute of the batch. */
static void test_usd_direct_eevee_material_attributes_are_in_geometry_batch()
{
  ImBufModuleScope imbuf_scope;
  DefaultMaterialScope default_material_scope;
  const std::string stage_path = blender::tests::flags_test_asset_dir() + SEP_STR
                                 "usd" SEP_STR "usd_direct_material_uv_primvar_name.usda";
  if (!BLI_is_file(stage_path.c_str())) {
    GTEST_SKIP() << "USD Direct material fixture not found: " << stage_path;
    return;
  }

  Main *bmain = BKE_main_new();
  Collection *collection = make_usd_collection_source(bmain, stage_path.c_str(), "/World");
  collection->importer->draw_mode = USD_DIRECT_DRAW_MATERIAL;
  Scene *scene = MEM_new<Scene>(__func__);
  scene->master_collection = BKE_id_new<Collection>(bmain, "Master");
  scene->usd_background_collection = collection;
  scene->r.cfra = 1;

  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();

  GPU_render_begin();
  {
    USDDirectDraw direct_draw;
    const Span<DrawInstance> instances = direct_draw.debug_reload_source(scene,
                                                                         USDSourceKey{collection});
    ASSERT_EQ(instances.size(), 1);
    const DrawInstance &instance = instances.first();
    ASSERT_NE(instance.geometry, nullptr);
    EXPECT_TRUE(instance.geometry->has_uv);
    ASSERT_NE(instance.cached_material_data, nullptr);
    EXPECT_TRUE(instance.cached_material_data->has_loaded_base_color_texture());

    GPUMaterial *gpu_material = usd_direct_eevee_material_from_data(
        *instance.cached_material_data);
    ASSERT_NE(gpu_material, nullptr);
    const GPUVertFormat *format = GPU_vertbuf_get_format(instance.geometry->vbo);
    int attribute_count = 0;
    for (const GPUMaterialAttribute &attribute : GPU_material_attributes(gpu_material)) {
      attribute_count++;
      EXPECT_NE(GPU_vertformat_attr_id_get(format, attribute.input_name), -1)
          << "material attribute '" << attribute.name << "' is read as '" << attribute.input_name
          << "'";
    }
    EXPECT_GT(attribute_count, 0);

    direct_draw.clear_scene(scene);
  }
  geometry_cache_clear_for_tests();
  material_cache_clear_for_tests();
  usd_stage_cache_clear();
  DRW_shaders_free();
  GPU_render_end();
  MEM_delete(scene);
  BKE_main_free(bmain);
}
DRAW_TEST(usd_direct_eevee_material_attributes_are_in_geometry_batch)

#  endif

}  // namespace blender::draw::usd_direct

#endif
