/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

#include <cstdint>
#include <string>

#include "BLI_map.hh"
#include "BLI_math_matrix_types.hh"
#include "BLI_set.hh"
#include "BLI_string_ref.hh"
#include "BLI_utility_mixins.hh"
#include "BLI_vector.hh"
#include "IO_abstract_hierarchy_iterator.h"
#include "IO_fbx.hh"
#include "ufbx_write.h"

#include "fbx_export_mesh.hh"

namespace blender {
struct Bone;
struct Image;
struct Key;
}  // namespace blender

namespace blender::io::fbx {

struct FbxExportBone {
  const Bone *bone;
  ufbxw_node node;
};

struct FbxExportNode {
  Object *object = nullptr; /* Original object, also for instances. */
  /* Evaluated mesh shown by a geometry instance instead of the object's own data. */
  const Mesh *instance_mesh = nullptr;
  std::string name;
  int64_t parent_index = -1; /* Index into FbxExportContext::nodes, or -1 for roots. */
  bool export_data = false;
  float4x4 matrix_world = float4x4::identity();
  ufbxw_node fnode = {};
  Vector<int64_t> skin_armatures; /* Indices into FbxExportContext::nodes. */
};

struct FbxExportContext : NonCopyable, NonMovable {
  Main *bmain;
  Depsgraph *depsgraph;
  const FBXExportParams &params;
  ufbxw_scene *fbx;

  /* Rotation from Blender space to the exported axes, and with the global scale applied. */
  float3x3 axis_rotation = float3x3::identity();
  float4x4 axis_conversion = float4x4::identity();
  /* Right-multiplied to node world matrices in exported space. With Bake Axis Conversion this
   * keeps the conversion out of node local spaces, so that it ends up baked into the node data. */
  float4x4 node_frame = float4x4::identity();
  float4x4 node_frame_inv = float4x4::identity();
  /* Same for camera and light nodes, which keep the FBX conventions of their attributes. */
  float4x4 attribute_frame = float4x4::identity();
  Vector<FbxExportNode> nodes;
  Map<ObjectIdentifier, int64_t> node_indices;

  /* Armature index in nodes -> map from bone names to exported bones. */
  Map<int64_t, Map<StringRef, FbxExportBone>> armature_bones;

  /* Object index in nodes -> exported camera attribute. */
  Map<int64_t, ufbxw_camera> cameras;

  /* Original shape key datablock -> blend channels written for its meshes. */
  Map<const Key *, Vector<FbxExportShape>> shape_channels;

  Map<const Image *, ufbxw_video> image_videos;
  /* Pending texture copies, as pairs of absolute source and destination paths. */
  Set<std::pair<std::string, std::string>> texture_copies;
  /* Reserved destination filenames (lowercase) mapped to absolute source paths. */
  Map<std::string, std::string> texture_copy_sources;
  FbxExportContext(Main *bmain, Depsgraph *depsgraph, const FBXExportParams &params);
  ~FbxExportContext();
  Object *get_evaluated_object(int64_t node_index) const;
};

}  // namespace blender::io::fbx
