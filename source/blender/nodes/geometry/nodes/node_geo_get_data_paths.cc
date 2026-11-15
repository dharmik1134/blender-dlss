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

namespace blender::nodes::node_geo_get_data_paths_cc {


const int OB_ALL_TYPE = 40;

enum GeometryNodesGetDataMaterialType : int {
  GEO_NODE_GET_DATA_MATERIAL_TYPE_ALL = 0,
  GEO_NODE_GET_DATA_MATERIAL_TYPE_GREASE_PENCIL = 1,
  GEO_NODE_GET_DATA_MATERIAL_TYPE_MATERIAL = 2,
};


static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_output<decl::String>("Paths"_ustr)
    .structure_type(StructureType::List)
    .description("A list containing the names of all matching data-blocks in the current Blender file.");

  const bNode *node = b.node_or_null();
  if (!node) {
    return;
  }

  static const EnumPropertyItem rna_node_geometry_get_data_object_type[] = {
    {OB_ALL_TYPE, "ALL", 0, "All", "All object types"},
    {OB_EMPTY, "EMPTY", 0, "Empty", ""},
    {OB_MESH, "MESH", 0, "Mesh", ""},
    {OB_CURVES_LEGACY, "CURVE", 0, "Curve", ""},
    {OB_SURF, "SURFACE", 0, "Surface", ""},
    {OB_FONT, "FONT", 0, "Text", ""},
    {OB_MBALL, "META", 0, "Metaball", ""},
    {OB_LAMP, "LIGHT", 0, "Light", ""},
    {OB_CAMERA, "CAMERA", 0, "Camera", ""},
    {OB_SPEAKER, "SPEAKER", 0, "Speaker", ""},
    {OB_LIGHTPROBE, "LIGHT_PROBE", 0, "Light Probe", ""},
    {OB_LATTICE, "LATTICE", 0, "Lattice", ""},
    {OB_ARMATURE, "ARMATURE", 0, "Armature", ""},
    //{OB_CURVES, "CURVES", 0, "Curves", ""},
    {OB_POINTCLOUD, "POINT_CLOUD", 0, "Point Cloud", ""},
    {OB_VOLUME, "VOLUME", 0, "Volume", ""},
    {OB_GREASE_PENCIL, "GREASE_PENCIL", 0, "Grease Pencil", ""},
    {0, nullptr, 0, nullptr, nullptr},
  };

  static const EnumPropertyItem rna_node_geometry_get_data_material_type[] = {
    {GEO_NODE_GET_DATA_MATERIAL_TYPE_ALL, 
        "ALL", 0, "All", "All Material Types"},
    {GEO_NODE_GET_DATA_MATERIAL_TYPE_MATERIAL, 
        "MATERIAL", 0, "Material", "Only Normal Material Types"},
    {GEO_NODE_GET_DATA_MATERIAL_TYPE_GREASE_PENCIL, 
        "GREASE_PENCIL", 0, "Grease Pencil", "Only Grease Pencil Material Types"},
    {0, nullptr, 0, nullptr, nullptr},
  };

  static const EnumPropertyItem rna_node_geometry_get_data_collection_color_tag[] = {
    {COLLECTION_COLOR_TOT, "ALL", 0, "All", "Include collections with any color"},
    {COLLECTION_COLOR_NONE, "NONE", ICON_OUTLINER_COLLECTION, "White", ""},
    {COLLECTION_COLOR_01, "COLOR_1", ICON_COLLECTION_COLOR_01, "Red", ""},
    {COLLECTION_COLOR_02, "COLOR_2", ICON_COLLECTION_COLOR_02, "Orange", ""},
    {COLLECTION_COLOR_03, "COLOR_3", ICON_COLLECTION_COLOR_03, "Yellow", ""},
    {COLLECTION_COLOR_04, "COLOR_4", ICON_COLLECTION_COLOR_04, "Green", ""},
    {COLLECTION_COLOR_05, "COLOR_5", ICON_COLLECTION_COLOR_05, "Blue", ""},
    {COLLECTION_COLOR_06, "COLOR_6", ICON_COLLECTION_COLOR_06, "Purple", ""},
    {COLLECTION_COLOR_07, "COLOR_7", ICON_COLLECTION_COLOR_07, "Pink", ""},
    {COLLECTION_COLOR_08, "COLOR_8", ICON_COLLECTION_COLOR_08, "Brown", ""},
    {0, nullptr, 0, nullptr, nullptr},
  };

  if (node->custom1 == SOCK_OBJECT) {
    b.add_input<decl::Menu>("Object Type"_ustr)
      .default_value(MenuValue(OB_ALL_TYPE))
      .static_items(rna_node_geometry_get_data_object_type)
      .optional_label()
      .description("Filter objects by their type. Select All to include every object type.");
  } 
  else if (node->custom1 == SOCK_MATERIAL)
  {
    b.add_input<decl::Menu>("Material Type"_ustr)
      .default_value(MenuValue(GEO_NODE_GET_DATA_MATERIAL_TYPE_ALL))
      .static_items(rna_node_geometry_get_data_material_type)
      .optional_label()
      .description("Filter materials by their type. Select All to include every material type.");
  }
  else if (node->custom1 == SOCK_COLLECTION)
  {
    b.add_input<decl::Menu>("Color Tag"_ustr)
      .default_value(MenuValue(COLLECTION_COLOR_TOT))
      .static_items(rna_node_geometry_get_data_collection_color_tag)
      .optional_label()
      .description("Filter collections by their assigned color tag");
  }
}

static void node_layout(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr)
{
  layout.prop(ptr, "data_type", UI_ITEM_NONE, "", ICON_NONE);
}

static void node_gather_link_search_ops(GatherLinkSearchOpParams &params)
{
  const bNodeSocket &other_socket = params.other_socket();
  const eNodeSocketDatatype other_type = other_socket.type;

  if (params.in_out() == SOCK_OUT) {
    if (other_type == SOCK_STRING &&
      other_socket.runtime->declaration->structure_type == StructureType::List)
    {
      params.add_item(IFACE_("Paths"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeGetDataPaths"_ustr);
        params.update_and_connect_available_socket(node, "Paths"_ustr);
      });
    }
  }
}

static void node_node_init(bNodeTree * /*tree*/, bNode *node)
{
  node->custom1 = SOCK_OBJECT;
}

static void node_geo_exec(GeoNodeExecParams params)
{
  Vector<std::string> paths;

  Main *bmain = params.bmain();
  const int data_type = params.node().custom1;

  switch (data_type) {
    case SOCK_OBJECT: {
      const int object_type =
        params.extract_input<MenuValue>("Object Type"_ustr).value;

      for (Object &data : bmain->objects) {
        if (object_type != OB_ALL_TYPE && data.type != object_type) {
          continue;
        }

        paths.append(data.id.name + 2);
      }
      break;
    }

    case SOCK_COLLECTION: {
      for (Collection &data : bmain->collections) {
        const int color_tag =
          params.extract_input<MenuValue>("Color Tag"_ustr).value;
        
        if (color_tag != COLLECTION_COLOR_TOT) {
          if (data.color_tag != color_tag) {
            continue;
          }
        }

        paths.append(data.id.name + 2);
      }
      break;
    }

    case SOCK_IMAGE: {
      for (Image &data : bmain->images) {
        paths.append(data.id.name + 2);
      }
      break;
    }

    case SOCK_MATERIAL: {
      const int material_type =
        params.extract_input<MenuValue>("Material Type"_ustr).value;

      for (Material &data : bmain->materials) {
        const bool is_grease_pencil = data.gp_style != nullptr;

        switch (material_type) {
          case GEO_NODE_GET_DATA_MATERIAL_TYPE_GREASE_PENCIL:
            if (!is_grease_pencil) {
              continue;
            }
            break;

          case GEO_NODE_GET_DATA_MATERIAL_TYPE_MATERIAL:
            if (is_grease_pencil) {
              continue;
            }
            break;

          default:
            break;
        }

        paths.append(data.id.name + 2);
      }
      break;
    }

    case SOCK_FONT: {
      for (VFont &data : bmain->fonts) {
        paths.append(data.id.name + 2);
      }
      break;
    }

    case SOCK_SOUND: {
      for (bSound &data : bmain->sounds) {
        paths.append(data.id.name + 2);
      }
      break;
    }
    default:
      break;
  }

  GListPtr list = GList::from_container(std::move(paths));
  params.set_output("Paths"_ustr, std::move(list));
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
  geo_node_type_base(&ntype, "GeometryNodeGetDataPaths"_ustr);
  ntype.ui_name = "Get Data Paths";
  ntype.ui_description = "Retrieves all the names of the data in the file.";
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

}  // namespace blender::nodes::node_geo_get_data_paths_cc
