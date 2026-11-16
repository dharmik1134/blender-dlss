/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 *
 * Scene audio timelines: the Sequences of Scenes, the entries of their strips and speakers,
 * retiming, and the publication of timeline versions that readers mix.
 */

#include <memory>
#include <mutex>
#include <optional>

#include "BLI_map.hh"
#include "BLI_math_rotation_c.hh"
#include "BLI_set.hh"
#include "BLI_threads.hh"
#include "BLI_vector.hh"

#include "DNA_anim_types.h"
#include "DNA_object_types.h"
#include "DNA_scene_types.h"
#include "DNA_sequence_types.h"
#include "DNA_sound_types.h"
#include "DNA_speaker_types.h"

#ifdef WITH_AUDASPACE
#  include <devices/DeviceManager.h>
#  include <devices/IHandle.h>
#endif

#include "BKE_scene_runtime.hh"
#include "BKE_sound.hh"
#include "BKE_sound_sample.hh"

#include "sound_animateable_time_stretch_pitch_scale.hh"
#include "sound_intern.hh"
#include "sound_sequence.hh"
#include "sound_sequence_entry.hh"

#include "DEG_depsgraph_query.hh"

#include "SEQ_iterator.hh"
#include "SEQ_sequencer.hh"
#include "SEQ_sound.hh"

#ifdef WITH_PYTHON
#  include "BPY_extern.hh"
#endif

namespace blender {

#ifdef WITH_AUDASPACE

namespace bke {

/* A value of an animated property that is written for other frames than the evaluated one, like
 * the retiming of strips. */
struct SoundPropertyWrite {
  int frame_start;
  int frame_end;
  float value;
  /* Written with #bke::sound::AnimateableProperty::writeConstantRange, otherwise only for the
   * start. */
  bool constant_range;

  bool operator==(const SoundPropertyWrite &other) const = default;
};

/* The retiming writes of an entry's pitch or time stretch, see #sound_retiming_apply. */
struct SoundRetimingTrack {
  /* The time-stretch sound that the writes are for, nullptr for the pitch. */
  AUD_Sound sound;
  /* The time stretch with the applied writes, nullptr for the pitch, which the entry keeps. */
  std::shared_ptr<bke::sound::AnimateableProperty> track;
  /* The writes of the current track, and of the evaluated frame. */
  Vector<SoundPropertyWrite> applied;
  Vector<SoundPropertyWrite> writes;
};

/**
 * Retiming writes the values of all frames of the pitch or time stretch of strips. Evaluation
 * collects them per entry, #sound_retiming_apply replaces the track of the entry's state with a
 * copy that has them when they changed. Readers read the tracks of the published versions, also
 * while the render records versions.
 */
struct SoundRetiming {
  Map<AUD_SequenceEntry, SoundRetimingTrack> pitch;
  Map<AUD_SequenceEntry, SoundRetimingTrack> time_stretch;
};

}  // namespace bke

static void sound_entry_state_apply(const AUD_Sequence &sequence,
                                    const AUD_SequenceEntry &entry,
                                    bke::sound::EntryState state)
{
  const std::shared_ptr<const bke::sound::EntryState> old_state = entry->getState();
  if (state.sound != old_state->sound || !state.time_stretch) {
    /* A time-stretch sound starts with its own time stretch, see #sound_retiming_apply. */
    state.time_stretch = nullptr;
#  ifdef WITH_RUBBERBAND
    if (const std::shared_ptr<bke::sound::AnimateableTimeStretchPitchScale> time_stretch =
            std::dynamic_pointer_cast<bke::sound::AnimateableTimeStretchPitchScale>(state.sound))
    {
      state.time_stretch = time_stretch->getAnimProperty(bke::sound::AP_TIME_STRETCH);
    }
#  endif
  }
  if (*old_state != state) {
    sequence->setEntryState(entry, std::make_shared<const bke::sound::EntryState>(state));
  }
}

static void sound_property_write_apply(bke::sound::AnimateableProperty &property,
                                       const bke::SoundPropertyWrite &write)
{
  if (write.constant_range) {
    property.writeConstantRange(&write.value, write.frame_start, write.frame_end);
  }
  else {
    property.write(&write.value, write.frame_start, 1);
  }
}

/* Change the state of an entry of the Scene's Sequence that is read when mixing. Readers mix it
 * once it is published. */
static void sound_entry_update(const Scene *scene,
                               const AUD_SequenceEntry &entry,
                               const FunctionRef<void(bke::sound::EntryState &state)> fn)
{
  sound_verify_evaluated_id(&scene->id);
  bke::sound::EntryState state = *entry->getState();
  fn(state);
  sound_entry_state_apply(scene->runtime->audio.sound_scene, entry, state);
}

static AUD_SequenceEntry sound_entry_add(const Scene *scene, bke::sound::EntryState state)
{
  const AUD_Sequence &sequence = scene->runtime->audio.sound_scene;
  AUD_SequenceEntry entry(sequence->add(state.sound, state.begin, state.end, state.skip));
  state.pitch = entry->getState()->pitch;
  sound_entry_state_apply(sequence, entry, std::move(state));
  return entry;
}

/* Change the state of the Scene's Sequence that is read when mixing, apart from its FPS. Readers
 * mix it once it is published. */
static void sound_sequence_update(const Scene *scene,
                                  const FunctionRef<void(bke::sound::SequenceState &state)> fn)
{
  sound_verify_evaluated_id(&scene->id);
  bke::sound::Sequence &sequence = *scene->runtime->audio.sound_scene;
  bke::sound::SequenceState state = *sequence.getState();
  fn(state);
  if (*sequence.getState() != state) {
    sequence.setState(std::make_shared<const bke::sound::SequenceState>(state));
  }
}

/* Change the FPS of the Scene's Sequence, which readers read with the animated properties. Readers
 * use it once it is published, also while recording, see #bke::SoundRecording. */
static void sound_sequence_fps_update(const Scene *scene, const float fps)
{
  sound_verify_evaluated_id(&scene->id);
  const AUD_Sequence &sequence = scene->runtime->audio.sound_scene;
  if (sequence->getFPS() != fps) {
    sequence->setFPS(fps);
  }
}

/* Collect a retiming write of the evaluated frame, see #bke::SoundRetiming. */
static void sound_retiming_write(const Scene *scene,
                                 const AUD_SequenceEntry &entry,
                                 const AUD_Sound &time_stretch_sound,
                                 const bke::SoundPropertyWrite &write)
{
  sound_verify_evaluated_id(&scene->id);
  std::shared_ptr<bke::SoundRetiming> &retiming = scene->runtime->audio.retiming;
  if (!retiming) {
    retiming = std::make_shared<bke::SoundRetiming>();
  }
  bke::SoundRetimingTrack &track = time_stretch_sound ?
                                       retiming->time_stretch.lookup_or_add_default(entry) :
                                       retiming->pitch.lookup_or_add_default(entry);
  if (time_stretch_sound && track.sound != time_stretch_sound) {
    /* Writes extend the time stretch of the sound. */
    track.sound = time_stretch_sound;
    track.track = nullptr;
    track.applied.clear();
    track.writes.clear();
  }
  track.writes.append(write);
}

/**
 * Give entries of the Scene's Sequence the retiming that evaluation wrote, see
 * #bke::SoundRetiming. Tracks are only copied when their writes changed. Entries that were not
 * retimed keep their tracks.
 */
static void sound_retiming_apply(const Scene *scene)
{
  const std::shared_ptr<bke::SoundRetiming> &retiming = scene->runtime->audio.retiming;
  if (!retiming) {
    return;
  }
  const auto apply_writes = [](bke::sound::AnimateableProperty &property,
                               const bke::SoundRetimingTrack &track) {
    for (const bke::SoundPropertyWrite &write : track.writes) {
      sound_property_write_apply(property, write);
    }
  };
  retiming->pitch.remove_if([&](const auto &item) {
    bke::SoundRetimingTrack &track = item.value;
    /* Entries that are not retimed anymore, e.g. removed ones, are not kept. */
    if (track.writes.is_empty()) {
      return true;
    }
    if (track.writes != track.applied) {
      std::shared_ptr<bke::sound::AnimateableProperty> pitch =
          item.key->getState()->pitch->clone();
      apply_writes(*pitch, track);
      sound_entry_update(
          scene, item.key, [&](bke::sound::EntryState &state) { state.pitch = std::move(pitch); });
      track.applied = std::move(track.writes);
    }
    track.writes.clear();
    return false;
  });
  retiming->time_stretch.remove_if([&](const auto &item) {
    bke::SoundRetimingTrack &track = item.value;
    if (track.writes.is_empty()) {
      return true;
    }
#  ifdef WITH_RUBBERBAND
    if (!track.track) {
      track.track = std::static_pointer_cast<bke::sound::AnimateableTimeStretchPitchScale>(
                        track.sound)
                        ->getAnimProperty(bke::sound::AP_TIME_STRETCH);
    }
#  endif
    if (track.writes != track.applied) {
      track.track = track.track->clone();
      apply_writes(*track.track, track);
      track.applied = std::move(track.writes);
    }
    track.writes.clear();
    if (item.key->getState()->sound == track.sound) {
      sound_entry_update(scene, item.key, [&](bke::sound::EntryState &state) {
        state.time_stretch = track.track;
      });
    }
    return false;
  });
}

/* Like #bke::sound::SequenceEntry::getSoundRange with the FPS of the Scene, see
 * #sound_retiming_apply. */
bool sound_entry_sound_range(const Scene *scene,
                             const AUD_SequenceEntry &entry,
                             const double begin,
                             const double end,
                             double &r_sound_begin,
                             double &r_sound_end)
{
  /* The entry belongs to the scene's sequence. */
  const float fps = scene->runtime->audio.sound_scene->getFPS();
  return entry->getSoundRange(begin, end, fps, r_sound_begin, r_sound_end);
}

/* Call \a fn for each Scene used by Scene strips of the Scene, directly or indirectly, once. */
void sound_foreach_nested_scene(const Scene *scene_eval,
                                Set<const Scene *> &visited_scenes,
                                const FunctionRef<void(Scene &scene)> fn)
{
  if (scene_eval->ed == nullptr) {
    return;
  }
  seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
    if (strip->type == STRIP_TYPE_SCENE && strip->scene != nullptr &&
        DEG_is_evaluated(strip->scene) && visited_scenes.add(strip->scene))
    {
      fn(*strip->scene);
      sound_foreach_nested_scene(strip->scene, visited_scenes, fn);
    }
    return true;
  });
}

void BKE_sound_create_scene(Scene *scene)
{
  sound_verify_evaluated_id(&scene->id);

  /* should be done in version patch, but this gets called before */
  if (scene->r.frs_sec_base == 0) {
    scene->r.frs_sec_base = 1;
  }

  bke::SceneAudioRuntime &audio = scene->runtime->audio;

  aud::Specs specs;
  specs.channels = aud::CHANNELS_STEREO;
  specs.rate = aud::RATE_48000;
  audio.sound_scene = std::make_shared<bke::sound::Sequence>(
      specs, scene->frames_per_second(), scene->audio.flag & AUDIO_MUTE);
  bke::sound::SequenceState state = *audio.sound_scene->getState();
  state.speed_of_sound = scene->audio.speed_of_sound;
  state.doppler_factor = scene->audio.doppler_factor;
  state.distance_model = aud::DistanceModel(scene->audio.distance_model);
  audio.sound_scene->setState(std::make_shared<const bke::sound::SequenceState>(state));
  audio.playback_handle = nullptr;
  audio.sound_scrub_handle = nullptr;
  audio.speaker_handles.clear();
  audio.animation_write_state = bke::AudioAnimationWriteState::Normal;
  sound_clear_scene_audio_animation_cache_state(audio);
}

void BKE_sound_destroy_scene(Scene *scene)
{
  bke::SceneAudioRuntime &audio = scene->runtime->audio;
  if (audio.playback_handle) {
    audio.playback_handle->stop();
    audio.playback_handle.reset();
  }
  if (audio.sound_scrub_handle) {
    audio.sound_scrub_handle->stop();
    audio.sound_scrub_handle.reset();
  }
  for (AUD_SequenceEntry handle : audio.speaker_handles) {
    audio.sound_scene->remove(handle);
  }
  audio.speaker_handles.clear();
  audio.sound_scene.reset();
  audio.animation_write_state = bke::AudioAnimationWriteState::Normal;
  sound_clear_scene_audio_animation_cache_state(audio);
}

void BKE_sound_mute_scene(Scene *scene, bool muted)
{
  sound_verify_evaluated_id(&scene->id);
  if (scene->runtime->audio.sound_scene) {
    sound_sequence_update(scene, [&](bke::sound::SequenceState &state) { state.muted = muted; });
  }
}

void BKE_sound_update_fps(Main *bmain, Scene *scene)
{
  sound_verify_evaluated_id(&scene->id);

  if (scene->runtime->audio.sound_scene) {
    sound_sequence_fps_update(scene, float(scene->frames_per_second()));
  }

  seq::sound_update_length(bmain, scene);
}

void BKE_sound_update_scene_listener(Scene *scene)
{
  sound_verify_evaluated_id(&scene->id);

  sound_sequence_update(scene, [&](bke::sound::SequenceState &state) {
    state.speed_of_sound = scene->audio.speed_of_sound;
    state.doppler_factor = scene->audio.doppler_factor;
    state.distance_model = aud::DistanceModel(scene->audio.distance_model);
  });
}

AUD_SequenceEntry BKE_sound_scene_add_scene_sound(Scene *scene, Strip *strip)
{
  sound_verify_evaluated_id(&scene->id);
  if (strip->scene && scene != strip->scene) {
    int startframe = strip->left_handle();
    int endframe = strip->right_handle(scene);
    int frameskip = strip->startofs + strip->anim_startofs;
    const double fps = scene->frames_per_second();
    return sound_entry_add(scene,
                           {strip->scene->runtime->audio.sound_scene,
                            startframe / fps,
                            endframe / fps,
                            frameskip / fps});
  }
  return nullptr;
}

AUD_SequenceEntry BKE_sound_add_scene_sound(Scene *scene, Strip *strip)
{
  sound_verify_evaluated_id(&scene->id);
  /* Happens when sequence's sound data-block was removed. */
  if (strip->sound == nullptr) {
    return nullptr;
  }
  sound_verify_evaluated_id(&strip->sound->id);

  int startframe = strip->left_handle();
  int endframe = strip->right_handle(scene);
  int frameskip = strip->startofs + strip->anim_startofs;

  const double fps = scene->frames_per_second();
  const double offset_time = strip->sound->offset_time + strip->sound_offset - frameskip / fps;
  if (offset_time >= 0.0f) {
    return sound_entry_add(scene,
                           {BKE_sound_playback_handle_get(strip->sound),
                            startframe / fps + offset_time,
                            endframe / fps,
                            0.0f});
  }
  return sound_entry_add(scene,
                         {BKE_sound_playback_handle_get(strip->sound),
                          startframe / fps,
                          endframe / fps,
                          -offset_time});
}

void BKE_sound_remove_scene_sound(Scene *scene, AUD_SequenceEntry handle)
{
  sound_verify_evaluated_id(&scene->id);
  /* Readers mix the entry until the removal is published. */
  scene->runtime->audio.sound_scene->remove(handle);
}

void BKE_sound_mute_scene_sound(const Scene *scene, AUD_SequenceEntry handle, bool mute)
{
  sound_entry_update(scene, handle, [&](bke::sound::EntryState &state) { state.muted = mute; });
}

void BKE_sound_move_scene_sound(const Scene *scene,
                                AUD_SequenceEntry handle,
                                int startframe,
                                int endframe,
                                int frameskip,
                                double audio_offset)
{
  sound_verify_evaluated_id(&scene->id);
  const double fps = scene->frames_per_second();
  const double offset_time = audio_offset - frameskip / fps;
  sound_entry_update(scene, handle, [&](bke::sound::EntryState &state) {
    state.begin = startframe / fps;
    state.end = endframe / fps;
    state.skip = -offset_time;
    if (offset_time >= 0.0f) {
      state.begin += offset_time;
      state.skip = 0.0;
    }
  });
}

void BKE_sound_move_scene_sound_defaults(Scene *scene, Strip *strip)
{
  sound_verify_evaluated_id(&scene->id);
  if (strip->runtime->scene_sound) {
    double offset_time = 0.0f;
    if (strip->sound != nullptr) {
      offset_time = strip->sound->offset_time + strip->sound_offset;
    }
    BKE_sound_move_scene_sound(scene,
                               strip->runtime->scene_sound,
                               strip->left_handle(),
                               strip->right_handle(scene),
                               strip->startofs + strip->anim_startofs,
                               offset_time);
  }
}

void BKE_sound_update_scene_sound(const Scene *scene, AUD_SequenceEntry handle, bSound *sound)
{
  BKE_sound_update_sequence_handle(scene, handle, BKE_sound_playback_handle_get(sound));
}

template<typename T>
static void set_audaspace_anim_property(std::shared_ptr<T> sound,
                                        bke::sound::AnimateablePropertyType type,
                                        const int frame,
                                        float *value,
                                        bool animated)
{
  bke::sound::AnimateableProperty *prop = sound->getAnimProperty(type);
  /* Keep framed values of an audio animation cache. Check and write atomically. */
  std::lock_guard<aud::ILockable> lock(*prop);
  if (frame >= 0 && (animated || prop->isAnimated())) {
    prop->write(value, frame, 1);
  }
  else if (!prop->isAnimated()) {
    /* Also animated values that can't be written for a frame, unless framed values are kept. */
    prop->write(value);
  }
}

void BKE_sound_set_scene_volume(Scene *scene, float volume)
{
  BKE_sound_set_scene_volume_at_frame(scene, scene->r.cfra, volume);
}

void BKE_sound_set_scene_volume_at_frame(Scene *scene, const int frame, float volume)
{
  sound_verify_evaluated_id(&scene->id);
  if (scene->runtime->audio.sound_scene == nullptr) {
    return;
  }
  const bool animated = (scene->audio.flag & AUDIO_VOLUME_ANIMATED) != 0 ||
                        scene->runtime->audio.animation_write_state ==
                            bke::AudioAnimationWriteState::Bake;
  set_audaspace_anim_property(
      scene->runtime->audio.sound_scene, bke::sound::AP_VOLUME, frame, &volume, animated);
}

void BKE_sound_set_scene_sound_volume_at_frame(AUD_SequenceEntry handle,
                                               const int frame,
                                               float volume,
                                               bool animated)
{
  set_audaspace_anim_property(handle, bke::sound::AP_VOLUME, frame, &volume, animated);
}

void BKE_sound_set_scene_sound_pitch_at_frame(const Scene *scene,
                                              AUD_SequenceEntry handle,
                                              const int frame,
                                              float pitch)
{
  if (frame >= 0) {
    sound_retiming_write(scene, handle, nullptr, {frame, frame + 1, pitch, false});
  }
}

void BKE_sound_set_scene_sound_pitch_constant_range(
    const Scene *scene, AUD_SequenceEntry handle, int frame_start, int frame_end, float pitch)
{
  frame_start = max_ii(0, frame_start);
  frame_end = max_ii(0, frame_end);
  sound_retiming_write(scene, handle, nullptr, {frame_start, frame_end, pitch, true});
}

void BKE_sound_set_scene_sound_pan_at_frame(AUD_SequenceEntry handle,
                                            const int frame,
                                            float pan,
                                            bool animated)
{
  set_audaspace_anim_property(handle, bke::sound::AP_PANNING, frame, &pan, animated);
}

static void sound_update_base(Scene *scene, Object *object, Set<AUD_SequenceEntry> &new_set)
{
  Speaker *speaker;
  float quat[4];

  sound_verify_evaluated_id(&scene->id);
  sound_verify_evaluated_id(&object->id);

  if ((object->type != OB_SPEAKER) || !object->adt) {
    return;
  }

  for (NlaTrack &track : object->adt->nla_tracks) {
    for (NlaStrip &strip : track.strips) {
      if (strip.type != NLASTRIP_TYPE_SOUND) {
        continue;
      }
      speaker = (Speaker *)object->data;

      bke::NlaStripRuntime &strip_runtime = strip.runtime_get();

      if ((strip_runtime.speaker_handle != nullptr) &&
          scene->runtime->audio.speaker_handles.remove(strip_runtime.speaker_handle))
      {
        if (speaker->sound) {
          sound_entry_update(
              scene, strip_runtime.speaker_handle, [&](bke::sound::EntryState &state) {
                state.begin = double(strip.start) / scene->frames_per_second();
                state.end = FLT_MAX;
                state.skip = 0.0;
              });
        }
        else {
          BKE_sound_remove_scene_sound(scene, strip_runtime.speaker_handle);
          strip_runtime.speaker_handle = nullptr;
        }
      }
      else {
        if (speaker->sound) {
          bke::sound::EntryState state{BKE_sound_playback_handle_get(speaker->sound),
                                       double(strip.start) / scene->frames_per_second(),
                                       FLT_MAX,
                                       0.0};
          state.relative = false;
          strip_runtime.speaker_handle = sound_entry_add(scene, state);
        }
      }

      if (strip_runtime.speaker_handle) {
        new_set.add(strip_runtime.speaker_handle);

        mat4_to_quat(quat, object->object_to_world().ptr());
        float3 location = object->object_to_world().location();
        set_audaspace_anim_property(
            strip_runtime.speaker_handle, bke::sound::AP_LOCATION, scene->r.cfra, location, true);
        set_audaspace_anim_property(
            strip_runtime.speaker_handle, bke::sound::AP_ORIENTATION, scene->r.cfra, quat, true);
        set_audaspace_anim_property(strip_runtime.speaker_handle,
                                    bke::sound::AP_VOLUME,
                                    scene->r.cfra,
                                    &speaker->volume,
                                    true);
        set_audaspace_anim_property(strip_runtime.speaker_handle,
                                    bke::sound::AP_PITCH,
                                    scene->r.cfra,
                                    &speaker->pitch,
                                    true);
        sound_entry_update(
            scene, strip_runtime.speaker_handle, [&](bke::sound::EntryState &entry) {
              entry.sound = BKE_sound_playback_handle_get(speaker->sound);
              entry.muted = (strip.flag & NLASTRIP_FLAG_MUTED) || (speaker->flag & SPK_MUTED);
              entry.volume_max = speaker->volume_max;
              entry.volume_min = speaker->volume_min;
              entry.distance_max = speaker->distance_max;
              entry.distance_reference = speaker->distance_reference;
              entry.attenuation = speaker->attenuation;
              entry.cone_angle_outer = speaker->cone_angle_outer;
              entry.cone_angle_inner = speaker->cone_angle_inner;
              entry.cone_volume_outer = speaker->cone_volume_outer;
            });
      }
    }
  }
}

void BKE_sound_update_scene(Depsgraph *depsgraph, Scene *scene)
{
  sound_verify_evaluated_id(&scene->id);

#  ifdef WITH_PYTHON
  if (scene->runtime->audio.animation_write_state == bke::AudioAnimationWriteState::Normal) {
    const std::optional<uint64_t> frame_change_handlers_hash =
        BPY_app_handlers_frame_change_identity();
    if (scene->runtime->audio.animation_cache_frame_change_handlers_hash !=
        frame_change_handlers_hash)
    {
      /* Handler lists are not depsgraph inputs. Detect policy changes at the normal audio update
       * boundary so the next consumer update can discard an incompatible cache. */
      scene->runtime->audio.animation_cache_dirty = true;
    }
  }
#  endif

  /* Audio of Scenes used by Scene strips is read with their own FPS, which
   * #BKE_scene_update_sound only updates for this Scene. */
  Set<const Scene *> visited_scenes = {scene};
  sound_foreach_nested_scene(scene, visited_scenes, [](Scene &nested_scene) {
    if (nested_scene.runtime->audio.sound_scene) {
      sound_sequence_fps_update(&nested_scene, float(nested_scene.frames_per_second()));
      sound_retiming_apply(&nested_scene);
    }
  });
  if (scene->runtime->audio.sound_scene) {
    sound_retiming_apply(scene);
  }
  sound_update_scene_objects(depsgraph, scene);

  sound_publish_scene(scene);
}

/**
 * Publish the state of the Sequences of the Scene and of the Scenes used by its Scene strips that
 * the last changes left, which readers mix, see #bke::sound::SequenceData::publish. Call it
 * from the thread that changes the Sequences, after all changes of an evaluation. Versions of
 * Scenes used by Scene strips are published with the Scene, so that readers mix them with the
 * same evaluation.
 */
void sound_publish_scene(Scene *scene)
{
  if (!scene->runtime->audio.sound_scene) {
    return;
  }
  /* Replaced versions are destroyed here. */
  scene->runtime->audio.sound_scene->publish();

  /* Destroy removed entries that readers and replaced versions stopped using here instead of on a
   * mixing thread. */
  Set<const Scene *> visited_scenes = {scene};
  sound_foreach_nested_scene(scene, visited_scenes, [](Scene &nested_scene) {
    if (nested_scene.runtime->audio.sound_scene) {
      nested_scene.runtime->audio.sound_scene->releaseRemovedEntries();
    }
  });
  scene->runtime->audio.sound_scene->releaseRemovedEntries();
}

/* Speakers and the listener of the Scene. */
void sound_update_scene_objects(Depsgraph *depsgraph, Scene *scene)
{
  Set<AUD_SequenceEntry> new_set;
  float quat[4];

  /* cheap test to skip looping over all objects (no speakers is a common case) */
  if (DEG_id_type_any_exists(depsgraph, ID_SPK)) {
    DEGObjectIterSettings deg_iter_settings = {nullptr};
    deg_iter_settings.depsgraph = depsgraph;
    deg_iter_settings.flags = DEG_ITER_OBJECT_FLAG_LINKED_DIRECTLY |
                              DEG_ITER_OBJECT_FLAG_LINKED_INDIRECTLY |
                              DEG_ITER_OBJECT_FLAG_LINKED_VIA_SET;
    DEG_OBJECT_ITER_BEGIN (&deg_iter_settings, object) {
      sound_update_base(scene, object, new_set);
    }
    DEG_OBJECT_ITER_END;
  }

  bke::SceneAudioRuntime &audio = scene->runtime->audio;
  for (AUD_SequenceEntry handle : audio.speaker_handles) {
    BKE_sound_remove_scene_sound(scene, handle);
  }
  audio.speaker_handles.clear();

  if (scene->camera) {
    mat4_to_quat(quat, scene->camera->object_to_world().ptr());
    float3 location = scene->camera->object_to_world().location();
    set_audaspace_anim_property(
        audio.sound_scene, bke::sound::AP_LOCATION, scene->r.cfra, location, true);
    set_audaspace_anim_property(
        audio.sound_scene, bke::sound::AP_ORIENTATION, scene->r.cfra, quat, true);
  }

  audio.speaker_handles = new_set;
}

#  ifdef WITH_RUBBERBAND
AUD_Sound BKE_sound_ensure_time_stretch_effect(const Strip *strip, float fps)
{
  seq::StripRuntime &runtime = *strip->runtime;

  /* If we already have a time stretch effect with the same frame-rate, use that. */
  if (runtime.sound_time_stretch != nullptr && runtime.sound_time_stretch_fps == fps) {
    return runtime.sound_time_stretch;
  }

  /* Otherwise create the time stretch effect. */
  runtime.clear_sound_time_stretch();
  runtime.sound_time_stretch = AUD_Sound(
      new bke::sound::AnimateableTimeStretchPitchScale(BKE_sound_playback_handle_get(strip->sound),
                                                       fps,
                                                       1.0f,
                                                       1.0f,
                                                       aud::StretcherQuality::HIGH,
                                                       false));
  runtime.sound_time_stretch_fps = fps;
  return runtime.sound_time_stretch;
}

void BKE_sound_set_scene_sound_time_stretch_at_frame(const Scene *scene,
                                                     AUD_SequenceEntry handle,
                                                     AUD_Sound sound_handle,
                                                     int frame,
                                                     float time_stretch)
{
  if (frame >= 0) {
    sound_retiming_write(scene, handle, sound_handle, {frame, frame + 1, time_stretch, false});
  }
}

void BKE_sound_set_scene_sound_time_stretch_constant_range(const Scene *scene,
                                                           AUD_SequenceEntry handle,
                                                           AUD_Sound sound_handle,
                                                           int frame_start,
                                                           int frame_end,
                                                           float time_stretch)
{
  frame_start = max_ii(0, frame_start);
  frame_end = max_ii(0, frame_end);
  sound_retiming_write(scene, handle, sound_handle, {frame_start, frame_end, time_stretch, true});
}
#  endif /* WITH_RUBBERBAND */

#endif

void BKE_sound_update_sequence_handle(const Scene *scene,
                                      AUD_SequenceEntry handle,
                                      AUD_Sound sound_handle)
{
#ifdef WITH_AUDASPACE
  sound_entry_update(
      scene, handle, [&](bke::sound::EntryState &state) { state.sound = sound_handle; });
#else
  UNUSED_VARS(scene, handle, sound_handle);
#endif
}

}  // namespace blender
