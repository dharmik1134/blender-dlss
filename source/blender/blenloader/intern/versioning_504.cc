/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup blenloader
 */

#define DNA_DEPRECATED_ALLOW

#include "DNA_ID.h"
#include "DNA_brush_types.h"
#include "DNA_mesh_types.h"

#include "BLI_listbase.hh"
#include "BLI_sys_types.hh"

#include "BKE_main.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"

#include "readfile.hh"

#include "versioning_common.hh"

// #include "CLG_log.h"

namespace blender {

// static CLG_LogRef LOG = {"blend.doversion"};

static bool version_socket_is_linked(const bNodeTree &ntree, const bNodeSocket &socket)
{
  for (const bNodeLink &link : ntree.links) {
    if (link.fromsock == &socket) {
      return true;
    }
  }
  return false;
}

/**
 * Insert a "Get List Item" node after the "Index" output of an "Index of Nearest" node, which
 * became a list of the nearest indices instead of a single index.
 */
static bool version_index_of_nearest_index_output(bNodeTree &ntree,
                                                  bNode &node,
                                                  bNodeSocket &index_output)
{
  if (!version_socket_is_linked(ntree, index_output)) {
    return false;
  }

  bNode &get_item = version_node_add_empty(ntree, "GeometryNodeListGetItem");
  get_item.parent = node.parent;
  get_item.location[0] = node.location[0] + 10.0f;
  get_item.location[1] = node.location[1];
  NodeGeometryListGetItem *storage = MEM_new<NodeGeometryListGetItem>(__func__);
  storage->socket_type = SOCK_INT;
  storage->structure_type = NodeSocketInterfaceStructureType::Auto;
  get_item.storage = storage;

  bNodeSocket &list_input = version_node_add_socket(
      ntree, get_item, SOCK_IN, "NodeSocketInt", "List");
  bNodeSocket &index_input = version_node_add_socket(
      ntree, get_item, SOCK_IN, "NodeSocketInt", "Index");
  bNodeSocket &value_output = version_node_add_socket(
      ntree, get_item, SOCK_OUT, "NodeSocketInt", "Value");
  index_input.default_value_typed<bNodeSocketValueInt>()->value = 0;

  for (bNodeLink &link : ntree.links.items_reversed_mutable()) {
    if (link.fromsock == &index_output && link.tonode != &get_item) {
      version_node_add_link(ntree, get_item, value_output, *link.tonode, *link.tosock);
      bke::node_remove_link(&ntree, link);
    }
  }
  version_node_add_link(ntree, node, index_output, get_item, list_input);
  return true;
}

/**
 * The "Has Neighbor" output of the "Index of Nearest" node was removed, because it is the same as
 * checking whether the list of nearest indices is empty. Insert the nodes that do that check.
 */
static bool version_index_of_nearest_has_neighbor_output(bNodeTree &ntree,
                                                         bNode &node,
                                                         bNodeSocket &index_output)
{
  bNodeSocket *has_neighbor_output = bke::node_find_socket(node, SOCK_OUT, "Has Neighbor"_ustr);
  if (!has_neighbor_output) {
    return false;
  }
  if (!version_socket_is_linked(ntree, *has_neighbor_output)) {
    return false;
  }

  bNode &length = version_node_add_empty(ntree, "GeometryNodeListLength");
  length.parent = node.parent;
  length.location[0] = node.location[0] + 20.0f;
  length.location[1] = node.location[1];
  length.custom1 = SOCK_INT;
  bNodeSocket &length_input = version_node_add_socket(
      ntree, length, SOCK_IN, "NodeSocketInt", "List");
  bNodeSocket &length_output = version_node_add_socket(
      ntree, length, SOCK_OUT, "NodeSocketInt", "Length");

  bNode &compare = version_node_add_empty(ntree, "FunctionNodeCompare");
  compare.parent = node.parent;
  compare.location[0] = node.location[0] + 30.0f;
  compare.location[1] = node.location[1];
  NodeFunctionCompare *storage = MEM_new<NodeFunctionCompare>(__func__);
  storage->operation = NODE_COMPARE_GREATER_THAN;
  storage->mode = NODE_COMPARE_MODE_ELEMENT;
  storage->data_type = SOCK_INT;
  compare.storage = storage;
  bNodeSocket &compare_a = version_node_add_socket(ntree, compare, SOCK_IN, "NodeSocketInt", "A");
  bNodeSocket &compare_b = version_node_add_socket(ntree, compare, SOCK_IN, "NodeSocketInt", "B");
  bNodeSocket &compare_output = version_node_add_socket(
      ntree, compare, SOCK_OUT, "NodeSocketBool", "Result");
  compare_b.default_value_typed<bNodeSocketValueInt>()->value = 0;

  for (bNodeLink &link : ntree.links.items_reversed_mutable()) {
    if (link.fromsock == has_neighbor_output) {
      version_node_add_link(ntree, compare, compare_output, *link.tonode, *link.tosock);
      bke::node_remove_link(&ntree, link);
    }
  }
  version_node_add_link(ntree, node, index_output, length, length_input);
  version_node_add_link(ntree, length, length_output, compare, compare_a);
  return true;
}

static bool version_index_of_nearest_list_output(bNodeTree &ntree, bNode &node)
{
  bNodeSocket *index_output = bke::node_find_socket(node, SOCK_OUT, "Index"_ustr);
  if (!index_output) {
    return false;
  }
  /* The "Index" output has to be handled first, because the nodes added for "Has Neighbor" are
   * linked to it and must not be rewired again. */
  bool changed = version_index_of_nearest_index_output(ntree, node, *index_output);
  changed |= version_index_of_nearest_has_neighbor_output(ntree, node, *index_output);
  return changed;
}

void do_versions_after_linking_504(FileData * /*fd*/, Main * /*bmain*/)
{
  /**
   * Always bump subversion in BKE_blender_version.h when adding versioning
   * code here, and wrap it inside a MAIN_VERSION_FILE_ATLEAST check.
   *
   * \note Keep this message at the bottom of the function.
   */
}

void blo_do_versions_504(FileData * /*fd*/, Library * /*lib*/, Main *bmain)
{
  /* Disable "Set Background Value" input to keep old behavior of Deactivate Voxels node. */
  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 1)) {
    for (bNodeTree &tree : bmain->nodetrees) {
      if (tree.type != NTREE_GEOMETRY) {
        continue;
      }
      for (bNode &node : tree.nodes) {
        if (STREQ(node.idname, "GeometryNodeGridDeactivateVoxels")) {
          if (!bke::node_find_socket(node, SOCK_IN, "Set Background Value"_ustr)) {
            bNodeSocket &input = version_node_add_socket(
                tree, node, SOCK_IN, "NodeSocketBool", "Set Background Value");
            input.default_value_typed<bNodeSocketValueBoolean>()->value = false;
          }
        }
      }
    }
  }

  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 2)) {
    for (Mesh &mesh : bmain->meshes) {
      if (mesh.radial_symmetry[0] > 1 || mesh.radial_symmetry[1] > 1 ||
          mesh.radial_symmetry[2] > 1)
      {
        mesh.symmetry |= ME_SYMMETRY_RADIAL;
      }
    }
  }

  /* Tip roundness was added to many brush types in 5.4. Some brushes of these types
   * saved before this change stored a meaningless tip_roundness.*/
  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 3)) {
    for (Brush &brush : bmain->brushes) {
      if (!(brush.ob_mode & OB_MODE_SCULPT)) {
        continue;
      }
      if (ELEM(brush.sculpt_brush_type,
               SCULPT_BRUSH_TYPE_BLOB,
               SCULPT_BRUSH_TYPE_CLAY,
               SCULPT_BRUSH_TYPE_CREASE,
               SCULPT_BRUSH_TYPE_DRAW,
               SCULPT_BRUSH_TYPE_DRAW_SHARP,
               SCULPT_BRUSH_TYPE_GRAB,
               SCULPT_BRUSH_TYPE_INFLATE,
               SCULPT_BRUSH_TYPE_LAYER,
               SCULPT_BRUSH_TYPE_NUDGE,
               SCULPT_BRUSH_TYPE_PINCH,
               SCULPT_BRUSH_TYPE_PLANE,
               SCULPT_BRUSH_TYPE_SCENE_PROJECT,
               SCULPT_BRUSH_TYPE_SLIDE_RELAX,
               SCULPT_BRUSH_TYPE_SMOOTH,
               SCULPT_BRUSH_TYPE_THUMB))
      {
        brush.tip_roundness = 1.0f;
        brush.tip_scale_x = 1.0f;
      }
    }
  }

  /* This has to run before lib-linking, because that removes the sockets which no longer exist in
   * the node declaration, together with their links. */
  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 4)) {
    /* The "Index" output of the "Index of Nearest" node outputs a list of the "Count" nearest
     * elements now instead of just the single nearest one, and the "Has Neighbor" output was
     * removed because it is the same as that list not being empty. Insert the nodes that keep the
     * old behavior. */
    FOREACH_NODETREE_BEGIN (bmain, node_tree, id) {
      if (node_tree->type != NTREE_GEOMETRY) {
        continue;
      }
      for (bNode *node : Vector<bNode *>(node_tree->all_nodes())) {
        if (STREQ(node->idname, "GeometryNodeIndexOfNearest")) {
          version_index_of_nearest_list_output(*node_tree, *node);
        }
      }
    }
    FOREACH_NODETREE_END;
  }

  /**
   * Always bump subversion in BKE_blender_version.h when adding versioning
   * code here, and wrap it inside a MAIN_VERSION_FILE_ATLEAST check.
   *
   * \note Keep this message at the bottom of the function.
   */
}

}  // namespace blender
