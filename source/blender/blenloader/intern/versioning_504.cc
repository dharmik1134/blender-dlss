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
#include "BLI_string_utf8.hh"
#include "BLI_sys_types.hh"

#include "BKE_main.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"

#include "readfile.hh"

#include "versioning_common.hh"

// #include "CLG_log.h"

namespace blender {
static void do_version_shader_node_attribute_string_sock(bNodeTree &ntree, bNode &node)
{
  if (blender::bke::node_find_socket(node, SOCK_IN, "Name"_ustr)) {
    return;
  }
  auto &storage = *static_cast<NodeShaderAttribute *>(node.storage);
  bNodeSocket &socket = version_node_add_socket(ntree, node, SOCK_IN, "NodeSocketString", "Name");
  bNodeSocketValueString *socket_value = socket.default_value_typed<bNodeSocketValueString>();
  BLI_strncpy_utf8(socket_value->value, storage.name, sizeof(socket_value->value));
}

static void do_version_shader_node_normal_map_string_sock(bNodeTree &ntree, bNode &node)
{
  if (blender::bke::node_find_socket(node, SOCK_IN, "UV Map"_ustr)) {
    return;
  }
  auto &storage = *static_cast<NodeShaderNormalMap *>(node.storage);
  bNodeSocket &socket = version_node_add_socket(
      ntree, node, SOCK_IN, "NodeSocketString", "UV Map");
  bNodeSocketValueString *socket_value = socket.default_value_typed<bNodeSocketValueString>();
  BLI_strncpy_utf8(socket_value->value, storage.uv_map, sizeof(socket_value->value));
}

static void do_version_shader_node_color_attribute_string_sock(bNodeTree &ntree, bNode &node)
{
  if (blender::bke::node_find_socket(node, SOCK_IN, "UV Map"_ustr)) {
    return;
  }
  auto &storage = *static_cast<NodeShaderVertexColor *>(node.storage);
  bNodeSocket &socket = version_node_add_socket(
      ntree, node, SOCK_IN, "NodeSocketString", "Color Attribute");
  bNodeSocketValueString *socket_value = socket.default_value_typed<bNodeSocketValueString>();
  BLI_strncpy_utf8(socket_value->value, storage.layer_name, sizeof(socket_value->value));
}

static void do_version_shader_node_tangent_string_sock(bNodeTree &ntree, bNode &node)
{
  if (blender::bke::node_find_socket(node, SOCK_IN, "UV Map"_ustr)) {
    return;
  }
  auto &storage = *static_cast<NodeShaderTangent *>(node.storage);
  bNodeSocket &socket = version_node_add_socket(
      ntree, node, SOCK_IN, "NodeSocketString", "UV Map");
  bNodeSocketValueString *socket_value = socket.default_value_typed<bNodeSocketValueString>();
  BLI_strncpy_utf8(socket_value->value, storage.uv_map, sizeof(socket_value->value));
}

static void do_version_shader_node_uv_map_string_sock(bNodeTree &ntree, bNode &node)
{
  if (blender::bke::node_find_socket(node, SOCK_IN, "UV Map"_ustr)) {
    return;
  }
  auto &storage = *static_cast<NodeShaderUVMap *>(node.storage);
  bNodeSocket &socket = version_node_add_socket(
      ntree, node, SOCK_IN, "NodeSocketString", "UV Map");
  bNodeSocketValueString *socket_value = socket.default_value_typed<bNodeSocketValueString>();
  BLI_strncpy_utf8(socket_value->value, storage.uv_map, sizeof(socket_value->value));
}

// static CLG_LogRef LOG = {"blend.doversion"};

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

  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 4)) {
    FOREACH_NODETREE_BEGIN (bmain, node_tree, id_owner) {
      for (bNode &node : node_tree->nodes) {
        if (STREQ(node.idname, "ShaderNodeAttribute")) {
          do_version_shader_node_attribute_string_sock(*node_tree, node);
        }
        if (STREQ(node.idname, "ShaderNodeNormalMap")) {
          do_version_shader_node_normal_map_string_sock(*node_tree, node);
        }
        if (STREQ(node.idname, "ShaderNodeTangent")) {
          do_version_shader_node_tangent_string_sock(*node_tree, node);
        }
        if (STREQ(node.idname, "ShaderNodeUVMap")) {
          do_version_shader_node_uv_map_string_sock(*node_tree, node);
        }
        if (STREQ(node.idname, "ShaderNodeVertexColor")) {
          do_version_shader_node_color_attribute_string_sock(*node_tree, node);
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
