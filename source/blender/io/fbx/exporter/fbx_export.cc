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
#include "BKE_scene.hh"

#include "DEG_depsgraph.hh"
#include "DEG_depsgraph_query.hh"
#include "DNA_mesh_types.h"

#include "DNA_collection_types.h"

#include "IO_fbx.hh"

#include "ufbx.h"  //@TODO: ufbx_write.h needs ufbx_assert from it currently
extern "C" {
#include "ufbx_write.h"
}

namespace blender::io::fbx {

static Depsgraph *create_export_depsgraph(Main *bmain, Scene *scene, ViewLayer *view_layer)
{
  Depsgraph *deg = DEG_graph_new(bmain, scene, view_layer, DAG_EVAL_VIEWPORT /* @TODO */);
  //@TODO: collection, DEG_graph_build_from_collection
  //@TODO: visible objects only, DEG_graph_build_from_view_layer
  DEG_graph_build_for_all_objects(deg);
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

void exporter_main(bContext *C, const FBXExportParams &params)
{
  Main *bmain = CTX_data_main(C);
  ViewLayer *view_layer = CTX_data_view_layer(C);
  Scene *scene = CTX_data_scene(C);

  ufbxw_scene_opts scene_opts = {};
  ufbxw_scene *fscene = ufbxw_create_scene(&scene_opts);

  Depsgraph *depsgraph = create_export_depsgraph(bmain, scene, view_layer);
  scene = DEG_get_input_scene(depsgraph);
  bmain = DEG_get_bmain(depsgraph);
  BKE_scene_graph_update_tagged(depsgraph, bmain);

  DEGObjectIterSettings deg_iter_settings{};
  deg_iter_settings.depsgraph = depsgraph;
  deg_iter_settings.flags = DEG_ITER_OBJECT_FLAG_LINKED_DIRECTLY |
                            DEG_ITER_OBJECT_FLAG_LINKED_VIA_SET | DEG_ITER_OBJECT_FLAG_VISIBLE |
                            DEG_ITER_OBJECT_FLAG_DUPLI;
  DEG_OBJECT_ITER_BEGIN (&deg_iter_settings, object) {
    switch (object->type) {
      case OB_MESH: {
        Object *obj_eval = DEG_get_evaluated(depsgraph, object);
        const Mesh *mesh = BKE_object_get_evaluated_mesh(
            obj_eval);  //@TODO: BKE_object_get_pre_modified_mesh when no apply modifiers option

        ufbxw_mesh fmesh = ufbxw_create_mesh(fscene);
        ufbxw_set_name(fscene, fmesh.id, BKE_id_name(object->id));

        const Span<float3> positions = mesh->vert_positions();
        const Span<int> corners = mesh->corner_verts();
        const Span<int> face_offsets = mesh->face_offsets();

        ufbxw_vec3_buffer vertex_buffer = float3_span_to_vec3_buffer(fscene, positions);
        ufbxw_mesh_set_vertices(fscene, fmesh, vertex_buffer);

        const bke::MeshNormalDomain normals_domain = mesh->normals_domain();
        /* Note: only use point or corner normals; not many other software understands
         * "by polygon" normals mapping (#117470). */
        const bool use_corner_normals = normals_domain != bke::MeshNormalDomain::Point;
        const Span<float3> normals = use_corner_normals ? mesh->corner_normals() :
                                                          mesh->vert_normals();
        ufbxw_vec3_buffer normals_buffer = float3_span_to_vec3_buffer(fscene, normals);
        ufbxw_mesh_set_normals(fscene,
                               fmesh,
                               normals_buffer,
                               use_corner_normals ? UFBXW_ATTRIBUTE_MAPPING_POLYGON_VERTEX :
                                                    UFBXW_ATTRIBUTE_MAPPING_VERTEX);

        ufbxw_int_buffer indices_buf = ufbxw_view_int_array(
            fscene, corners.data(), corners.size());
        ufbxw_int_buffer offsets_buf = ufbxw_view_int_array(
            fscene, face_offsets.data(), face_offsets.size());
        ufbxw_mesh_set_polygons(fscene, fmesh, indices_buf, offsets_buf);

        ufbxw_node fnode = ufbxw_create_node(fscene);
        ufbxw_set_name(fscene, fnode.id, BKE_id_name(object->id));
        ufbxw_node_set_translation(
            fscene, fnode, {object->loc[0], object->loc[1], object->loc[2]});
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
  save_opts.ascii = true;
  save_opts.debug_comments = true;

  ufbxw_error error;
  ufbxw_save_file(fscene, params.filepath, &save_opts, &error);

  ufbxw_free_scene(fscene);

  DEG_graph_free(depsgraph);
}

}  // namespace blender::io::fbx
