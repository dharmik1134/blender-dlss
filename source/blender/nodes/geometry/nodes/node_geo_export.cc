/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BKE_context.hh"
#include "BKE_main.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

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

namespace node_geo_export_text_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::String>("Path"_ustr).subtype(PROP_FILEPATH).optional_label();
  b.add_input<decl::String>("Text"_ustr);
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
  geo_node_type_base(&ntype, "GeometryNodeExportText"_ustr);
  ntype.ui_name = "Export Text";
  ntype.ui_description = "Export a text string to a file";
  ntype.nclass = NODE_CLASS_OUTPUT;
  ntype.declare = node_declare;
  ntype.draw_buttons = node_layout;
  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace node_geo_export_text_cc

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

}  // namespace node_geo_export_obj_cc

bool get_export_draw_context(const bContext *C, const bNode &node, ExportDrawContext &r_ctx)
{
  r_ctx.node = &node;
  r_ctx.snode = CTX_wm_space_node(C);
  if (!r_ctx.snode) {
    return false;
  }
  std::optional<ed::space_node::ObjectAndModifier> object_and_modifier =
      ed::space_node::get_geometry_nodes_modifier_for_node_editor(*r_ctx.snode);
  if (!object_and_modifier) {
    return false;
  }
  r_ctx.object = object_and_modifier->object;
  r_ctx.nmd = object_and_modifier->nmd;
  const std::optional<FoundNestedNodeID> export_id = ed::space_node::find_nested_node_id_in_root(
      *r_ctx.snode, *r_ctx.node);
  if (!export_id) {
    return false;
  }
  r_ctx.nested_node_id = export_id->id;
  r_ctx.is_exportable_in_current_context = !export_id->is_in_loop && !export_id->is_in_closure;
  return true;
}

void draw_export_button_row(const ExportDrawContext &ctx,
                            ui::Layout &layout,
                            const bool /*is_in_sidebar*/)
{
  ui::Layout &col = layout.column(true);
  ui::Layout &row = col.row(true);
  {
    const char *export_label = IFACE_("Export");

    PointerRNA ptr = row.op("OBJECT_OT_geometry_node_export_single",
                            export_label,
                            ICON_NONE,
                            wm::OpCallContext::InvokeDefault,
                            UI_ITEM_NONE);
    WM_operator_properties_id_lookup_set_from_id(&ptr, &ctx.object->id);
    RNA_string_set(&ptr, "modifier_name", ctx.nmd->modifier.name);
    RNA_int_set(&ptr, "export_id", ctx.nested_node_id);
  }
}

namespace node_geo_export_cc {

/* Note: Export nodes need a specialized lazy function because
 * 1. They need to be marked as a possible side effect node by the lazy function builder.
 * 2. They need to execute even without any "required" outputs, which the generic lazy function
 * does not allow.
 */

class LazyFunctionForExportNode : public LazyFunction {
 public:
  using Exporter = bke::bake::NodeDataExporter;

 protected:
  const bNode &node_;
  int path_index;
  int data_index;

 public:
  LazyFunctionForExportNode(const bNode &node) : node_(node) {}

  /* Note: input usage should be set to lf::ValueUsage::Maybe so that input data is only calculated
   * when the export node itself is requested and in turn requests that input data. */
  int add_input(const UString identifier,
                GeometryNodesLazyFunctionGraphInfo &lf_graph_info,
                const lf::ValueUsage usage = lf::ValueUsage::Maybe)
  {
    const bNodeSocket *socket = node_.input_by_identifier(identifier);
    BLI_assert(socket);
    const int lf_index = inputs_.append_and_get_index_as(
        socket->identifier_ustr().c_str(), CPPType::get<SocketValueVariant>(), usage);
    lf_graph_info.mapping.lf_index_by_bsocket[socket->index_in_tree()] = lf_index;
    return lf_index;
  }

  void execute_impl(lf::Params &params, const lf::Context &context) const final
  {
    GeoNodesUserData &user_data = *static_cast<GeoNodesUserData *>(context.user_data);
    if (!user_data.call_data->export_params) {
      this->set_default_outputs(params);
      return;
    }
    std::optional<FoundNestedNodeID> found_id = find_nested_node_id(user_data, node_.identifier);
    if (!found_id) {
      this->set_default_outputs(params);
      return;
    }
    if (found_id->is_in_loop || found_id->is_in_closure) {
      /* Unsupported node context, ignore. */
      this->ignore(params);
      return;
    }
    ExportNodeBehavior *behavior = user_data.call_data->export_params->get(found_id->id);
    if (!behavior) {
      this->set_default_outputs(params);
      return;
    }
    if (std::get_if<geo_export::Ignore>(&behavior->behavior)) {
      this->ignore(params);
    }
    else if (auto *info = std::get_if<geo_export::Export>(&behavior->behavior)) {
      this->store(params, *info);
    }
    else {
      BLI_assert_unreachable();
    }
  }

  void set_default_outputs(lf::Params &params) const
  {
    set_default_remaining_node_outputs(params, node_);
  }

  void ignore(lf::Params &params) const
  {
    /* Nothing to do. */
    this->set_default_outputs(params);
  }

  void store(lf::Params &params, const geo_export::Export &info) const
  {
    std::string *path = params.try_get_input_data_ptr_or_request<std::string>(path_index);
    bke::SocketValueVariant *data =
        params.try_get_input_data_ptr_or_request<bke::SocketValueVariant>(data_index);
    Exporter *exporter = this->try_get_exporter_or_request(params);
    if (!path || !data || !exporter) {
      /* Wait for requested inputs. */
      return;
    }
    info.store_fn(std::move(*path), std::move(*data), exporter);
  }

  virtual Exporter *try_get_exporter_or_request(lf::Params &params) const = 0;
};

class LazyFunctionForExportInputsUsage : public LazyFunction {
 private:
  const bNode &node_;

 public:
  LazyFunctionForExportInputsUsage(const bNode &node) : node_(node)
  {
    debug_name_ = "Export Inputs Usage";
    /* Only one output is needed, all node inputs get mapped to this.
     * Either all inputs are used or none of them. */
    outputs_.append_as("Used", CPPType::get<bool>());
  }

  void execute_impl(lf::Params &params, const lf::Context &context) const override
  {
    GeoNodesUserData &user_data = *static_cast<GeoNodesUserData *>(context.user_data);
    if (!user_data.call_data->export_params) {
      this->set_default_outputs(params);
      return;
    }
    std::optional<FoundNestedNodeID> found_id = find_nested_node_id(user_data, node_.identifier);
    if (!found_id) {
      this->set_default_outputs(params);
      return;
    }
    if (found_id->is_in_loop || found_id->is_in_closure) {
      /* Unsupported node context, ignore. */
      this->set_default_outputs(params);
      return;
    }
    ExportNodeBehavior *behavior = user_data.call_data->export_params->get(found_id->id);
    if (!behavior) {
      this->set_default_outputs(params);
      return;
    }
    const bool need_inputs = std::holds_alternative<geo_export::Export>(behavior->behavior);
    params.set_output(0, need_inputs);
  }

  void set_default_outputs(lf::Params &params) const
  {
    params.set_output(0, false);
  }
};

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

class LazyFunctionForExportNode__Text final : public LazyFunctionForExportNode {
 public:
  class TextExporter : public Exporter {
    bool export_frame(const StringRefNull filepath,
                      const SocketValueVariant &data,
                      const Main * /*bmain*/,
                      ReportList * /*reports*/,
                      std::string &error_message) const override
    {
      const std::string *text = data.get_if<std::string>();
      BLI_assert(text);

      FILE *outfile = BLI_fopen(filepath.c_str(), "wb");
      if (!outfile) {
        error_message = "Cannot open file " + filepath;
        return false;
      }

      fwrite(text->c_str(), 1, text->size(), outfile);

      if (std::fclose(outfile) != 0) {
        error_message = "Could not close file '" + filepath + "' properly, it may be corrupted.";
        return false;
      }

      return true;
    }
  };

  LazyFunctionForExportNode__Text(const bNode &node,
                                  GeometryNodesLazyFunctionGraphInfo &lf_graph_info)
      : LazyFunctionForExportNode(node)
  {
    debug_name_ = "Export Text";

    path_index = add_input("Path"_ustr, lf_graph_info);
    data_index = add_input("Text"_ustr, lf_graph_info);
  }

  Exporter *try_get_exporter_or_request(lf::Params & /*params*/) const override
  {
    return new TextExporter();
  }
};

}  // namespace node_geo_export_cc

std::unique_ptr<LazyFunction> get_export_lazy_function(
    const bNode &node, GeometryNodesLazyFunctionGraphInfo &lf_graph_info)
{
  namespace file_ns = nodes::node_geo_export_cc;

  if (node.is_type("GeometryNodeExportOBJ"_ustr)) {
    return std::make_unique<file_ns::LazyFunctionForExportNode__OBJ>(node, lf_graph_info);
  }
  if (node.is_type("GeometryNodeExportText"_ustr)) {
    return std::make_unique<file_ns::LazyFunctionForExportNode__Text>(node, lf_graph_info);
  }

  BLI_assert_unreachable();
  return nullptr;
}

std::unique_ptr<LazyFunction> get_export_inputs_usage_lazy_function(const bNode &node)
{
  namespace file_ns = nodes::node_geo_export_cc;
  return std::make_unique<file_ns::LazyFunctionForExportInputsUsage>(node);
}

}  // namespace blender::nodes
