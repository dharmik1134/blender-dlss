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
#include "DNA_node_types.h"

#include "BLI_listbase.hh"
#include "BLI_string.hh"
#include "BLI_sys_types.hh"

#include "BKE_main.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"

#include "readfile.hh"

#include "versioning_common.hh"

// #include "CLG_log.h"

namespace blender {

// static CLG_LogRef LOG = {"blend.doversion"};

/**
 * Insert an implicit conversion node with the type of the given socket on the link, between the
 * link and the socket. The link's implicit conversion then happens on the other side of the new
 * node.
 */
static void insert_implicit_conversion_on_link(bNodeTree &tree,
                                               bNodeLink &link,
                                               const bNodeSocket &socket)
{
  bNode &conversion = version_node_add_empty(tree, "NodeImplicitConversion");
  auto *storage = MEM_new<NodeImplicitConversion>(__func__);
  STRNCPY(storage->type_idname, socket.idname);
  conversion.storage = storage;
  bNodeSocket &input = version_node_add_socket(tree, conversion, SOCK_IN, socket.idname, "Value");
  bNodeSocket &output = version_node_add_socket(
      tree, conversion, SOCK_OUT, socket.idname, "Value");
  conversion.flag |= NODE_COLLAPSED;

  bNode &from_node = *link.fromnode;
  bNode &to_node = *link.tonode;
  conversion.parent = socket.is_input() ? to_node.parent : from_node.parent;
  conversion.location[0] = (from_node.location[0] + to_node.location[0]) / 2.0f;
  conversion.location[1] = (from_node.location[1] + to_node.location[1]) / 2.0f;

  bNodeSocket &to_socket = *link.tosock;
  link.tonode = &conversion;
  link.tosock = &input;
  version_node_add_link(tree, conversion, output, to_node, to_socket);
}

/**
 * The capture attribute node's item types are inferred from links now, and the attribute is
 * captured with the type of the value passed into the node. Previously, the type was set
 * explicitly, and links of other types were converted implicitly. To keep the same types, insert
 * implicit conversion nodes where the linked type is different.
 */
static void version_capture_attribute_dynamic_types(bNodeTree &tree)
{
  const auto version_input = [&](bNodeSocket &input) {
    Vector<bNodeLink *> links_to_version;
    for (bNodeLink &link : tree.links) {
      if (link.tosock == &input && !(link.flag & NODE_LINK_MUTED) &&
          link.fromsock->type != input.type)
      {
        links_to_version.append(&link);
      }
    }
    for (bNodeLink *link : links_to_version) {
      insert_implicit_conversion_on_link(tree, *link, input);
    }
  };
  /* When the input isn't linked, the type is inferred from the outputs. */
  const auto version_output = [&](const bNodeSocket &input, bNodeSocket &output) {
    for (bNodeLink &link : tree.links) {
      if (link.tosock == &input && !(link.flag & NODE_LINK_MUTED)) {
        return;
      }
    }
    Vector<bNodeLink *> links_to_version;
    for (bNodeLink &link : tree.links) {
      if (link.fromsock == &output && !(link.flag & NODE_LINK_MUTED) &&
          !ELEM(link.tosock->type, SOCK_DYNAMIC, SOCK_CUSTOM, output.type))
      {
        links_to_version.append(&link);
      }
    }
    for (bNodeLink *link : links_to_version) {
      insert_implicit_conversion_on_link(tree, *link, output);
    }
  };

  /* Nodes are added while iterating. */
  Vector<bNode *> nodes;
  for (bNode &node : tree.nodes) {
    nodes.append(&node);
  }
  for (bNode *node : nodes) {
    if (STREQ(node->idname, "GeometryNodeCaptureAttribute")) {
      if (!node->storage) {
        continue;
      }
      const auto &storage = *static_cast<const NodeGeometryAttributeCapture *>(node->storage);
      for (const NodeGeometryAttributeCaptureItem &item :
           Span(storage.capture_items, storage.capture_items_num))
      {
        /* See #CaptureAttributeItemsAccessor. */
        const std::string suffix = item.identifier == 0 ? "" :
                                                          "_" + std::to_string(item.identifier);
        bNodeSocket *input = bke::node_find_socket(*node, SOCK_IN, UString("Value" + suffix));
        bNodeSocket *output = bke::node_find_socket(
            *node, SOCK_OUT, UString("Attribute" + suffix));
        if (!input || !output) {
          continue;
        }
        version_input(*input);
        version_output(*input, *output);
      }
    }
  }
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

  /* Default initialize proxy options.*/
  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 4)) {
    for (Scene &scene : bmain->scenes) {
      scene.r.compositor_proxy_preview_scale = 50;
    }
  }

  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 7)) {
    for (bNodeTree &tree : bmain->nodetrees) {
      if (tree.type == NTREE_GEOMETRY) {
        version_capture_attribute_dynamic_types(tree);
      }
    }
  }

  /**
   * Always bump subversion in BKE_blender_version.h when adding versioning
   * code here, and wrap it inside a MAIN_VERSION_FILE_ATLEAST check.
   *
   * \note Keep this message at the bottom of the function.
   */
}

}  // namespace blender
