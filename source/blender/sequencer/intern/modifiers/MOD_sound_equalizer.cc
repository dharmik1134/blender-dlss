/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup sequencer
 */

#include "BKE_colortools.hh"
#include "BLI_listbase.hh"
#include "BLO_read_write.hh"
#include "BLT_translation.hh"

#include "DNA_sequence_types.h"

#include "SEQ_modifier.hh"
#include "SEQ_sound.hh"

#include "RNA_access.hh"

#include "UI_interface.hh"
#include "UI_interface_layout.hh"

#include "modifier.hh"

namespace blender::seq {

/**
 * Map a frequency from linear to logarithmic (0 to 1) domain.
 */
static float linear_to_log(const float x)
{
  if (x <= SOUND_EQUALIZER_DEFAULT_MIN_FREQ) {
    return 0.0f;
  }
  if (x >= SOUND_EQUALIZER_DEFAULT_MAX_FREQ) {
    return 1.0f;
  }

  return log(x / SOUND_EQUALIZER_DEFAULT_MIN_FREQ) /
         log(SOUND_EQUALIZER_DEFAULT_MAX_FREQ / SOUND_EQUALIZER_DEFAULT_MIN_FREQ);
}

static void sound_equalizermodifier_migrate_curve_mapping(SoundEqualizerModifierData *semd)
{
  for (EQCurveMappingData &eqcmd : semd->graphics) {
    CurveMapping *cumap = &eqcmd.curve_mapping;

    /* If curve has already been migrated, skip it. */
    if (cumap->clipr.xmax <= 1.0f) {
      continue;
    }

    cumap->clipr.xmin = linear_to_log(cumap->clipr.xmin);
    cumap->clipr.xmax = linear_to_log(cumap->clipr.xmax);

    cumap->curr = cumap->clipr;
    cumap->flag |= CUMA_DO_CLIP;

    CurveMap *cuma = cumap->cm + cumap->cur;

    if (cuma->curve) {
      for (int i = 0; i < cuma->totpoint; i++) {
        cuma->curve[i].x = linear_to_log(cuma->curve[i].x);
      }
    }

    BKE_curvemapping_changed(cumap, false);
    BKE_curvemapping_init(cumap);
  }
}

static void sound_equalizermodifier_draw(const bContext * /*C*/, Panel *panel)
{
  ui::Layout &layout = *panel->layout;
  PointerRNA *ptr = ui::panel_custom_data_get(panel);

  RNA_BEGIN (ptr, sound_eq, "graphics") {
    template_curve_equalizer(&layout,
                             &sound_eq,
                             "curve_mapping",
                             SOUND_EQUALIZER_DEFAULT_MIN_FREQ,
                             SOUND_EQUALIZER_DEFAULT_MAX_FREQ,
                             SOUND_EQUALIZER_DEFAULT_MAX_DB);
  }
  RNA_END;
}

static void sound_equalizermodifier_register(ARegionType *region_type)
{
  modifier_panel_register(
      region_type, eSeqModifierType_SoundEqualizer, sound_equalizermodifier_draw);
}

static void sound_equalizermodifier_write(BlendWriter *writer, const StripModifierData *smd)
{
  const SoundEqualizerModifierData *semd = reinterpret_cast<const SoundEqualizerModifierData *>(
      smd);
  for (EQCurveMappingData &eqcmd : semd->graphics) {
    writer->write_struct_by_name("EQCurveMappingData", &eqcmd);
    BKE_curvemapping_blend_write(writer, &eqcmd.curve_mapping);
  }
}

static void sound_equalizermodifier_read(BlendDataReader *reader, StripModifierData *smd)
{
  SoundEqualizerModifierData *semd = reinterpret_cast<SoundEqualizerModifierData *>(smd);
  BLO_read_struct_list(reader, EQCurveMappingData, &semd->graphics);
  for (EQCurveMappingData &eqcmd : semd->graphics) {
    BKE_curvemapping_blend_read(reader, &eqcmd.curve_mapping);
  }
  sound_equalizermodifier_migrate_curve_mapping(semd);
}

StripModifierTypeInfo seqModifierType_SoundEqualizer = {
    /*idname*/ "SoundEqualizer",
    /*name*/ CTX_N_(BLT_I18NCONTEXT_ID_SEQUENCE, "Equalizer"),
    /*struct_name*/ "SoundEqualizerModifierData",
    /*struct_size*/ sizeof(SoundEqualizerModifierData),
    /*init_data*/ sound_equalizermodifier_init_data,
    /*free_data*/ sound_equalizermodifier_free,
    /*copy_data*/ sound_equalizermodifier_copy_data,
    /*apply*/ nullptr,
    /*panel_register*/ sound_equalizermodifier_register,
    /*blend_write*/ sound_equalizermodifier_write,
    /*blend_read*/ sound_equalizermodifier_read,
};

};  // namespace blender::seq
