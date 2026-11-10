/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup sequencer
 */

#include "BLT_translation.hh"

#include "DNA_sequence_types.h"

#include "SEQ_modifier.hh"

#include "RNA_access.hh"

#include "UI_interface.hh"
#include "UI_interface_layout.hh"

#include "modifier.hh"

namespace blender::seq {

static void compressormodifier_init_data(StripModifierData *smd)
{
  CompressorModifierData *cmd = reinterpret_cast<CompressorModifierData *>(smd);

  cmd->threshold = 0.063f;
  cmd->ratio = 4.0f;
  cmd->attack = 0.02f;
  cmd->release = 0.25f;
  cmd->makeup_gain = 1.0f;
  cmd->knee = 1.0f;
}

static void compressormodifier_draw(const bContext * /*C*/, Panel *panel)
{
  ui::Layout &layout = *panel->layout;
  PointerRNA *ptr = ui::panel_custom_data_get(panel);

  layout.use_property_split_set(true);

  ui::Layout &col = layout.column(false);

  col.prop(ptr, "threshold", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  col.prop(ptr, "ratio", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  col.prop(ptr, "attack", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  col.prop(ptr, "release", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  col.prop(ptr, "makeup_gain", UI_ITEM_NONE, std::nullopt, ICON_NONE);
  col.prop(ptr, "knee", UI_ITEM_NONE, std::nullopt, ICON_NONE);
}

static void compressormodifier_register(ARegionType *region_type)
{
  modifier_panel_register(region_type, eSeqModifierType_Compressor, compressormodifier_draw);
}

StripModifierTypeInfo seqModifierType_Compressor = {
    /*idname*/ "Compressor",
    /*name*/ CTX_N_(BLT_I18NCONTEXT_ID_SEQUENCE, "Compressor"),
    /*struct_name*/ "CompressorModifierData",
    /*struct_size*/ sizeof(CompressorModifierData),
    /*init_data*/ compressormodifier_init_data,
    /*free_data*/ nullptr,
    /*copy_data*/ nullptr,
    /*apply*/ nullptr,
    /*panel_register*/ compressormodifier_register,
    /*blend_write*/ nullptr,
    /*blend_read*/ nullptr,
};

};  // namespace blender::seq
