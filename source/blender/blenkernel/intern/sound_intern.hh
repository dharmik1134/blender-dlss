/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 *
 * Declarations shared by the implementation files of sounds and Scene audio: `sound.cc`,
 * `sound_timeline.cc`, `sound_animation.cc` and `sound_render.cc`.
 */

#pragma once

#include "DEG_depsgraph_query.hh"

#include "DNA_ID.h"

#ifdef WITH_AUDASPACE
#  include <climits>
#  include <memory>

#  include "BLI_bounds_types.hh"
#  include "BLI_function_ref.hh"
#  include "BLI_set.hh"
#  include "BLI_span.hh"

#  include "BKE_scene_runtime.hh"
#  include "BKE_sound_types.hh"

#  include "sound_animateable_property.hh"

namespace aud {
class IReader;
}  // namespace aud
#endif

struct Depsgraph;
struct Main;
struct Scene;

namespace blender {

BLI_INLINE void sound_verify_evaluated_id(const ID *id)
{
  UNUSED_VARS_NDEBUG(id);
  /* This is a bit tricky and not quite reliable, but good enough check.
   *
   * We don't want audio system handles to be allocated on an original data-blocks, and only want
   * them to be allocated on a data-blocks which are result of dependency graph evaluation.
   *
   * Data-blocks which are covered by a copy-on-evaluation system of dependency graph will have
   * ID_TAG_COPIED_ON_EVAL tag set on them.
   *
   * Additionally, we also allow data-blocks outside of main database. Those can not be "original"
   * and could be used as a temporary evaluated result during operations like baking.
   *
   * NOTE: We consider ID evaluated if ANY of those flags is set. We do NOT require ALL of them.
   */
  BLI_assert(id->tag & (ID_TAG_COPIED_ON_EVAL | ID_TAG_NO_MAIN));
}

#ifdef WITH_AUDASPACE

struct SoundSceneAudioProperties {
  bool scene_volume = false;
  Set<AUD_SequenceEntry> strip_volumes;
  Set<AUD_SequenceEntry> strip_pans;

  bool is_empty() const
  {
    return !scene_volume && strip_volumes.is_empty() && strip_pans.is_empty();
  }
};

/* Current value of a property, which shares ownership of its Sequence or entry. */
struct SoundPropertyValue {
  std::shared_ptr<bke::sound::AnimateableProperty> property;
  float value;
  /* Values of earlier frames are not read by audio. */
  int read_start = INT_MIN;
  /* ID of the entry of the property, -1 for the volume of the Sequence. */
  int entry_id = -1;
  bke::sound::AnimateablePropertyType type = bke::sound::AP_VOLUME;
};

/* sound.cc */

AUD_Device sound_mixdown_device(const Scene *scene,
                                const std::shared_ptr<aud::IReader> &reader,
                                const aud::DeviceSpecs &specs,
                                int start,
                                float volume);
bool sound_animation_is_playing(Main *bmain);

/* sound_timeline.cc */

bool sound_entry_sound_range(const Scene *scene,
                             const AUD_SequenceEntry &entry,
                             double begin,
                             double end,
                             double &r_sound_begin,
                             double &r_sound_end);
void sound_foreach_nested_scene(const Scene *scene_eval,
                                Set<const Scene *> &visited_scenes,
                                FunctionRef<void(Scene &scene)> fn);
void sound_publish_scene(Scene *scene);
void sound_update_scene_objects(Depsgraph *depsgraph, Scene *scene);

/* sound_animation.cc */

void sound_write_scene_audio_properties_at_frame(Scene *scene_eval,
                                                 const SoundSceneAudioProperties &properties,
                                                 int frame);
void sound_clear_scene_audio_animation_cache_state(bke::SceneAudioRuntime &audio);
void sound_prepare_scene_audio_animation(
    Depsgraph *depsgraph, Scene *scene_eval, Bounds<int> frames, bool sample_scene, int64_t work);
void sound_foreach_nested_scene_evaluated_value(Depsgraph *depsgraph,
                                                FunctionRef<void(Scene &nested_scene_eval,
                                                                 Span<int> reference,
                                                                 const SoundPropertyValue &value,
                                                                 Bounds<int> frames)> fn);
bke::sound::AnimateableProperty &sound_reference_property(Scene &scene_eval,
                                                          Span<int> reference,
                                                          int entry_id,
                                                          bke::sound::AnimateablePropertyType type,
                                                          float value);
void sound_reset_scene_audio_animation_no_lock(Scene *scene);
void sound_reset_scene_audio_animation(Scene *scene);
void sound_discard_scene_audio_animation_cache(Depsgraph *depsgraph, Scene *scene);

#endif

}  // namespace blender
