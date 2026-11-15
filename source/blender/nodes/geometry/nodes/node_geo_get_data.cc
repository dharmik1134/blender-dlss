/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_math_matrix.hh"

#include "BKE_action.hh"
#include "BKE_armature.hh"
#include "BKE_main.hh"

#include "DNA_object_types.h"
#include "DNA_collection_types.h"
#include "DNA_vfont_types.h"
#include "DNA_image_types.h"
#include "DNA_material_types.h"
#include "DNA_sound_types.h"


#include "NOD_geometry_nodes_list.hh"
#include "DEG_depsgraph_query.hh"

#include "NOD_rna_define.hh"
#include "NOD_socket_search_link.hh"
#include "NOD_rna_define.hh"

#include "BLI_listbase.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

#include "node_geometry_util.hh"

namespace blender::nodes::node_geo_get_data_cc {


static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::String>("Data Name"_ustr)
    .optional_label()
    .description("The name of the data-block to retrieve from the current Blender file.");

  const bNode *node = b.node_or_null();
  if (!node) {
    return;
  }

  switch (node->custom1) {
    case SOCK_OBJECT:
      b.add_output<decl::Object>("Data"_ustr)
        .description("The object retrieved from the current Blender file.");
      break;

    case SOCK_COLLECTION:
      b.add_output<decl::Collection>("Data"_ustr)
        .description("The collection retrieved from the current Blender file.");
      break;

    case SOCK_IMAGE:
      b.add_output<decl::Image>("Data"_ustr)
        .description("The image retrieved from the current Blender file.");
      break;

    case SOCK_MATERIAL:
      b.add_output<decl::Material>("Data"_ustr)
        .description("The material retrieved from the current Blender file.");
      break;

    case SOCK_FONT:
      b.add_output<decl::Font>("Data"_ustr)
        .description("The font retrieved from the current Blender file.");
      break;

    case SOCK_SOUND:
      b.add_output<decl::Sound>("Data"_ustr)
        .description("The sound datablock retrieved from the current Blender file.");
      break;
    }

  b.add_output<decl::Bool>("Exists"_ustr)
  .description("Whether the specified data-block exists in the current Blender file.");
}

static void node_layout(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  layout.prop(ptr, "data_type", UI_ITEM_NONE, "", ICON_NONE);
}

static void node_gather_link_search_ops(GatherLinkSearchOpParams &params)
{
  const eNodeSocketDatatype other_type = params.other_socket().type;

  if (params.in_out() == SOCK_OUT) {

    if (ELEM(other_type, SOCK_OBJECT)) {
    params.add_item(IFACE_("Data"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeGetData"_ustr);
        node.custom1 = SOCK_OBJECT;
        params.update_and_connect_available_socket(node, "Data"_ustr);
    });
    } else if (ELEM(other_type, SOCK_COLLECTION)) {
        params.add_item(IFACE_("Data"), [](LinkSearchOpParams &params) {
            bNode &node = params.add_node("GeometryNodeGetData"_ustr);
            node.custom1 = SOCK_COLLECTION;
            params.update_and_connect_available_socket(node, "Data"_ustr);
        });
    } else if (ELEM(other_type, SOCK_FONT)) {
        params.add_item(IFACE_("Data"), [](LinkSearchOpParams &params) {
            bNode &node = params.add_node("GeometryNodeGetData"_ustr);
            node.custom1 = SOCK_FONT;
            params.update_and_connect_available_socket(node, "Data"_ustr);
        });
    } else if (ELEM(other_type, SOCK_IMAGE)) {
        params.add_item(IFACE_("Data"), [](LinkSearchOpParams &params) {
            bNode &node = params.add_node("GeometryNodeGetData"_ustr);
            node.custom1 = SOCK_IMAGE;
            params.update_and_connect_available_socket(node, "Data"_ustr);
        });
    } else if (ELEM(other_type, SOCK_MATERIAL)) {
        params.add_item(IFACE_("Data"), [](LinkSearchOpParams &params) {
            bNode &node = params.add_node("GeometryNodeGetData"_ustr);
            node.custom1 = SOCK_MATERIAL;
            params.update_and_connect_available_socket(node, "Data"_ustr);
        });
    } else if (ELEM(other_type, SOCK_SOUND)) {
        params.add_item(IFACE_("Data"), [](LinkSearchOpParams &params) {
            bNode &node = params.add_node("GeometryNodeGetData"_ustr);
            node.custom1 = SOCK_SOUND;
            params.update_and_connect_available_socket(node, "Data"_ustr);
        });
    }
    
  } 
  else {
    if (other_type == SOCK_STRING) {
      params.add_item(IFACE_("Data Name"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeGetData"_ustr);
        params.update_and_connect_available_socket(node, "Data Name"_ustr);
      });
    }
  }

}

static void node_node_init(bNodeTree * /*tree*/, bNode *node)
{
  node->custom1 = SOCK_OBJECT;
}

template<typename T>
  static T *get_eval_data(const GeoNodeExecParams &params, T *data)
{
  if (data == nullptr) {
    return nullptr;
  }

  const Depsgraph *depsgraph = params.depsgraph();
  if (depsgraph == nullptr) {
    return data;
  }

  return reinterpret_cast<T *>(DEG_get_evaluated(depsgraph, &data->id));
}

static void node_geo_exec(GeoNodeExecParams params)
{
  const std::string data_name = params.extract_input<std::string>("Data Name"_ustr);

  if (data_name.empty()) {
    params.set_default_remaining_outputs();
    params.set_output("Exists"_ustr, false);
    return;
  }

  Main *bmain = params.bmain();
  const int data_type = params.node().custom1;

  switch (data_type) {
    case SOCK_OBJECT: {
      Object *data = static_cast<Object *>(
          BLI_findstring(&bmain->objects,
                         data_name.c_str(),
                         offsetof(ID, name) + 2));

      params.set_output("Data"_ustr, get_eval_data(params, data));
      params.set_output("Exists"_ustr, data != nullptr);
      break;
    }

    case SOCK_COLLECTION: {
      Collection *data = static_cast<Collection *>(
          BLI_findstring(&bmain->collections,
                         data_name.c_str(),
                         offsetof(ID, name) + 2));

      params.set_output("Data"_ustr, get_eval_data(params, data));
      params.set_output("Exists"_ustr, data != nullptr);
      break;
    }

    case SOCK_IMAGE: {
      Image *data = static_cast<Image *>(
          BLI_findstring(&bmain->images,
                         data_name.c_str(),
                         offsetof(ID, name) + 2));

      params.set_output("Data"_ustr, get_eval_data(params, data));
      params.set_output("Exists"_ustr, data != nullptr);
      break;
    }

    case SOCK_MATERIAL: {
      Material *data = static_cast<Material *>(
          BLI_findstring(&bmain->materials,
                         data_name.c_str(),
                         offsetof(ID, name) + 2));

      params.set_output("Data"_ustr, get_eval_data(params, data));
      params.set_output("Exists"_ustr, data != nullptr);
      break;
    }

    case SOCK_FONT: {
        VFont *data = static_cast<VFont *>(
          BLI_findstring(&bmain->fonts,
                         data_name.c_str(),
                         offsetof(ID, name) + 2));

      params.set_output("Data"_ustr, get_eval_data(params, data));
      params.set_output("Exists"_ustr, data != nullptr);
      break;
    }

    case SOCK_SOUND: {
        bSound *data = static_cast<bSound *>(
          BLI_findstring(&bmain->sounds,
                         data_name.c_str(),
                         offsetof(ID, name) + 2));

      params.set_output("Data"_ustr, get_eval_data(params, data));
      params.set_output("Exists"_ustr, data != nullptr);
      break;
    }

    default:
      params.set_default_remaining_outputs();
      params.set_output("Exists"_ustr, false);
      break;
  }
}

static void node_rna(StructRNA *srna)
{
  static const EnumPropertyItem rna_node_geometry_get_data_data_type[] = {
    {SOCK_OBJECT, "OBJECT", ICON_NODE_SOCKET_OBJECT, "Object", ""},
    {SOCK_IMAGE, "IMAGE", ICON_NODE_SOCKET_IMAGE, "Image", ""},
    {SOCK_COLLECTION, "COLLECTION", ICON_NODE_SOCKET_COLLECTION, "Collection", ""},
    {SOCK_MATERIAL, "MATERIAL", ICON_NODE_SOCKET_MATERIAL, "Material", ""},
    {SOCK_FONT, "FONT", ICON_NODE_SOCKET_FONT, "Font", ""},
    {SOCK_SOUND, "SOUND", ICON_NODE_SOCKET_SOUND, "Sound", ""},
    {0, nullptr, 0, nullptr, nullptr},
  };

  PropertyRNA *prop = RNA_def_node_enum(
                                        srna,
                                        "data_type",
                                        "Data Type",
                                        "The type of data-block to retrieve from the current Blender file.",
                                        rna_node_geometry_get_data_data_type,
                                        NOD_inline_enum_accessors(custom1),
                                        SOCK_OBJECT);

  RNA_def_property_update_runtime(prop, rna_Node_update_relations);
}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeGetData"_ustr);
  ntype.ui_name = "Get Data";
  ntype.ui_description = "Retrieves data from the scene's data list using its name.";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = node_declare;
  ntype.initfunc = node_node_init;
  ntype.draw_buttons = node_layout;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.gather_link_search_ops = node_gather_link_search_ops;
  bke::node_register_type(ntype);

  node_rna(ntype.rna_ext.srna);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_get_data_cc
