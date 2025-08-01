/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#include "fbx_export.hh"

#include "BKE_blender_version.h"
#include "BKE_context.hh"
#include "BKE_lib_id.hh"
#include "BKE_mesh_types.hh"
#include "BKE_object.hh"
#include "BKE_report.hh"
#include "BKE_scene.hh"

#include "BLI_color.hh"
#include "BLI_map.hh"
#include "BLI_math_matrix.hh"
#include "BLI_set.hh"

#include "DNA_collection_types.h"
#include "DEG_depsgraph.hh"
#include "DEG_depsgraph_query.hh"
#include "DNA_layer_types.h"
#include "DNA_mesh_types.h"

#include "ED_object.hh"

#include "IO_fbx.hh"

#include "ufbx.h"  //@TODO: ufbx_write.h needs ufbx_assert from it currently
extern "C" {
#include "ufbx_write.h"
}

namespace blender::io::fbx {

static Depsgraph *create_export_depsgraph(Main *bmain,
                                          Scene *scene,
                                          ViewLayer *view_layer,
                                          const FBXExportParams &params)
{
  Depsgraph *deg = DEG_graph_new(bmain, scene, view_layer, params.evaluation_mode);
  if (params.collection[0]) {
    Collection *collection = reinterpret_cast<Collection *>(
        BKE_libblock_find_name(bmain, ID_GR, params.collection));
    if (!collection) {
      BKE_reportf(params.reports,
                  RPT_ERROR,
                  "FBX Export: Unable to find collection '%s'",
                  params.collection);
      DEG_graph_free(deg);
      return nullptr;
    }
    DEG_graph_build_from_collection(deg, collection);
  }
  else if (params.visible_objects_only) {
    DEG_graph_build_from_view_layer(deg);
  }
  else {
    DEG_graph_build_for_all_objects(deg);
  }
  return deg;
}

static ufbxw_vec3_buffer float3_span_to_vec3_buffer(ufbxw_scene *fscene, const Span<float3> input)
{
  ufbxw_vec3_buffer buffer = ufbxw_create_vec3_buffer(fscene, input.size());
  //@TODO this is needed or otherwise buffer gets double deleted (once from save, once
  // from scene free)
  ufbxw_retain_buffer(fscene, buffer.id);
  ufbxw_vec3_list dst = ufbxw_edit_vec3_buffer(fscene, buffer);
  for (int64_t i : input.index_range()) {
    dst.data[i].x = input[i].x;
    dst.data[i].y = input[i].y;
    dst.data[i].z = input[i].z;
  }
  return buffer;
}

static ufbxw_vec4_buffer color_span_to_vec4_buffer(ufbxw_scene *fscene,
                                                   const VArraySpan<ColorGeometry4f> &input,
                                                   bool make_srgb)
{
  ufbxw_vec4_buffer buffer = ufbxw_create_vec4_buffer(fscene, input.size());
  //@TODO this is needed or otherwise buffer gets double deleted (once from save, once
  // from scene free)
  ufbxw_retain_buffer(fscene, buffer.id);
  ufbxw_vec4_list dst = ufbxw_edit_vec4_buffer(fscene, buffer);
  for (int64_t i : input.index_range()) {
    float4 color(input[i]);
    if (make_srgb) {
      linearrgb_to_srgb_v4(color, color);
    }
    dst.data[i] = {color.x, color.y, color.z, color.w};
  }
  return buffer;
}

struct FbxExportContext {
  Map<const Mesh *, ufbxw_mesh> meshes;
  /* Objects skipped from export; only include as empties if needed for hierarchy. */
  Set<const Object *> weak_export;
};

static ufbxw_mesh create_export_mesh(ufbxw_scene *fscene,
                                     const Mesh *mesh,
                                     const FBXExportParams &params)
{
  ufbxw_mesh fmesh = ufbxw_create_mesh(fscene);
  ufbxw_set_name(fscene, fmesh.id, BKE_id_name(mesh->id));

  const Span<float3> positions = mesh->vert_positions();
  const Span<int> corners = mesh->corner_verts();
  const Span<int> face_offsets = mesh->face_offsets();

  ufbxw_vec3_buffer vertex_buffer = float3_span_to_vec3_buffer(fscene, positions);
  ufbxw_mesh_set_vertices(fscene, fmesh, vertex_buffer);

  const bke::MeshNormalDomain normals_domain = mesh->normals_domain();
  /* Note: only use point or corner normals; not many other software understands
   * "by polygon" normals mapping (#117470). */
  const bool use_corner_normals = normals_domain != bke::MeshNormalDomain::Point;
  const Span<float3> normals = use_corner_normals ? mesh->corner_normals() : mesh->vert_normals();
  ufbxw_vec3_buffer normals_buffer = float3_span_to_vec3_buffer(fscene, normals);
  ufbxw_mesh_set_normals(fscene,
                         fmesh,
                         normals_buffer,
                         use_corner_normals ? UFBXW_ATTRIBUTE_MAPPING_POLYGON_VERTEX :
                                              UFBXW_ATTRIBUTE_MAPPING_VERTEX);
  //@TODO: Python exorter was de-duplicating corner normals via NormalsIndex

  ufbxw_int_buffer indices_buf = ufbxw_view_int_array(fscene, corners.data(), corners.size());
  ufbxw_int_buffer offsets_buf = ufbxw_view_int_array(
      fscene, face_offsets.data(), face_offsets.size());
  ufbxw_mesh_set_polygons(fscene, fmesh, indices_buf, offsets_buf);

  //@TODO: Edges
  //@TODO: LayerElementSmoothing non-normals (face / smooth group) options
  //@TODO: LayerElementEdgeCrease for subdivision
  //@TODO: LayerElementTangent / LayerElementBinormal when use_tspace

  /* Attributes */
  Vector<ufbxw_vec4_buffer> color_buffers;
  Vector<StringRefNull> color_names;
  const bke::AttributeAccessor attributes = mesh->attributes();
  attributes.foreach_attribute([&](const bke::AttributeIter &iter) {
    if (iter.name[0] == '.' || iter.domain == bke::AttrDomain::Edge ||
        ELEM(iter.name,
             "position",
             "material_index",
             "velocity",
             "crease_vert",
             "custom_normal",
             "sharp_face"))
    {
      return;
    }
    if (iter.domain == bke::AttrDomain::Corner && iter.data_type == bke::AttrType::Float2) {
      /* UV coordinate. */
      //@TODO: UVs. Python did (u, v, vertex index) triplets for deduplication,
      // since same UV coordinate that belongs to different islands needs to
      // be unique for FBX. LayerElementUV.
    }
    else if (ELEM(iter.data_type, bke::AttrType::ColorFloat, bke::AttrType::ColorByte) &&
             params.vertex_colors != eFBXVertexColorMode::None)
    {
      /* Vertex color: always emit them at face corners, since ByVertex is not
       * properly understood by some software. */
      const VArraySpan attr_data = *iter.get<ColorGeometry4f>(bke::AttrDomain::Corner);
      if (attr_data.is_empty()) {
        return;
      }
      ufbxw_vec4_buffer color_buf = color_span_to_vec4_buffer(
          fscene, attr_data, params.vertex_colors == eFBXVertexColorMode::sRGB);
      if (iter.name == StringRef(mesh->active_color_attribute)) {
        /* Make active color always be exported first, since some
         * software only takes in the first vertex color. */
        color_buffers.prepend(color_buf);
        color_names.prepend(iter.name);
      }
      else {
        color_buffers.append(color_buf);
        color_names.append(iter.name);
      }
    }
  });
  for (int i = 0; i < color_buffers.size(); i++) {
    ufbxw_mesh_set_colors(
        fscene, fmesh, i, color_buffers[i], UFBXW_ATTRIBUTE_MAPPING_POLYGON_VERTEX);
    ufbxw_mesh_set_attribute_name(
        fscene, fmesh, UFBXW_MESH_ATTRIBUTE_COLOR, i, color_names[i].c_str());
  }

  //@TODO: face materials LayerElementMaterial
  //@TODO: shape keys

  return fmesh;
}

void exporter_main(bContext *C, const FBXExportParams &params)
{
  ed::object::mode_set(C, OB_MODE_OBJECT);

  Main *bmain = CTX_data_main(C);
  ViewLayer *view_layer = CTX_data_view_layer(C);
  Scene *scene = CTX_data_scene(C);

  Depsgraph *depsgraph = create_export_depsgraph(bmain, scene, view_layer, params);
  if (!depsgraph) {
    return;
  }
  scene = DEG_get_input_scene(depsgraph);
  bmain = DEG_get_bmain(depsgraph);
  BKE_scene_graph_update_tagged(depsgraph, bmain);

  ufbxw_scene_opts scene_opts = {};
  ufbxw_scene *fscene = ufbxw_create_scene(&scene_opts);
  FbxExportContext ctx;

  //@TODO: maybe change all of this to AbstractHierarchyIterator?
  DEGObjectIterSettings deg_iter_settings{};
  deg_iter_settings.depsgraph = depsgraph;
  deg_iter_settings.flags = DEG_ITER_OBJECT_FLAG_LINKED_DIRECTLY |
                            DEG_ITER_OBJECT_FLAG_LINKED_VIA_SET | DEG_ITER_OBJECT_FLAG_VISIBLE |
                            DEG_ITER_OBJECT_FLAG_DUPLI;
  DEG_OBJECT_ITER_BEGIN (&deg_iter_settings, object) {

    if (params.selected_objects_only && (object->base_flag & BASE_SELECTED) == 0) {
      ctx.weak_export.add(object);
    }
    if (params.visible_objects_only) {
      //@TODO: handle duplicated objects?
      const int visibility = BKE_object_visibility(object, params.evaluation_mode);
      if ((visibility & OB_VISIBLE_SELF) == 0) {
        ctx.weak_export.add(object);
      }
    }

    switch (object->type) {
      case OB_MESH: {
        Object *obj_eval = DEG_get_evaluated(depsgraph, object);
        const Mesh *mesh = BKE_object_get_evaluated_mesh(
            obj_eval);  //@TODO: BKE_object_get_pre_modified_mesh when !apply_modifiers

        ufbxw_mesh fmesh = ctx.meshes.lookup_or_add_cb(
            mesh, [&]() { return create_export_mesh(fscene, mesh, params); });

        ufbxw_node fnode = ufbxw_create_node(fscene);
        ufbxw_set_name(fscene, fnode.id, BKE_id_name(object->id));

        const float3 pos(object->loc);
        float3x3 rotmat;
        BKE_object_rot_to_mat3(obj_eval, rotmat.ptr(), true);
        const float3 euler = float3(math::to_euler(rotmat));
        const float3 scale(object->scale);

        ufbxw_node_set_translation(fscene, fnode, {pos.x, pos.y, pos.z});
        ufbxw_node_set_rotation(fscene, fnode, {euler.x, euler.y, euler.z});
        ufbxw_node_set_scaling(fscene, fnode, {scale.x, scale.y, scale.z});
        ufbxw_mesh_add_instance(fscene, fmesh, fnode);
      } break;
      default:
        break;
    }
  }
  DEG_OBJECT_ITER_END;

  ufbxw_save_info save_info = {};
  save_info.document_url = ufbxw_str(params.filepath);
  save_info.application_name = ufbxw_str("Blender (experimental FBX IO)");
  save_info.application_vendor = ufbxw_str("Blender Foundation");
  save_info.application_version = ufbxw_str(BKE_blender_version_string_compact());
  ufbxw_set_save_info(fscene, &save_info);

  ufbxw_prepare_scene(fscene, nullptr);
  ufbxw_validate_scene(fscene);

  ufbxw_save_opts save_opts = {};
  save_opts.ascii = params.ascii_format;
  save_opts.debug_comments = params.ascii_format;

  ufbxw_error error;
  ufbxw_save_file(fscene, params.filepath, &save_opts, &error);

  ufbxw_free_scene(fscene);

  DEG_graph_free(depsgraph);
}

}  // namespace blender::io::fbx
