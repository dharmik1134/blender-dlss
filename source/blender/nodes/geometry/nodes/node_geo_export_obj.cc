/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_string.hh"

#include "BKE_context.hh"
#include "BKE_main.hh"

#include "UI_interface_layout.hh"

#include "ED_node.hh"

#include "RNA_access.hh"
#include "RNA_enum_types.hh"
#include "RNA_prototypes.hh"

#include "MOD_nodes.hh"

#include "NOD_geo_export.hh"

#include "WM_api.hh"

#include "IO_wavefront_obj.hh"

#include "node_geometry_util.hh"

namespace blender::nodes {

namespace node_geo_export_obj_cc {

static const EnumPropertyItem obj_path_mode_items[] = {
    {PATH_REFERENCE_AUTO, "AUTO", 0, "Auto", "Use relative paths with subdirectories only"},
    {PATH_REFERENCE_ABSOLUTE, "ABSOLUTE", 0, "Absolute", "Always write absolute paths"},
    {PATH_REFERENCE_RELATIVE, "RELATIVE", 0, "Relative", "Write relative paths where possible"},
    {PATH_REFERENCE_MATCH, "MATCH", 0, "Match", "Match absolute/relative setting with input path"},
    {PATH_REFERENCE_STRIP, "STRIP", 0, "Strip", "Write filename only"},
    {PATH_REFERENCE_COPY, "COPY", 0, "Copy", "Copy the file to the destination path"},
    {0, nullptr, 0, nullptr, nullptr}};

static void node_declare(NodeDeclarationBuilder &b)
{
  b.use_custom_socket_order();
  b.allow_any_socket_order();

  b.add_default_layout();

  b.add_input<decl::String>("Path"_ustr).subtype(PROP_FILEPATH).optional_label();
  b.add_input<decl::Geometry>("Geometry"_ustr).supported_type(GeometryComponent::Type::Mesh);

  {
    auto &p = b.add_panel("Transform"_ustr).default_closed(true);
    p.add_input<decl::Menu>("Forward Axis"_ustr)
        .static_items(rna_enum_object_axis_items)
        .default_value(OB_NEGZ);
    p.add_input<decl::Menu>("Up Axis"_ustr)
        .static_items(rna_enum_object_axis_items)
        .default_value(OB_POSY);
    p.add_input<decl::Float>("Scale"_ustr)
        .default_value(1.0f)
        .min(0.0001f)
        .max(10000.0f)
        .description(
            "Value by which to enlarge or shrink the objects with respect to the world's origin");
  }
  {
    auto &p = b.add_panel("Attributes"_ustr).default_closed(true);
    p.add_input<decl::Bool>("UV"_ustr).default_value(true);
    p.add_input<decl::Bool>("Normals"_ustr)
        .default_value(true)
        .description(
            "Export per-face normals if the face is flat-shaded, per-face-corner normals if "
            "smooth-shaded");
    p.add_input<decl::Bool>("Colors"_ustr)
        .default_value(false)
        .description("Export per-vertex colors");
    p.add_input<decl::Bool>("Materials"_ustr)
        .default_value(true)
        .description(
            "Export MTL library. There must be a Principled-BSDF node for image textures to be "
            "exported to the MTL file");
    p.add_input<decl::Bool>("Triangulated Mesh"_ustr)
        .default_value(false)
        .description(
            "All ngons with four or more vertices will be triangulated. Meshes in the scene will "
            "not be affected. Behaves like Triangulate Modifier with ngon-method: \"Beauty\", "
            "quad-method: \"Shortest Diagonal\", min vertices: 4");
    p.add_input<decl::Menu>("Path Mode"_ustr)
        .static_items(obj_path_mode_items)
        .default_value(PATH_REFERENCE_AUTO)
        .description("Method used to reference paths")
        .translation_context(BLT_I18NCONTEXT_EDITOR_FILEBROWSER);
    p.add_input<decl::Bool>("PBR Extensions"_ustr)
        .default_value(false)
        .description(
            "Export MTL library using PBR extensions (roughness, metallic, sheen, coat, "
            "anisotropy, transmission)");
  }
  {
    auto &p = b.add_panel("Grouping"_ustr).default_closed(true);
    p.add_input<decl::Bool>("Material"_ustr, "Group by Material"_ustr)
        .default_value(false)
        .description(
            "Generate an OBJ group for each part of a geometry using a different material");
    p.add_input<decl::Bool>("Vertex Group"_ustr, "Group by Vertex Groups"_ustr)
        .default_value(false)
        .description(
            "Export the name of the vertex group of a face. It is approximated by choosing the "
            "vertex group with the most members among the vertices of a face");
    p.add_input<decl::Bool>("Smooth"_ustr, "Group by Smooth"_ustr)
        .default_value(false)
        .description(
            "Generate smooth groups identifiers for each group of smooth faces, as unique integer "
            "values by default");
    p.add_input<decl::Bool>("Bitflag Smooth Groups"_ustr)
        .default_value(false)
        .description(
            "If exporting smoothgroups, generate 'bitflags' values for the groups, instead of "
            "unique integer values. The same bitflag value can be re-used for different groups of "
            "smooth faces, as long as they have no common sharp edges or vertices")
        .usage_by_bool("Group by Smooth"_ustr, true);
  }
}

static void node_layout(ui::Layout &layout, bContext *C, PointerRNA *ptr)
{
  ExportDrawContext ctx;
  const bNode &node = *static_cast<const bNode *>(ptr->data);
  if (!get_export_draw_context(C, node, ctx)) {
    return;
  }
  layout.active_set(ctx.is_exportable_in_current_context);
  ui::Layout &col = layout.column(false);
  draw_export_button_row(ctx, col);
}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeExportOBJ"_ustr);
  ntype.ui_name = "Export OBJ";
  ntype.ui_description = "Export geometry to OBJ";
  ntype.nclass = NODE_CLASS_OUTPUT;
  ntype.declare = node_declare;
  ntype.draw_buttons = node_layout;
  ntype.default_width = bke::NodeWidth::_220;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

class LazyFunctionForExportNode__OBJ final : public LazyFunctionForExportNode {
 public:
  class OBJExporter : public Exporter {
   public:
    OBJExportParams obj_params_const;

    bool export_frame(const StringRefNull filepath,
                      const SocketValueVariant &data,
                      const Main *bmain,
                      ReportList *reports,
                      std::string &error_message) const override
    {
#ifdef WITH_IO_WAVEFRONT_OBJ
      const GeometrySet *geometry = data.get_if<GeometrySet>();
      BLI_assert(geometry);

      /* Using an invalid file path will abort in debug builds due to CLOG_ERROR. */
      if (!BLI_file_is_writable(filepath.c_str())) {
        error_message = "Cannot open file " + filepath;
        return false;
      }

      OBJExportParams obj_params = obj_params_const;
      BLI_strncpy(obj_params.filepath, filepath.c_str(), sizeof(obj_params.filepath));
      obj_params.blen_filepath = bmain->filepath;
      obj_params.reports = reports;

      OBJ_export_geometries({*geometry}, &obj_params);
      const bool has_error = BKE_reports_contain(obj_params.reports, eReportType::RPT_ERROR);

      return !has_error;
#else
      return true;
#endif
    }
  };

  int forward_axis_index;
  int up_axis_index;
  int global_scale_index;
  int uv_index;
  int normals_index;
  int colors_index;
  int materials_index;
  int triangulated_mesh_index;
  int path_mode_index;
  int pbr_extensions_index;
  int group_by_material_index;
  int group_by_vertex_group_index;
  int group_by_smooth_index;
  int bitflag_smooth_groups_index;

  LazyFunctionForExportNode__OBJ(const bNode &node,
                                 GeometryNodesLazyFunctionGraphInfo &lf_graph_info)
      : LazyFunctionForExportNode(node)
  {
    debug_name_ = "Export OBJ";

    path_index = add_input("Path"_ustr, lf_graph_info);
    data_index = add_input("Geometry"_ustr, lf_graph_info);

    forward_axis_index = add_input("Forward Axis"_ustr, lf_graph_info);
    up_axis_index = add_input("Up Axis"_ustr, lf_graph_info);
    global_scale_index = add_input("Scale"_ustr, lf_graph_info);
    uv_index = add_input("UV"_ustr, lf_graph_info);
    normals_index = add_input("Normals"_ustr, lf_graph_info);
    colors_index = add_input("Colors"_ustr, lf_graph_info);
    materials_index = add_input("Materials"_ustr, lf_graph_info);
    triangulated_mesh_index = add_input("Triangulated Mesh"_ustr, lf_graph_info);
    path_mode_index = add_input("Path Mode"_ustr, lf_graph_info);
    pbr_extensions_index = add_input("PBR Extensions"_ustr, lf_graph_info);
    group_by_material_index = add_input("Group by Material"_ustr, lf_graph_info);
    group_by_vertex_group_index = add_input("Group by Vertex Groups"_ustr, lf_graph_info);
    group_by_smooth_index = add_input("Group by Smooth"_ustr, lf_graph_info);
    bitflag_smooth_groups_index = add_input("Bitflag Smooth Groups"_ustr, lf_graph_info);
  }

  static eIOAxis to_io_axis(const eObject_Axis axis)
  {
    switch (axis) {
      case OB_POSX:
        return IO_AXIS_X;
      case OB_POSY:
        return IO_AXIS_Y;
      case OB_POSZ:
        return IO_AXIS_Z;
      case OB_NEGX:
        return IO_AXIS_NEGATIVE_X;
      case OB_NEGY:
        return IO_AXIS_NEGATIVE_Y;
      case OB_NEGZ:
        return IO_AXIS_NEGATIVE_Z;
    }
    BLI_assert_unreachable();
    return eIOAxis::IO_AXIS_X;
  }

  Exporter *try_get_exporter_or_request(lf::Params &params) const override
  {
    const auto *forward_axis = params.try_get_input_data_ptr_or_request<eObject_Axis>(
        forward_axis_index);
    const auto *up_axis = params.try_get_input_data_ptr_or_request<eObject_Axis>(up_axis_index);
    const auto *global_scale = params.try_get_input_data_ptr_or_request<float>(global_scale_index);
    const auto *uv = params.try_get_input_data_ptr_or_request<bool>(uv_index);
    const auto *normals = params.try_get_input_data_ptr_or_request<bool>(normals_index);
    const auto *colors = params.try_get_input_data_ptr_or_request<bool>(colors_index);
    const auto *materials = params.try_get_input_data_ptr_or_request<bool>(materials_index);
    const auto *triangulated_mesh = params.try_get_input_data_ptr_or_request<bool>(
        triangulated_mesh_index);
    const auto *path_mode = params.try_get_input_data_ptr_or_request<ePathReferenceMode>(
        path_mode_index);
    const auto *pbr_extensions = params.try_get_input_data_ptr_or_request<bool>(
        pbr_extensions_index);
    const auto *group_by_material = params.try_get_input_data_ptr_or_request<bool>(
        group_by_material_index);
    const auto *group_by_vertex_group = params.try_get_input_data_ptr_or_request<bool>(
        group_by_vertex_group_index);
    const auto *group_by_smooth = params.try_get_input_data_ptr_or_request<bool>(
        group_by_smooth_index);
    const auto *bitflag_smooth_groups = params.try_get_input_data_ptr_or_request<bool>(
        bitflag_smooth_groups_index);
    if (ELEM(nullptr,
             forward_axis,
             up_axis,
             global_scale,
             uv,
             normals,
             colors,
             materials,
             triangulated_mesh,
             path_mode,
             pbr_extensions,
             group_by_material,
             group_by_vertex_group,
             group_by_smooth,
             bitflag_smooth_groups))
    {
      /* Wait for requested inputs. */
      return nullptr;
    }

    auto *exporter = new OBJExporter();
    OBJExportParams &obj_params = exporter->obj_params_const;
    /* Geometry Transform options. */
    obj_params.forward_axis = to_io_axis(*forward_axis);
    obj_params.up_axis = to_io_axis(*up_axis);
    obj_params.global_scale = *global_scale;
    /* File Write Options. */
    obj_params.export_uv = *uv;
    obj_params.export_normals = *normals;
    obj_params.export_colors = *colors;
    obj_params.export_materials = *materials;
    obj_params.export_triangulated_mesh = *triangulated_mesh;
    obj_params.path_mode = *path_mode;
    obj_params.export_pbr_extensions = *pbr_extensions;
    /* Grouping options. */
    obj_params.export_object_groups = false;
    obj_params.export_material_groups = *group_by_material;
    obj_params.export_vertex_groups = *group_by_vertex_group;
    obj_params.export_smooth_groups = *group_by_smooth;
    obj_params.smooth_groups_bitflags = *bitflag_smooth_groups;
    return exporter;
  }
};

}  // namespace node_geo_export_obj_cc

std::unique_ptr<LazyFunction> get_export_obj_lazy_function(
    const bNode &node, GeometryNodesLazyFunctionGraphInfo &lf_graph_info)
{
  namespace file_ns = nodes::node_geo_export_obj_cc;
  return std::make_unique<file_ns::LazyFunctionForExportNode__OBJ>(node, lf_graph_info);
}

}  // namespace blender::nodes
