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

class LazyFunctionForExportNode__Text final : public LazyFunctionForExportNode {
 public:
  class TextExporter : public NodeDataExporter {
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

  NodeDataExporter *try_get_exporter_or_request(lf::Params & /*params*/) const override
  {
    return new TextExporter();
  }
};

}  // namespace node_geo_export_text_cc

std::unique_ptr<LazyFunction> get_export_text_lazy_function(
    const bNode &node, GeometryNodesLazyFunctionGraphInfo &lf_graph_info)
{
  namespace file_ns = nodes::node_geo_export_text_cc;
  return std::make_unique<file_ns::LazyFunctionForExportNode__Text>(node, lf_graph_info);
}

std::unique_ptr<LazyFunction> get_export_inputs_usage_lazy_function(const bNode &node)
{
  return std::make_unique<LazyFunctionForExportInputsUsage>(node);
}

void ExportNodeCache::reset()
{
  std::destroy_at(this);
  new (this) ExportNodeCache();
}

void NodeExportCache::reset()
{
  std::destroy_at(this);
  new (this) NodeExportCache();
}

ExportNodeCache *ExportCache::get_export_node_cache(const int id)
{
  std::unique_ptr<ExportNodeCache> *ptr = this->export_cache_by_id.lookup_ptr(id);
  return ptr ? (*ptr).get() : nullptr;
}

NodeExportCache *ExportCache::get_node_export_cache(const int id)
{
  if (ExportNodeCache *cache = this->get_export_node_cache(id)) {
    return &cache->export_cache;
  }
  return nullptr;
}

void ExportCache::reset_cache(const int id)
{
  if (ExportNodeCache *cache = this->get_export_node_cache(id)) {
    cache->reset();
  }
}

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

}  // namespace blender::nodes
