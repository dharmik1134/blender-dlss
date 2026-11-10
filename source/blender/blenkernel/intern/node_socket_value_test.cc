/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_gtest_base.hh"
#include "BKE_idprop.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"
#include "BKE_node_socket_value.hh"
#include "BKE_volume_grid.hh"

#include "BLI_listbase.hh"

#include "DNA_object_types.h"

#include "FN_field.hh"
#include "FN_field_evaluation.hh"

#include "NOD_geometry_nodes_bundle.hh"
#include "NOD_geometry_nodes_list.hh"
#include "NOD_shader_nodes_inline.hh"

#ifdef WITH_OPENVDB
#  include <openvdb/Grid.h>
#endif

#include "testing/testing.h"

namespace blender::bke::tests {

using nodes::Bundle;
using nodes::BundleKey;
using nodes::BundlePtr;
using nodes::GList;
using nodes::GListPtr;
using nodes::List;
using nodes::ListPtr;

class SocketValueVariantTest : public BlenderGTestBase {};

TEST_F(SocketValueVariantTest, SimpleInt)
{
  SocketValueVariant s;
  {
    int &x = s.ensure_type<int>();
    x = 5;
  }
  {
    const int *x = s.get_if<int>();
    EXPECT_NE(x, nullptr);
    EXPECT_EQ(*x, 5);
  }
}

TEST_F(SocketValueVariantTest, IntToFloat)
{
  SocketValueVariant s;
  {
    float &x = s.ensure_type<float>();
    x = 5.3f;
  }
  {
    const int *x = s.get_if<int>();
    EXPECT_EQ(x, nullptr);
  }
  {
    int &x = s.ensure_type<int>();
    EXPECT_EQ(x, 5);
  }
}

TEST_F(SocketValueVariantTest, IntToIntField)
{
  SocketValueVariant s;
  s.ensure_type<int>() = 23;
  const fn::Field<int> &f = s.ensure_type<fn::Field<int>>();
  EXPECT_FALSE(f.depends_on_input());
  EXPECT_EQ(fn::evaluate_constant_field(f), 23);
}

TEST_F(SocketValueVariantTest, IntToFloatField)
{
  SocketValueVariant s;
  s.ensure_type<int>() = 23;
  const fn::Field<float> &f = s.ensure_type<fn::Field<float>>();
  EXPECT_FALSE(f.depends_on_input());
  EXPECT_EQ(fn::evaluate_constant_field(f), 23.0f);
}

TEST_F(SocketValueVariantTest, IntToGField)
{
  SocketValueVariant s;
  s.ensure_type<int>() = 23;
  const fn::GField &f = s.ensure_type<fn::GField>();
  EXPECT_FALSE(f.depends_on_input());
  EXPECT_TRUE(f.cpp_type().is<int>());
  EXPECT_EQ(fn::evaluate_constant_field(f.typed<int>()), 23);
}

TEST_F(SocketValueVariantTest, ConstantIntFieldToInt)
{
  SocketValueVariant s;
  s.ensure_type<fn::Field<int>>() = fn::Field<int>(42);
  const int &v = s.ensure_type<int>();
  EXPECT_EQ(v, 42);
}

TEST_F(SocketValueVariantTest, ConstantIntFieldToFloat)
{
  SocketValueVariant s;
  s.ensure_type<fn::Field<int>>() = fn::Field<int>(42);
  const float &v = s.ensure_type<float>();
  EXPECT_EQ(v, 42.0f);
}

TEST_F(SocketValueVariantTest, ConstIntFieldToFloatField)
{
  SocketValueVariant s;
  s.ensure_type<fn::Field<int>>() = fn::Field<int>(42);
  const fn::Field<float> &f = s.ensure_type<fn::Field<float>>();
  EXPECT_FALSE(f.depends_on_input());
  EXPECT_EQ(fn::evaluate_constant_field(f), 42.0f);
}

TEST_F(SocketValueVariantTest, IndexFieldToFloatField)
{
  SocketValueVariant s;
  s.ensure_type<fn::Field<int>>() = fn::IndexFieldInput::get_field();
  const fn::Field<float> &f = s.ensure_type<fn::Field<float>>();
  EXPECT_TRUE(f.depends_on_input());

  fn::FieldContext context;
  fn::FieldEvaluator evaluator{context, 5};
  evaluator.add(f);
  evaluator.evaluate();
  const VArray<float> values = evaluator.get_evaluated<float>(0);
  EXPECT_EQ(values.size(), 5);
  EXPECT_EQ(values[0], 0.0f);
  EXPECT_EQ(values[1], 1.0f);
  EXPECT_EQ(values[2], 2.0f);
  EXPECT_EQ(values[3], 3.0f);
  EXPECT_EQ(values[4], 4.0f);
}

TEST_F(SocketValueVariantTest, SimpleList)
{
  SocketValueVariant s;
  s.ensure_type<ListPtr<int>>() = List<int>::from_container(Vector<int>{1, 2, 3, 4, 5});
  VArray<int> values = s.ensure_type<ListPtr<int>>()->varray();
  EXPECT_EQ(values.size(), 5);
  EXPECT_EQ(values[0], 1);
  EXPECT_EQ(values[1], 2);
  EXPECT_EQ(values[2], 3);
  EXPECT_EQ(values[3], 4);
  EXPECT_EQ(values[4], 5);
}

TEST_F(SocketValueVariantTest, IntListToFloatList)
{
  SocketValueVariant s;
  s.ensure_type<ListPtr<int>>() = List<int>::from_container(Vector<int>{1, 2, 3, 4, 5});
  VArray<float> values = s.ensure_type<ListPtr<float>>()->varray();
  EXPECT_EQ(values.size(), 5);
  EXPECT_EQ(values[0], 1.0f);
  EXPECT_EQ(values[1], 2.0f);
  EXPECT_EQ(values[2], 3.0f);
  EXPECT_EQ(values[3], 4.0f);
  EXPECT_EQ(values[4], 5.0f);
}

TEST_F(SocketValueVariantTest, IntToIntList)
{
  SocketValueVariant s;
  s.ensure_type<int>() = 42;
  const ListPtr<int> &list = s.ensure_type<ListPtr<int>>();
  /* Implicit conversion from single value to list is not allowed. */
  EXPECT_FALSE(list);
}

TEST_F(SocketValueVariantTest, SimpleString)
{
  SocketValueVariant s;
  s.ensure_type<std::string>() = "Hello World!";
  EXPECT_EQ(s.ensure_type<std::string>(), "Hello World!");
}

TEST_F(SocketValueVariantTest, SimpleBundle)
{
  SocketValueVariant s;
  s.ensure_type<BundlePtr>() = BundlePtr(Bundle::create());
  {
    Bundle &b = s.ensure_type<BundlePtr>().ensure_mutable_inplace();
    b.add(*BundleKey::from_str("A"), 42);
    b.add(*BundleKey::from_str("B"), 42.0f);
  }
  {
    const BundlePtr &b = s.ensure_type<BundlePtr>();
    EXPECT_EQ(b->lookup(*BundleKey::from_str("A"))->as<int>(), 42);
    EXPECT_EQ(b->lookup(*BundleKey::from_str("B"))->as<float>(), 42.0f);
  }
}

#ifdef WITH_OPENVDB

TEST_F(SocketValueVariantTest, SimpleVolumeGrid)
{
  SocketValueVariant s;
  s.ensure_type<GVolumeGrid>() = GVolumeGrid(openvdb::FloatGrid::create());
  const GVolumeGrid &grid = s.ensure_type<GVolumeGrid>();
  EXPECT_EQ(grid->active_tiles(), 0);
}

TEST_F(SocketValueVariantTest, SimpleFloatVolumeGrid)
{
  SocketValueVariant s;
  s.ensure_type<VolumeGrid<float>>() = VolumeGrid<float>(openvdb::FloatGrid::create());
  const VolumeGrid<float> &grid = s.ensure_type<VolumeGrid<float>>();
  EXPECT_EQ(grid->active_tiles(), 0);
}

TEST_F(SocketValueVariantTest, VolumeGridToSingle)
{
  SocketValueVariant s;
  s.ensure_type<GVolumeGrid>() = GVolumeGrid(openvdb::FloatGrid::create());
  const int &v = s.ensure_type<int>();
  /* There is no valid conversion, so this is 0 independent of the grid. */
  EXPECT_EQ(v, 0);
}

TEST_F(SocketValueVariantTest, SingleToVolumeGrid)
{
  SocketValueVariant s;
  s.ensure_type<int>() = 42;
  const GVolumeGrid &grid = s.ensure_type<GVolumeGrid>();
  /* These is no valid conversion from single to volume grid. */
  EXPECT_FALSE(grid);
}

TEST_F(SocketValueVariantTest, IntVolumeGridToFloatVolumeGrid)
{
  SocketValueVariant s;
  {
    std::shared_ptr<openvdb::Int32Grid> int_grid = std::make_shared<openvdb::Int32Grid>();
    int_grid->tree().root().setBackground(42, true);
    s.ensure_type<VolumeGrid<int>>() = VolumeGrid<int>(std::move(int_grid));
  }
  const VolumeGrid<float> &grid = s.ensure_type<VolumeGrid<float>>();
  VolumeTreeAccessToken tree_token;
  const openvdb::FloatGrid &float_grid = grid.grid(tree_token);
  EXPECT_EQ(float_grid.background(), 42.0f);
}

#endif

TEST_F(SocketValueVariantTest, BatchNodeRemovalLinksAndIndexing)
{
  bNodeTree *tree = node_tree_add_tree(nullptr, "Batch Removal", "ShaderNodeTree");
  bNode *source = node_add_node(nullptr, *tree, "ShaderNodeValue"_ustr);
  bNode *removed = node_add_node(nullptr, *tree, "ShaderNodeMath"_ustr);
  bNode *output = node_add_node(nullptr, *tree, "ShaderNodeOutputAOV"_ustr);
  bNode *frame = node_add_node(nullptr, *tree, "NodeFrame"_ustr);
  node_attach_node(*tree, *output, *frame);
  node_add_link(*tree, *source, *source->outputs.first(), *removed, *removed->inputs.first());
  node_add_link(*tree, *removed, *removed->outputs.first(), *output, *output->inputs.first());
  node_add_link(*tree, *source, *source->outputs.first(), *output, *output->inputs.last());
  tree->ensure_topology_cache();
  const int removed_id = removed->identifier;
  nodes_remove(*tree, {removed, frame, removed}, false);
  tree->ensure_topology_cache();
  EXPECT_EQ(tree->all_nodes().size(), 2);
  EXPECT_EQ(tree->all_nodes()[0], source);
  EXPECT_EQ(tree->all_nodes()[1], output);
  EXPECT_EQ(tree->node_by_id(removed_id), nullptr);
  EXPECT_EQ(tree->node_by_id(source->identifier), source);
  EXPECT_EQ(output->parent, nullptr);
  EXPECT_EQ(tree->links.count(), 1);
  EXPECT_EQ(tree->links.first()->fromnode, source);
  EXPECT_EQ(tree->links.first()->tonode, output);
  for (const int index : tree->all_nodes().index_range()) {
    EXPECT_EQ(tree->all_nodes()[index]->index(), index);
  }
  nodes_remove(*tree, {}, false);
  EXPECT_EQ(tree->all_nodes().size(), 2);
  nodes_remove(*tree, {source, output}, false);
  tree->ensure_topology_cache();
  EXPECT_TRUE(tree->all_nodes().is_empty());
  EXPECT_TRUE(tree->links.is_empty());
  node_tree_free_tree(*tree);
  MEM_delete(tree);
}

TEST_F(SocketValueVariantTest, BatchNodeRemovalMultiInputOrder)
{
  bNodeTree *tree = node_tree_add_tree(nullptr, "Batch Removal", "GeometryNodeTree");
  bNode *join = node_add_node(nullptr, *tree, "GeometryNodeJoinGeometry"_ustr);
  Vector<bNode *> sources;
  Vector<bNodeLink *> links;
  for (const int index : IndexRange(4)) {
    bNode *source = node_add_node(nullptr, *tree, "GeometryNodeJoinGeometry"_ustr);
    sources.append(source);
    links.append(
        &node_add_link(*tree, *source, *source->outputs.first(), *join, *join->inputs.first()));
    links.last()->multi_input_sort_id = 3 - index;
  }
  nodes_remove(*tree, {sources[1], sources[3]}, false);
  tree->ensure_topology_cache();
  EXPECT_EQ(tree->links.count(), 2);
  EXPECT_EQ(links[0]->multi_input_sort_id, 1);
  EXPECT_EQ(links[2]->multi_input_sort_id, 0);
  EXPECT_EQ(join->inputs.first()->directly_linked_links().size(), 2);
  node_tree_free_tree(*tree);
  MEM_delete(tree);
}

TEST_F(SocketValueVariantTest, BatchNodeRemovalIDUsers)
{
  for (const bool do_id_user : {false, true}) {
    bNodeTree *tree = node_tree_add_tree(nullptr, "Batch Removal", "GeometryNodeTree");
    bNode *group = node_add_node(nullptr, *tree, "GeometryNodeGroup"_ustr);
    bNode *object_info = node_add_node(nullptr, *tree, "GeometryNodeObjectInfo"_ustr);
    bNodeTree referenced_tree{};
    referenced_tree.id.us = 2;
    group->id = &referenced_tree.id;
    Object object{};
    object.id.us = 2;
    object_info->inputs.first()->default_value_typed<bNodeSocketValueObject>()->value = &object;
    nodes_remove(*tree, {group, object_info, group}, do_id_user);
    EXPECT_EQ(referenced_tree.id.us, do_id_user ? 1 : 2);
    EXPECT_EQ(object.id.us, do_id_user ? 1 : 2);
    node_tree_free_tree(*tree);
    MEM_delete(tree);
  }
}

TEST_F(SocketValueVariantTest, ShaderDeduplicationUsesCanonicalSources)
{
  bNodeTree *source = node_tree_add_tree(nullptr, "Source", "ShaderNodeTree");
  bNodeTree *destination = node_tree_add_tree(nullptr, "Destination", "ShaderNodeTree");
  for (const int branch : IndexRange(3)) {
    bNode *coordinates = node_add_node(nullptr, *source, "ShaderNodeTexCoord"_ustr);
    bNode *math = node_add_node(nullptr, *source, "ShaderNodeMath"_ustr);
    bNode *output = node_add_node(nullptr, *source, "ShaderNodeOutputAOV"_ustr);
    math->custom1 = NODE_MATH_MULTIPLY;
    bNodeSocket *math_input = math->inputs.first();
    math_input->next->default_value_typed<bNodeSocketValueFloat>()->value = branch == 2 ? 3.0f :
                                                                                          2.0f;
    node_add_link(*source, *coordinates, *coordinates->outputs.first(), *math, *math_input);
    node_add_link(*source, *math, *math->outputs.first(), *output, *output->inputs.last());
  }
  for (bNodeLink &link : source->links) {
    link.flag |= NODE_LINK_VALID;
  }
  nodes::InlineShaderNodeTreeParams params;
  const bool success = nodes::inline_shader_node_tree(*source, *destination, params);
  EXPECT_TRUE(success);
  EXPECT_TRUE(params.r_error_messages.is_empty());
  destination->ensure_topology_cache();
  EXPECT_EQ(destination->nodes_by_type("ShaderNodeTexCoord"_ustr).size(), 1);
  EXPECT_EQ(destination->nodes_by_type("ShaderNodeMath"_ustr).size(), 2);
  EXPECT_EQ(destination->nodes_by_type("ShaderNodeOutputAOV"_ustr).size(), 3);
  node_tree_free_tree(*source);
  node_tree_free_tree(*destination);
  MEM_delete(source);
  MEM_delete(destination);
}

TEST_F(SocketValueVariantTest, AuditedShaderNodeTypesOptedIn)
{
  for (const UString idname : {"ShaderNodeVectorMath"_ustr,      "ShaderNodeMixRGB"_ustr,
                               "ShaderNodeClamp"_ustr,           "ShaderNodeCombineXYZ"_ustr,
                               "ShaderNodeSeparateXYZ"_ustr,     "ShaderNodeRGBToBW"_ustr,
                               "ShaderNodeValue"_ustr,           "ShaderNodeRGB"_ustr,
                               "ShaderNodeEmission"_ustr,        "ShaderNodeBsdfDiffuse"_ustr,
                               "ShaderNodeBsdfTransparent"_ustr, "ShaderNodeGamma"_ustr,
                               "ShaderNodeInvert"_ustr,          "ShaderNodeAddShader"_ustr,
                               "ShaderNodeMixShader"_ustr,       "ShaderNodeBrightContrast"_ustr,
                               "ShaderNodeHueSaturation"_ustr,   "ShaderNodeBlackbody"_ustr,
                               "ShaderNodeWavelength"_ustr,      "ShaderNodeFresnel"_ustr,
                               "ShaderNodeLayerWeight"_ustr,     "ShaderNodeNormal"_ustr,
                               "ShaderNodeWireframe"_ustr,       "ShaderNodeBackground"_ustr,
                               "ShaderNodeHoldout"_ustr,         "ShaderNodeShaderToRGB"_ustr})
  {
    const bke::bNodeType *type = bke::node_type_find(idname);
    ASSERT_NE(type, nullptr) << idname.c_str();
    EXPECT_NE(type->deduplicate_compare, nullptr);
    EXPECT_NE(type->deduplicate_hash, nullptr);
  }
}

TEST_F(SocketValueVariantTest, BackgroundAndHoldoutNodesDeduplicate)
{
  auto test_node_type = [](const UString node_type) {
    bNodeTree *source = node_tree_add_tree(nullptr, "Source", "ShaderNodeTree");
    bNodeTree *destination = node_tree_add_tree(nullptr, "Destination", "ShaderNodeTree");
    bNode *first = node_add_node(nullptr, *source, node_type);
    bNode *second = node_add_node(nullptr, *source, node_type);
    bNode *add_shader = node_add_node(nullptr, *source, "ShaderNodeAddShader"_ustr);
    bNode *output = node_add_node(nullptr, *source, "ShaderNodeOutputMaterial"_ustr);
    node_add_link(
        *source, *first, *first->outputs.first(), *add_shader, *add_shader->inputs.first());
    node_add_link(*source,
                  *second,
                  *second->outputs.first(),
                  *add_shader,
                  *add_shader->inputs.first()->next);
    node_add_link(
        *source, *add_shader, *add_shader->outputs.first(), *output, *output->inputs.first());
    for (bNodeLink &link : source->links) {
      link.flag |= NODE_LINK_VALID;
    }
    nodes::InlineShaderNodeTreeParams params;
    EXPECT_TRUE(nodes::inline_shader_node_tree(*source, *destination, params));
    EXPECT_TRUE(params.r_error_messages.is_empty());
    destination->ensure_topology_cache();
    EXPECT_EQ(destination->nodes_by_type(node_type).size(), 1);
    node_tree_free_tree(*source);
    node_tree_free_tree(*destination);
    MEM_delete(source);
    MEM_delete(destination);
  };

  test_node_type("ShaderNodeBackground"_ustr);
  test_node_type("ShaderNodeHoldout"_ustr);
}

TEST_F(SocketValueVariantTest, ShaderToRGBNodesDeduplicate)
{
  bNodeTree *source = node_tree_add_tree(nullptr, "Source", "ShaderNodeTree");
  bNodeTree *destination = node_tree_add_tree(nullptr, "Destination", "ShaderNodeTree");
  bNode *diffuse = node_add_node(nullptr, *source, "ShaderNodeBsdfDiffuse"_ustr);
  auto add_branch = [&]() {
    bNode *shader_to_rgb = node_add_node(nullptr, *source, "ShaderNodeShaderToRGB"_ustr);
    bNode *output = node_add_node(nullptr, *source, "ShaderNodeOutputAOV"_ustr);
    node_add_link(*source,
                  *diffuse,
                  *diffuse->outputs.first(),
                  *shader_to_rgb,
                  *shader_to_rgb->inputs.first());
    node_add_link(
        *source, *shader_to_rgb, *shader_to_rgb->outputs.first(), *output, *output->inputs.last());
  };
  add_branch();
  add_branch();
  for (bNodeLink &link : source->links) {
    link.flag |= NODE_LINK_VALID;
  }
  nodes::InlineShaderNodeTreeParams params;
  ASSERT_TRUE(nodes::inline_shader_node_tree(*source, *destination, params));
  EXPECT_TRUE(params.r_error_messages.is_empty());
  destination->ensure_topology_cache();
  EXPECT_EQ(destination->nodes_by_type("ShaderNodeBsdfDiffuse"_ustr).size(), 1);
  EXPECT_EQ(destination->nodes_by_type("ShaderNodeShaderToRGB"_ustr).size(), 1);
  EXPECT_EQ(destination->nodes_by_type("ShaderNodeOutputAOV"_ustr).size(), 2);
  node_tree_free_tree(*source);
  node_tree_free_tree(*destination);
  MEM_delete(source);
  MEM_delete(destination);
}

TEST(NodeDeduplicationHash, FloatSocketIgnoresMetadataAndSignedZero)
{
  bNodeSocketValueFloat value_a{};
  bNodeSocketValueFloat value_b{};
  value_a.value = 0.0f;
  value_b.value = -0.0f;
  value_b.min = 10.0f;
  value_b.max = 20.0f;
  bNodeSocket socket_a{};
  bNodeSocket socket_b{};
  socket_a.type = socket_b.type = SOCK_FLOAT;
  socket_a.default_value = &value_a;
  socket_b.default_value = &value_b;
  ASSERT_TRUE(socket_default_value_compare(socket_a, socket_b));
  EXPECT_EQ(socket_default_value_hash(socket_a), socket_default_value_hash(socket_b));
  value_b.value = 1.0f;
  EXPECT_NE(socket_default_value_hash(socket_a), socket_default_value_hash(socket_b));
}

TEST(NodeDeduplicationHash, VectorSocketIgnoresUnusedComponents)
{
  bNodeSocketValueVector value_a{};
  bNodeSocketValueVector value_b{};
  value_a.dimensions = value_b.dimensions = 2;
  value_b.value[0] = -0.0f;
  value_b.value[2] = 42.0f;
  bNodeSocket socket_a{};
  bNodeSocket socket_b{};
  socket_a.type = socket_b.type = SOCK_VECTOR;
  socket_a.default_value = &value_a;
  socket_b.default_value = &value_b;
  ASSERT_TRUE(socket_default_value_compare(socket_a, socket_b));
  EXPECT_EQ(socket_default_value_hash(socket_a), socket_default_value_hash(socket_b));
  value_b.dimensions = 3;
  EXPECT_NE(socket_default_value_hash(socket_a), socket_default_value_hash(socket_b));
}

TEST(NodeDeduplicationHash, StorageUsesContentsNotAllocationAddress)
{
  bNode node_a{};
  bNode node_b{};
  node_a.storage = MEM_new<NodeInputInt>(__func__);
  node_b.storage = MEM_new<NodeInputInt>(__func__);
  static_cast<NodeInputInt *>(node_a.storage)->integer = 42;
  static_cast<NodeInputInt *>(node_b.storage)->integer = 42;
  ASSERT_TRUE(node_storage_compare(node_a, node_b));
  EXPECT_EQ(node_storage_hash(node_a), node_storage_hash(node_b));
  static_cast<NodeInputInt *>(node_b.storage)->integer = 43;
  EXPECT_NE(node_storage_hash(node_a), node_storage_hash(node_b));
  MEM_delete(static_cast<NodeInputInt *>(node_a.storage));
  MEM_delete(static_cast<NodeInputInt *>(node_b.storage));
}

TEST(NodeDeduplicationHash, PropertiesIgnoreGroupOrderAndRootName)
{
  auto properties_a = idprop::create_group("First");
  auto properties_b = idprop::create_group("Second");
  IDP_AddToGroup(properties_a.get(), idprop::create("Float", 0.0f).release());
  IDP_AddToGroup(properties_a.get(), idprop::create("Int", 42).release());
  IDP_AddToGroup(properties_b.get(), idprop::create("Int", 42).release());
  IDP_AddToGroup(properties_b.get(), idprop::create("Float", -0.0f).release());
  bNode node_a{};
  bNode node_b{};
  node_a.prop = properties_a.get();
  node_b.prop = properties_b.get();
  ASSERT_TRUE(node_compare_shallow(node_a, node_b));
  EXPECT_EQ(node_hash_shallow(node_a), node_hash_shallow(node_b));
  node_b.custom1 = 1;
  EXPECT_NE(node_hash_shallow(node_a), node_hash_shallow(node_b));
}

}  // namespace blender::bke::tests
