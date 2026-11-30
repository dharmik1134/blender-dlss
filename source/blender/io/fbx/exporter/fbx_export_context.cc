/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#include "fbx_export_context.hh"
#include "fbx_export_transform.hh"

#include "BLI_math_matrix.hh"
#include "DEG_depsgraph_query.hh"

namespace blender::io::fbx {

FbxExportContext::FbxExportContext(Main *bmain,
                                   Depsgraph *depsgraph,
                                   const FBXExportParams &params)
    : bmain(bmain), depsgraph(depsgraph), params(params)
{
  this->axis_rotation = export_axis_rotation(params);
  const float scale = params.global_scale;
  this->axis_conversion = math::from_scale<float4x4>(float3(scale)) *
                          float4x4(this->axis_rotation);
  if (params.bake_axis_conversion) {
    this->node_frame = math::invert(this->axis_conversion);
    this->node_frame_inv = this->axis_conversion;
    this->attribute_frame = math::from_scale<float4x4>(float3(1.0f / scale));
  }
  this->geometry_transform = {scale * this->axis_rotation, this->axis_rotation};
  ufbxw_scene_opts options = {};
  options.no_default_anim_stack = !params.export_animation ||
                                  params.animation_mode == eFBXAnimationMode::Actions;
  options.no_default_anim_layer = options.no_default_anim_stack;
  this->fbx = ufbxw_create_scene(&options);
}

FbxExportContext::~FbxExportContext()
{
  if (this->fbx) {
    ufbxw_free_scene(this->fbx);
  }
}

Object *FbxExportContext::get_evaluated_object(int64_t node_index) const
{
  return DEG_get_evaluated(this->depsgraph, this->nodes[node_index].object);
}

}  // namespace blender::io::fbx
