/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 *
 * Audio animation: preparation, caching and invalidation of the animated audio properties of
 * Scenes, also of Scenes used by Scene strips.
 */

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "BLI_array.hh"
#include "BLI_bounds.hh"
#include "BLI_map.hh"
#include "BLI_set.hh"
#include "BLI_span.hh"
#include "BLI_vector.hh"

#include "DNA_anim_types.h"
#include "DNA_scene_types.h"
#include "DNA_sequence_types.h"

#ifdef WITH_AUDASPACE
#  include <devices/DeviceManager.h>
#  include <devices/IHandle.h>
#endif

#include "BKE_anim_data.hh"
#include "BKE_animsys.hh"
#include "BKE_main.hh"
#include "BKE_scene.hh"
#include "BKE_scene_runtime.hh"
#include "BKE_sound.hh"
#include "BKE_sound_sample.hh"

#include "sound_intern.hh"
#include "sound_sequence.hh"
#include "sound_sequence_entry.hh"

#include "DEG_depsgraph.hh"
#include "DEG_depsgraph_query.hh"

#include "RNA_access.hh"
#include "RNA_path.hh"
#include "RNA_prototypes.hh"

#include "SEQ_iterator.hh"
#include "SEQ_sequencer.hh"
#include "SEQ_sound.hh"

#ifdef WITH_PYTHON
#  include "BPY_extern.hh"
#endif

namespace blender {

#ifdef WITH_AUDASPACE

namespace bke {

/* See #BKE_sound_audio_animation_use. */
struct SoundAnimationUse {};

}  // namespace bke

static Scene *sound_original_scene(const Scene *scene)
{
  return const_cast<Scene *>(DEG_get_original(scene));
}

static bool sound_scene_strip_uses_sequencer(const Strip *strip)
{
  return strip->type == STRIP_TYPE_SCENE && strip->scene != nullptr &&
         (strip->flag & SEQ_SCENE_STRIPS) && strip->scene->ed != nullptr;
}

static bool sound_strip_has_audio(const Strip *strip)
{
  if (strip->type == STRIP_TYPE_SOUND) {
    return strip->sound != nullptr;
  }
  if (strip->type == STRIP_TYPE_SCENE) {
    return strip->scene != nullptr;
  }
  return false;
}

static std::optional<std::string> sound_audio_animation_path(PointerRNA &ptr, const char *property)
{
  PropertyRNA *prop = RNA_struct_find_property(&ptr, property);
  if (prop == nullptr) {
    return std::nullopt;
  }
  return RNA_path_from_ID_to_property(&ptr, prop);
}

enum class SoundAudioPropertyAnimation {
  None,
  Direct,
  Driven,
};

/* RNA paths of the evaluated #Scene's F-Curves of array index 0. */
struct SoundSceneAnimatedPaths {
  Set<StringRef> animated;
  Set<StringRef> driven;
  /* Number of F-Curves visited by Action and NLA evaluation. */
  int fcurves_num = 0;
};

static SoundSceneAnimatedPaths sound_scene_animated_paths(Scene *scene_eval)
{
  sound_verify_evaluated_id(&scene_eval->id);
  SoundSceneAnimatedPaths paths;
  BKE_fcurves_id_cb(&scene_eval->id, [&](ID * /*id*/, FCurve *fcurve) {
    if (fcurve->driver == nullptr) {
      paths.fcurves_num++;
    }
    if (fcurve->array_index == 0) {
      paths.animated.add(fcurve->rna_path());
      if (fcurve->driver != nullptr) {
        paths.driven.add(fcurve->rna_path());
      }
    }
  });
  return paths;
}

static SoundAudioPropertyAnimation sound_audio_property_animation(
    const SoundSceneAnimatedPaths &paths, const std::optional<std::string> &path)
{
  if (!path) {
    return SoundAudioPropertyAnimation::None;
  }
  if (paths.driven.contains(*path)) {
    return SoundAudioPropertyAnimation::Driven;
  }
  return paths.animated.contains(*path) ? SoundAudioPropertyAnimation::Direct :
                                          SoundAudioPropertyAnimation::None;
}

struct SoundSceneAudioAnimationClassification {
  SoundSceneAudioProperties direct;
  SoundSceneAudioProperties driven;
  /* RNA paths of the directly animated properties, used to only evaluate those when sampling. */
  Set<std::string> direct_paths;
};

static SoundAudioPropertyAnimation sound_audio_property_animation_combine(
    const SoundAudioPropertyAnimation a, const SoundAudioPropertyAnimation b)
{
  if (a == SoundAudioPropertyAnimation::Driven || b == SoundAudioPropertyAnimation::Driven) {
    return SoundAudioPropertyAnimation::Driven;
  }
  if (a == SoundAudioPropertyAnimation::Direct || b == SoundAudioPropertyAnimation::Direct) {
    return SoundAudioPropertyAnimation::Direct;
  }
  return SoundAudioPropertyAnimation::None;
}

enum class SoundStripAudioProperty {
  Volume,
  Pan,
};

static void sound_audio_property_classification_add(
    SoundSceneAudioAnimationClassification &classification,
    const SoundAudioPropertyAnimation animation,
    const AUD_SequenceEntry &handle,
    const SoundStripAudioProperty property)
{
  SoundSceneAudioProperties *properties = nullptr;
  if (animation == SoundAudioPropertyAnimation::Direct) {
    properties = &classification.direct;
  }
  else if (animation == SoundAudioPropertyAnimation::Driven) {
    properties = &classification.driven;
  }
  if (properties == nullptr) {
    return;
  }

  if (property == SoundStripAudioProperty::Volume) {
    properties->strip_volumes.add(handle);
  }
  else {
    properties->strip_pans.add(handle);
  }
}

static Bounds<int> sound_strip_audible_frames(const Scene *scene, const Strip *strip);

/* Classify the audio properties of the Scene and of its strips that can be heard during
 * \a frames, all strips if not given. */
static SoundSceneAudioAnimationClassification sound_scene_audio_animation_classify(
    const SoundSceneAnimatedPaths &paths,
    Scene *scene_eval,
    const std::optional<Bounds<int>> &frames = std::nullopt)
{
  SoundSceneAudioAnimationClassification classification;

  PointerRNA scene_ptr = RNA_id_pointer_create(&scene_eval->id);
  const std::optional<std::string> scene_volume_path = sound_audio_animation_path(scene_ptr,
                                                                                  "audio_volume");
  const SoundAudioPropertyAnimation scene_volume = sound_audio_property_animation(
      paths, scene_volume_path);
  classification.direct.scene_volume = scene_volume == SoundAudioPropertyAnimation::Direct;
  classification.driven.scene_volume = scene_volume == SoundAudioPropertyAnimation::Driven;
  if (scene_volume == SoundAudioPropertyAnimation::Direct) {
    classification.direct_paths.add(*scene_volume_path);
  }

  if (scene_eval->ed == nullptr) {
    return classification;
  }

  seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
    if (!sound_strip_has_audio(strip) || strip->runtime == nullptr ||
        strip->runtime->scene_sound == nullptr)
    {
      return true;
    }
    if (frames) {
      const Bounds<int> audible_frames = sound_strip_audible_frames(scene_eval, strip);
      if (audible_frames.max < frames->min || audible_frames.min > frames->max) {
        return true;
      }
    }
    PointerRNA strip_ptr = RNA_pointer_create_discrete(&scene_eval->id, RNA_Strip, strip);

    const std::optional<std::string> volume_path = sound_audio_animation_path(strip_ptr, "volume");
    const SoundAudioPropertyAnimation strip_volume = sound_audio_property_animation(paths,
                                                                                    volume_path);
    SoundAudioPropertyAnimation volume = strip_volume;
    std::optional<std::string> meta_volume_path;
    SoundAudioPropertyAnimation meta_volume = SoundAudioPropertyAnimation::None;
    if (Strip *meta = seq::lookup_meta_by_strip(scene_eval->ed, strip)) {
      PointerRNA meta_ptr = RNA_pointer_create_discrete(&scene_eval->id, RNA_Strip, meta);
      meta_volume_path = sound_audio_animation_path(meta_ptr, "volume");
      meta_volume = sound_audio_property_animation(paths, meta_volume_path);
      volume = sound_audio_property_animation_combine(volume, meta_volume);
    }
    if (volume == SoundAudioPropertyAnimation::Direct) {
      if (strip_volume == SoundAudioPropertyAnimation::Direct) {
        classification.direct_paths.add(*volume_path);
      }
      if (meta_volume == SoundAudioPropertyAnimation::Direct) {
        classification.direct_paths.add(*meta_volume_path);
      }
    }
    sound_audio_property_classification_add(
        classification, volume, strip->runtime->scene_sound, SoundStripAudioProperty::Volume);

    const std::optional<std::string> pan_path = sound_audio_animation_path(strip_ptr, "pan");
    const SoundAudioPropertyAnimation pan = sound_audio_property_animation(paths, pan_path);
    if (pan == SoundAudioPropertyAnimation::Direct) {
      classification.direct_paths.add(*pan_path);
    }
    sound_audio_property_classification_add(
        classification, pan, strip->runtime->scene_sound, SoundStripAudioProperty::Pan);
    return true;
  });
  return classification;
}

void sound_write_scene_audio_properties_at_frame(Scene *scene_eval,
                                                 const SoundSceneAudioProperties &properties,
                                                 const int frame)
{
  if (properties.scene_volume) {
    BKE_sound_set_scene_volume(scene_eval, scene_eval->audio.volume);
  }
  if (scene_eval->ed == nullptr ||
      (properties.strip_volumes.is_empty() && properties.strip_pans.is_empty()))
  {
    return;
  }

  seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
    if (strip->runtime == nullptr || strip->runtime->scene_sound == nullptr) {
      return true;
    }
    const AUD_SequenceEntry &handle = strip->runtime->scene_sound;
    if (properties.strip_volumes.contains(handle)) {
      float volume = strip->volume;
      if (const Strip *meta = seq::lookup_meta_by_strip(scene_eval->ed, strip)) {
        volume *= meta->volume;
      }
      BKE_sound_set_scene_sound_volume_at_frame(handle, frame, volume, true);
    }
    if (properties.strip_pans.contains(handle)) {
      BKE_sound_set_scene_sound_pan_at_frame(handle, frame, strip->pan, true);
    }
    return true;
  });
}

static void sound_evaluate_scene_audio_animation(Depsgraph *depsgraph,
                                                 Scene *scene_eval,
                                                 const float ctime,
                                                 const Set<ParsedRNAPathRef> &rna_paths)
{
  if (scene_eval->adt == nullptr) {
    return;
  }
  const AnimationEvalContext anim_eval_context = BKE_animsys_eval_context_construct(depsgraph,
                                                                                    ctime);
  BKE_animsys_evaluate_action_nla(
      {scene_eval->id, *scene_eval->adt}, anim_eval_context, false, &rna_paths);
}

static void sound_sync_scene_audio_current_frame(Depsgraph *depsgraph, Scene *scene_eval)
{
  if (scene_eval->ed != nullptr) {
    seq::eval_strips(depsgraph, scene_eval, &scene_eval->ed->seqbase);
  }
  /* Speaker handles are owned by the root Scene of the depsgraph. Nested Scene speakers are also
   * present in that graph and are updated as part of the root Scene; updating them against a child
   * Scene would reassign their handles to a different Audaspace Scene. The frame-change handlers
   * are not checked, the cache is outdated or was just stored with them, and Python can't be
   * called while the audio device is locked. */
  if (scene_eval == DEG_get_evaluated_scene(depsgraph)) {
    sound_update_scene_objects(depsgraph, scene_eval);
  }
  BKE_sound_set_scene_volume_at_frame(
      scene_eval, BKE_sound_scene_audio_frame(depsgraph, scene_eval), scene_eval->audio.volume);
}

struct SoundAnimationBakeRequest {
  Scene *scene_eval;
  /* Frames to add to the cache. */
  int frame_start;
  int frame_end;
  /* Add the frames to the frames stored in the cache instead of starting it again. */
  bool extend;
  /* Discard the stored animation instead of adding to it. */
  bool reset;
};

/* Whether sorted frame ranges contain the frames. */
static bool sound_frame_ranges_contain(const Span<Bounds<int>> ranges, const Bounds<int> frames)
{
  return std::any_of(ranges.begin(), ranges.end(), [&](const Bounds<int> &range) {
    return range.min <= frames.min && range.max >= frames.max;
  });
}

/* Add frames to sorted frame ranges, joining the ones that overlap or follow each other. */
static void sound_frame_ranges_add(Vector<Bounds<int>> &ranges, const Bounds<int> frames)
{
  ranges.append(frames);
  std::sort(ranges.begin(), ranges.end(), [](const Bounds<int> &a, const Bounds<int> &b) {
    return a.min < b.min;
  });
  int64_t last = 0;
  for (const int64_t i : ranges.index_range().drop_front(1)) {
    if (int64_t(ranges[i].min) <= int64_t(ranges[last].max) + 1) {
      ranges[last].max = std::max(ranges[last].max, ranges[i].max);
    }
    else {
      ranges[++last] = ranges[i];
    }
  }
  ranges.resize(last + 1);
}

/* The parts of the frames that sorted frame ranges don't contain. */
static Vector<Bounds<int>> sound_frame_ranges_missing(const Span<Bounds<int>> ranges,
                                                      const Bounds<int> frames)
{
  Vector<Bounds<int>> missing;
  int64_t start = frames.min;
  for (const Bounds<int> &range : ranges) {
    if (range.max < start) {
      continue;
    }
    if (range.min > frames.max) {
      break;
    }
    if (range.min > start) {
      missing.append({int(start), range.min - 1});
    }
    start = int64_t(range.max) + 1;
  }
  if (start <= frames.max) {
    missing.append({int(start), frames.max});
  }
  return missing;
}

static bool sound_scene_audio_animation_cache_has_data(const bke::SceneAudioRuntime &audio)
{
  return !audio.cached_animation_frames.is_empty();
}

/* Readers of the stored audio animation other than audio devices: renders that record into it
 * and readers of #BKE_sound_audio_animation_use. Changes only mark the caches as outdated while
 * they read it. */
static bool sound_scene_audio_animation_is_read(const bke::SceneAudioRuntime &audio)
{
  return !audio.recording.expired() || !audio.animation_use.expired();
}

void sound_clear_scene_audio_animation_cache_state(bke::SceneAudioRuntime &audio)
{
  audio.animation_cache_dirty = true;
  audio.animation_cache_type = bke::AudioAnimationCacheType::None;
  audio.animation_cache_frame_change_handlers_hash.reset();
  audio.cached_animation_frames.clear();
}

static std::optional<uint64_t> sound_frame_change_handlers_hash()
{
#  ifdef WITH_PYTHON
  return BPY_app_handlers_frame_change_identity();
#  else
  return std::nullopt;
#  endif
}

static bool sound_scene_audio_animation_cache_is_compatible(
    const bke::SceneAudioRuntime &audio,
    const std::optional<uint64_t> &frame_change_handlers_hash,
    const Span<Bounds<int>> frames)
{
  return !audio.animation_cache_dirty &&
         ELEM(audio.animation_cache_type,
              bke::AudioAnimationCacheType::Automatic,
              bke::AudioAnimationCacheType::Explicit) &&
         std::all_of(frames.begin(),
                     frames.end(),
                     [&](const Bounds<int> &range) {
                       return sound_frame_ranges_contain(audio.cached_animation_frames, range);
                     }) &&
         audio.animation_cache_frame_change_handlers_hash == frame_change_handlers_hash;
}

static bool sound_scene_audio_animation_cache_can_extend(
    const bke::SceneAudioRuntime &audio, const std::optional<uint64_t> &frame_change_handlers_hash)
{
  return !audio.animation_cache_dirty &&
         audio.animation_cache_type == bke::AudioAnimationCacheType::Automatic &&
         audio.animation_cache_frame_change_handlers_hash == frame_change_handlers_hash;
}

/* Frames that the cache of the Scene misses to cover \a frames. A clean Automatic cache grows by
 * the frames it misses. Otherwise the cache starts again at the frames, the values stored by a
 * clean Automatic cache remain valid and are kept until they are sampled again. */
static void sound_scene_audio_animation_requests(
    Scene *scene_eval,
    const Span<Bounds<int>> frames,
    const std::optional<uint64_t> &frame_change_handlers_hash,
    Vector<SoundAnimationBakeRequest> &r_requests)
{
  if (!DEG_is_evaluated(scene_eval)) {
    return;
  }
  const bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
  if (sound_scene_audio_animation_cache_is_compatible(audio, frame_change_handlers_hash, frames)) {
    return;
  }
  if (!sound_scene_audio_animation_cache_can_extend(audio, frame_change_handlers_hash)) {
    /* Readers of recorded audio still use the stored values of earlier frames. */
    const bool reset = !sound_scene_audio_animation_is_read(audio);
    for (const int64_t i : frames.index_range()) {
      r_requests.append({scene_eval, frames[i].min, frames[i].max, i > 0, reset && i == 0});
    }
    return;
  }
  for (const Bounds<int> &range : frames) {
    for (const Bounds<int> &missing :
         sound_frame_ranges_missing(audio.cached_animation_frames, range))
    {
      r_requests.append({scene_eval, missing.min, missing.max, true, false});
    }
  }
}

/**
 * Collect the frames of the Scene and of the Scenes used by its Scene strips that are played
 * during \a frame_start to \a frame_end of the Scene. The frames of a Scene are kept as separate
 * ranges, Scene strips can play distant parts of the same Scene.
 */
static bool sound_collect_scene_audio_animation_ranges(Scene *scene_eval,
                                                       const int frame_start,
                                                       const int frame_end,
                                                       Set<const Scene *> &scene_path,
                                                       Map<Scene *, Vector<Bounds<int>>> &r_ranges)
{
  if (!scene_path.add(scene_eval)) {
    return true;
  }
  Vector<Bounds<int>> &ranges = r_ranges.lookup_or_add_default(scene_eval);
  const Vector<Bounds<int>> missing = sound_frame_ranges_missing(ranges, {frame_start, frame_end});
  sound_frame_ranges_add(ranges, {frame_start, frame_end});

  bool success = true;
  if (DEG_is_evaluated(scene_eval) && scene_eval->ed != nullptr) {
    for (const Bounds<int> &frames : missing) {
      seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
        if (!sound_scene_strip_uses_sequencer(strip) || strip->runtime == nullptr ||
            strip->runtime->scene_sound == nullptr)
        {
          return true;
        }
        /* Use the evaluated audio handle: Sequencer image timing clamps to content length and
         * handles reversal differently. The audio bounds already include trimming, Meta bounds
         * and the Scene start offset. Audaspace integrates the actual retiming pitch samples. */
        const double fps = scene_eval->frames_per_second();
        double sound_start, sound_end;
        if (sound_entry_sound_range(scene_eval,
                                    strip->runtime->scene_sound,
                                    frames.min / fps,
                                    (double(frames.max) + 1.0) / fps,
                                    sound_start,
                                    sound_end))
        {
          const double child_fps = strip->scene->frames_per_second();
          const double child_start = std::floor(sound_start * child_fps);
          const double child_end = std::ceil(sound_end * child_fps);
          if (!std::isfinite(child_start) || !std::isfinite(child_end) || child_start < INT_MIN ||
              child_end >= INT_MAX)
          {
            success = false;
            return false;
          }
          success = sound_collect_scene_audio_animation_ranges(
              strip->scene, int(child_start), int(child_end), scene_path, r_ranges);
          if (!success) {
            return false;
          }
        }
        return true;
      });
      if (!success) {
        break;
      }
    }
  }
  scene_path.remove(scene_eval);
  return success;
}

/* Scenes used by Scene strips that don't play their sequencer, and not used by any Scene strip
 * that does. Their caches are discarded, so that they use their evaluated values again. */
static void sound_collect_live_only_scenes(Scene *scene_eval,
                                           Set<const Scene *> &sequencer_scenes,
                                           Set<Scene *> &r_live_only_scenes)
{
  if (!DEG_is_evaluated(scene_eval) || scene_eval->ed == nullptr) {
    return;
  }
  seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
    if (strip->type != STRIP_TYPE_SCENE || strip->scene == nullptr) {
      return true;
    }
    if (!sound_scene_strip_uses_sequencer(strip)) {
      r_live_only_scenes.add(strip->scene);
    }
    else if (sequencer_scenes.add(strip->scene)) {
      sound_collect_live_only_scenes(strip->scene, sequencer_scenes, r_live_only_scenes);
    }
    return true;
  });
}

static Vector<Scene *> sound_live_only_scenes_with_cache(Scene *scene_eval)
{
  Set<const Scene *> sequencer_scenes = {scene_eval};
  Set<Scene *> live_only_scenes;
  sound_collect_live_only_scenes(scene_eval, sequencer_scenes, live_only_scenes);
  Vector<Scene *> scenes;
  for (Scene *live_only_scene_eval : live_only_scenes) {
    if (sequencer_scenes.contains(live_only_scene_eval) || !DEG_is_evaluated(live_only_scene_eval))
    {
      continue;
    }
    const bke::SceneAudioRuntime &audio = live_only_scene_eval->runtime->audio;
    if (audio.animation_cache_type != bke::AudioAnimationCacheType::None ||
        sound_scene_audio_animation_cache_has_data(audio))
    {
      scenes.append(live_only_scene_eval);
    }
  }
  return scenes;
}

static void sound_discard_live_only_scene_audio_animation_cache(Scene *scene_eval)
{
  bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
  const bke::AudioAnimationWriteState old_write_state = audio.animation_write_state;
  audio.animation_write_state = bke::AudioAnimationWriteState::Normal;
  sound_reset_scene_audio_animation(scene_eval);
  BKE_sound_set_scene_volume(scene_eval, scene_eval->audio.volume);
  sound_clear_scene_audio_animation_cache_state(audio);
  audio.animation_write_state = old_write_state;
}

static void sound_store_scene_audio_animation_cache(
    Scene *scene_eval,
    const Bounds<int> frames,
    const bool extend,
    const std::optional<uint64_t> &frame_change_handlers_hash,
    const bke::AudioAnimationCacheType cache_type)
{
  bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
  audio.animation_cache_dirty = false;
  audio.animation_cache_type = cache_type;
  audio.animation_cache_frame_change_handlers_hash = frame_change_handlers_hash;
  if (!extend) {
    audio.cached_animation_frames.clear();
  }
  if (frames.min <= frames.max) {
    sound_frame_ranges_add(audio.cached_animation_frames, frames);
  }
}

bool sound_animation_is_playing(Main *bmain)
{
  for (const bScreen *screen = bmain->screens.first(); screen;
       screen = static_cast<const bScreen *>(screen->id.next))
  {
    if (screen->animtimer) {
      return true;
    }
  }
  return false;
}

static bool sound_animation_pause_playback(Scene *scene_eval)
{
  if (!DEG_is_evaluated(scene_eval) || !scene_eval->runtime->audio.playback_handle ||
      scene_eval->runtime->audio.playback_handle->getStatus() != aud::STATUS_PLAYING)
  {
    return false;
  }
  BKE_sound_stop_scene(scene_eval);
  return true;
}

static void sound_animation_resume_playback(Scene *scene_eval, const bool was_playing)
{
  if (!was_playing) {
    return;
  }
  if (DEG_is_evaluated(scene_eval)) {
    BKE_sound_play_scene(scene_eval);
  }
}

/* Stage only the directly animated scalar properties without changing Audaspace. Commit only
 * after sampling has succeeded for every Scene. Batch writes also avoid repeatedly
 * reallocating and copying Audaspace's frame buffer as it grows one frame at a time. */
struct SoundAnimationSamples {
  bke::sound::AnimateableProperty *property;
  float *value;
  float *multiplier = nullptr;
  /* Directly animated RNA paths that the value depends on. */
  Vector<ParsedRNAPath<>> paths;
  int first_frame = 0;
  int last_frame = 0;
  /* Sampled values, starting at #first_frame. Allocated for the frames that the work allows. */
  Vector<float> values;
  /* Values of earlier frames are not read by audio, they are discarded. */
  int read_start = INT_MIN;
  /* Value at the current frame, used for frames that are not sampled when the cache is reset. */
  float current_value = 0.0f;
};

/* Frame range in which a strip can be heard, including interpolation padding. */
static Bounds<int> sound_strip_audible_frames(const Scene *scene, const Strip *strip)
{
  const Bounds<int> frames = seq::sound_bounds_get(scene, strip);
  return {frames.min - 1, frames.max + 1};
}

/* Frames of a property that get the value of another frame, which reading them returns, see
 * #sound_animation_hold_filled_frames. */
struct SoundAnimationHeldFrames {
  bke::sound::AnimateableProperty *property;
  /* Read when the samples of earlier requests of the same preparation are written. */
  int frame;
  Bounds<int> frames;
};

struct SoundPreparedAnimation {
  SoundAnimationBakeRequest request;
  SoundSceneAudioAnimationClassification classification;
  Vector<SoundAnimationSamples> samples;
  /* Written before the samples. */
  Vector<SoundAnimationHeldFrames> held_frames;
  /* Current values of properties of Scenes used by Scene strips that are not sampled, written as
   * static values when the cache is reset. */
  Vector<std::pair<bke::sound::AnimateableProperty *, float>> static_values;
};

static void sound_collect_scene_audio_values(Scene *scene_eval,
                                             const SoundSceneAudioProperties &properties,
                                             Vector<SoundPropertyValue> &r_values)
{
  const AUD_Sequence &sound_scene = scene_eval->runtime->audio.sound_scene;
  if (properties.scene_volume && sound_scene) {
    r_values.append({std::shared_ptr<bke::sound::AnimateableProperty>(
                         sound_scene, sound_scene->getAnimProperty(bke::sound::AP_VOLUME)),
                     scene_eval->audio.volume});
  }
  if (scene_eval->ed == nullptr) {
    return;
  }
  seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
    if (strip->runtime == nullptr || strip->runtime->scene_sound == nullptr) {
      return true;
    }
    const AUD_SequenceEntry &handle = strip->runtime->scene_sound;
    const bool volume = properties.strip_volumes.contains(handle);
    const bool pan = properties.strip_pans.contains(handle);
    if (!volume && !pan) {
      return true;
    }
    const int read_start = sound_strip_audible_frames(scene_eval, strip).min - 1;
    if (volume) {
      const Strip *meta = seq::lookup_meta_by_strip(scene_eval->ed, strip);
      r_values.append({std::shared_ptr<bke::sound::AnimateableProperty>(
                           handle, handle->getAnimProperty(bke::sound::AP_VOLUME)),
                       strip->volume * (meta ? meta->volume : 1.0f),
                       read_start,
                       handle->getID(),
                       bke::sound::AP_VOLUME});
    }
    if (pan) {
      r_values.append({std::shared_ptr<bke::sound::AnimateableProperty>(
                           handle, handle->getAnimProperty(bke::sound::AP_PANNING)),
                       strip->pan,
                       read_start,
                       handle->getID(),
                       bke::sound::AP_PANNING});
    }
    return true;
  });
}

static void sound_collect_scene_audio_static_values(
    Scene *scene_eval,
    const SoundSceneAudioProperties &properties,
    Vector<std::pair<bke::sound::AnimateableProperty *, float>> &r_values)
{
  Vector<SoundPropertyValue> values;
  sound_collect_scene_audio_values(scene_eval, properties, values);
  for (const SoundPropertyValue &value : values) {
    r_values.append({value.property.get(), value.value});
  }
}

/* Sampling a property value takes about as long as the filtered Action and NLA evaluation takes
 * to skip this many F-Curves, which it does for every F-Curve of the Scene at every frame. */
#  define SOUND_ANIMATION_SKIPPED_FCURVES_PER_VALUE 16
/* Sampling a property value takes about as long as Audaspace takes to fill this many frames
 * between the frames that a property stores and written ones. */
#  define SOUND_ANIMATION_FILLED_FRAMES_PER_VALUE 64

/**
 * Frames that the property stores once the samples of earlier requests of the same preparation are
 * written, see \a stored_frames. Writing other frames also fills the frames in between, see
 * #bke::sound::AnimateableProperty::write.
 */
static std::optional<Bounds<int>> sound_animation_stored_frames(
    bke::sound::AnimateableProperty &property,
    const bool reset,
    const Map<bke::sound::AnimateableProperty *, Bounds<int>> &stored_frames)
{
  if (const Bounds<int> *frames = stored_frames.lookup_ptr(&property)) {
    return *frames;
  }
  std::lock_guard<aud::ILockable> lock(property);
  if (reset || !property.isAnimated()) {
    return std::nullopt;
  }
  const int start = property.getBufferPosition();
  return Bounds<int>(start, int(start + int64_t(property.getBufferLength()) - 1));
}

/**
 * With limited work, writing samples doesn't let Audaspace fill frames, which it would do for any
 * number of frames at once: the frames between the stored frames and the written ones, and the
 * unknown frames after the written ones, which it would fill again whenever frames before them are
 * written (see #bke::sound::AnimateableProperty::getUnknownFramesAfter). They get the value that
 * reading them returns instead, as many as the work allows, next to the frames that keep their
 * values so that the others stay filled or unknown. Returns whether the samples can be written,
 * when all such frames got their value. A request that is shortened afterwards writes fewer
 * frames, the frames up to the held ones are filled, at most as many as the request has.
 */
static bool sound_animation_hold_filled_frames(
    bke::sound::AnimateableProperty &property,
    const Bounds<int> frames,
    const Bounds<int> stored_frames,
    int64_t &work,
    Map<bke::sound::AnimateableProperty *, Bounds<int>> &r_stored_frames,
    Vector<SoundAnimationHeldFrames> &r_held_frames)
{
  /* The frames that writing the samples fills, the frame whose value they get, and whether they
   * get it from their last frame, next to frames that keep their values. */
  Bounds<int> filled;
  int frame;
  bool from_end;
  if (int64_t(frames.min) > int64_t(stored_frames.max) + 1) {
    filled = {stored_frames.max + 1, frames.min - 1};
    frame = stored_frames.max;
    from_end = false;
  }
  else if (int64_t(frames.max) < int64_t(stored_frames.min) - 1) {
    filled = {frames.max + 1, stored_frames.min - 1};
    frame = stored_frames.min;
    from_end = true;
  }
  else if (frames.max >= stored_frames.min && frames.max < stored_frames.max) {
    /* Earlier requests of the preparation write earlier frames of the Scene, or the same values
     * into these unknown frames. */
    const int unknown = property.getUnknownFramesAfter(frames.max);
    if (unknown == 0) {
      return true;
    }
    filled = {frames.max + 1, frames.max + unknown};
    frame = filled.max;
    from_end = true;
  }
  else {
    return true;
  }
  const int64_t count = int64_t(filled.max) - filled.min + 1;
  const int64_t held = std::min(count,
                                std::min(std::max(work, int64_t(0)), count) *
                                    SOUND_ANIMATION_FILLED_FRAMES_PER_VALUE);
  if (held == 0) {
    return false;
  }
  const Bounds<int> held_frames = from_end ? Bounds<int>(int(filled.max - held + 1), filled.max) :
                                             Bounds<int>(filled.min, int(filled.min + held - 1));
  r_held_frames.append({&property, frame, held_frames});
  work -= (held + SOUND_ANIMATION_FILLED_FRAMES_PER_VALUE - 1) /
          SOUND_ANIMATION_FILLED_FRAMES_PER_VALUE;
  r_stored_frames.add_overwrite(&property, bounds::merge(stored_frames, held_frames));
  return held == count;
}

/**
 * Sample the requested frames, including the interpolation padding around them. \a work counts
 * sampled values, the skipped F-Curves and the frames that writing the values fills. Once it's
 * used up, the request is shortened, but at least its first frame is sampled. Values are only
 * allocated for the frames that are sampled. With \a hold_filled_frames, the frames that writing
 * samples fills get their values in parts first, see #sound_animation_hold_filled_frames. The
 * samples wait for a later preparation until then, the request is shortened to the frames before
 * them.
 */
static bool sound_sample_automatic_scene_audio_animation(
    Depsgraph *depsgraph,
    SoundPreparedAnimation &prepared,
    const std::optional<uint64_t> &frame_change_handlers_hash,
    Map<bke::sound::AnimateableProperty *, Bounds<int>> &r_stored_frames,
    int64_t &work,
    const bool hold_filled_frames)
{
  SoundAnimationBakeRequest &request = prepared.request;
  Scene *scene_eval = request.scene_eval;
  if (!DEG_is_evaluated(scene_eval)) {
    return false;
  }

  const int bake_start = request.frame_start > 0 ? request.frame_start - 1 : 0;
  /* Audaspace adds the signed-int position and count before calculating the buffer size.
   * Include padding and the leading gap in that check, then validate the allocation in bytes. */
  const int64_t buffer_frames = std::max(int64_t(request.frame_end) + 2, int64_t(0));
  if (buffer_frames > INT_MAX || uint64_t(buffer_frames) > SIZE_MAX / sizeof(float)) {
    return false;
  }
  const int bake_end = int(buffer_frames) - 1;

  const SoundSceneAnimatedPaths animated_paths = sound_scene_animated_paths(scene_eval);
  /* Driven values are written for all strips when the cache is reset. */
  prepared.classification = sound_scene_audio_animation_classify(
      animated_paths,
      scene_eval,
      request.reset ? std::nullopt : std::optional<Bounds<int>>({bake_start, bake_end}));
  const SoundSceneAudioProperties &direct = prepared.classification.direct;
  if (request.reset && scene_eval != DEG_get_evaluated_scene(depsgraph)) {
    /* Their evaluated values can't be written as framed values, keep them static instead. */
    sound_collect_scene_audio_static_values(
        scene_eval, prepared.classification.driven, prepared.static_values);
    if (frame_change_handlers_hash.has_value()) {
      sound_collect_scene_audio_static_values(scene_eval, direct, prepared.static_values);
    }
  }
  if (frame_change_handlers_hash.has_value() || direct.is_empty()) {
    return true;
  }
  const Set<std::string> &direct_paths = prepared.classification.direct_paths;

  auto add_samples = [&](bke::sound::AnimateableProperty *property,
                         float *value,
                         float *multiplier,
                         Vector<std::string> paths,
                         const Bounds<int> frames,
                         const int read_start) {
    const int first_frame = std::max(frames.min, bake_start);
    const int last_frame = std::min(frames.max, bake_end);
    const float current_value = *value * (multiplier ? *multiplier : 1.0f);
    if (first_frame > last_frame) {
      if (request.reset) {
        prepared.static_values.append({property, current_value});
      }
      return;
    }
    SoundAnimationSamples samples{property, value, multiplier, {}, first_frame, last_frame};
    samples.read_start = read_start;
    for (const std::string &path : paths) {
      samples.paths.append(*ParsedRNAPath<>::from_string(path));
    }
    samples.current_value = current_value;
    prepared.samples.append(std::move(samples));
  };

  if (direct.scene_volume && scene_eval->runtime->audio.sound_scene) {
    PointerRNA scene_ptr = RNA_id_pointer_create(&scene_eval->id);
    add_samples(scene_eval->runtime->audio.sound_scene->getAnimProperty(bke::sound::AP_VOLUME),
                &scene_eval->audio.volume,
                nullptr,
                {*sound_audio_animation_path(scene_ptr, "audio_volume")},
                {bake_start, bake_end},
                INT_MIN);
  }
  if (scene_eval->ed) {
    seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
      if (!strip->runtime || !strip->runtime->scene_sound) {
        return true;
      }
      const AUD_SequenceEntry &handle = strip->runtime->scene_sound;
      const bool sample_volume = direct.strip_volumes.contains(handle);
      const bool sample_pan = direct.strip_pans.contains(handle);
      if (!sample_volume && !sample_pan) {
        return true;
      }
      /* Only evaluate strip properties while the strip can be heard. Changing the strip timing
       * invalidates the cache. */
      const Bounds<int> frames = sound_strip_audible_frames(scene_eval, strip);
      PointerRNA strip_ptr = RNA_pointer_create_discrete(&scene_eval->id, RNA_Strip, strip);
      if (sample_volume) {
        Strip *meta = seq::lookup_meta_by_strip(scene_eval->ed, strip);
        Vector<std::string> paths;
        std::optional<std::string> path = sound_audio_animation_path(strip_ptr, "volume");
        if (path && direct_paths.contains(*path)) {
          paths.append(*path);
        }
        if (meta) {
          PointerRNA meta_ptr = RNA_pointer_create_discrete(&scene_eval->id, RNA_Strip, meta);
          path = sound_audio_animation_path(meta_ptr, "volume");
          if (path && direct_paths.contains(*path)) {
            paths.append(*path);
          }
        }
        add_samples(handle->getAnimProperty(bke::sound::AP_VOLUME),
                    &strip->volume,
                    meta ? &meta->volume : nullptr,
                    std::move(paths),
                    frames,
                    frames.min - 1);
      }
      if (sample_pan) {
        add_samples(handle->getAnimProperty(bke::sound::AP_PANNING),
                    &strip->pan,
                    nullptr,
                    {*sound_audio_animation_path(strip_ptr, "pan")},
                    frames,
                    frames.min - 1);
      }
      return true;
    });
  }

  /* The filtered evaluation only writes the sampled properties, restore their current values
   * afterwards. */
  const int current_scene_frame = scene_eval->r.cfra;
  const float current_scene_subframe = scene_eval->r.subframe;
  Vector<std::pair<float *, float>> current_values;
  for (const SoundAnimationSamples &samples : prepared.samples) {
    current_values.append({samples.value, *samples.value});
    if (samples.multiplier) {
      current_values.append({samples.multiplier, *samples.multiplier});
    }
  }

  Vector<std::pair<int, int>> sample_starts;
  Vector<std::pair<int, int>> sample_ends;
  for (const int i : prepared.samples.index_range()) {
    const SoundAnimationSamples &samples = prepared.samples[i];
    sample_starts.append({samples.first_frame, i});
    sample_ends.append({samples.last_frame, i});
  }
  std::sort(sample_starts.begin(), sample_starts.end());
  std::sort(sample_ends.begin(), sample_ends.end());
  const int64_t frame_work = animated_paths.fcurves_num /
                             SOUND_ANIMATION_SKIPPED_FCURVES_PER_VALUE;

  /* Shorten the request to the frames that the work allows before allocating the values. */
  Array<bool> deferred(prepared.samples.size(), false);
  Array<std::optional<Bounds<int>>> stored_before(prepared.samples.size());
  int deferred_start = INT_MAX;
  int64_t active_samples_num = 0;
  int64_t next_start = 0;
  int64_t next_end = 0;
  for (int frame = bake_start; frame <= bake_end && next_end < sample_ends.size(); frame++) {
    if (work <= 0 && frame > request.frame_start + 1) {
      /* The last sampled frame is the padding of the last requested frame. */
      request.frame_end = frame - 2;
      break;
    }
    for (; next_start < sample_starts.size() && sample_starts[next_start].first == frame;
         next_start++)
    {
      const int i = sample_starts[next_start].second;
      const SoundAnimationSamples &samples = prepared.samples[i];
      const Bounds<int> frames(samples.first_frame, samples.last_frame);
      std::optional<Bounds<int>> stored_frames = sound_animation_stored_frames(
          *samples.property, request.reset, r_stored_frames);
      if (stored_frames && hold_filled_frames) {
        if (!sound_animation_hold_filled_frames(*samples.property,
                                                frames,
                                                *stored_frames,
                                                work,
                                                r_stored_frames,
                                                prepared.held_frames))
        {
          deferred[i] = true;
          deferred_start = std::min(deferred_start, frame);
          continue;
        }
        stored_frames = r_stored_frames.lookup_default(samples.property, *stored_frames);
      }
      else if (stored_frames) {
        /* Audaspace fills the frames between the stored frames and the written ones. */
        const int64_t filled = std::max(int64_t(frames.min) - stored_frames->max - 1, int64_t(0)) +
                               std::max(int64_t(stored_frames->min) - frames.max - 1, int64_t(0));
        work -= filled / SOUND_ANIMATION_FILLED_FRAMES_PER_VALUE;
      }
      stored_before[i] = stored_frames;
      r_stored_frames.add_overwrite(
          samples.property, stored_frames ? bounds::merge(frames, *stored_frames) : frames);
      active_samples_num++;
    }
    if (active_samples_num > 0) {
      work -= frame_work + active_samples_num;
    }
    for (; next_end < sample_ends.size() && sample_ends[next_end].first == frame; next_end++) {
      if (!deferred[sample_ends[next_end].second]) {
        active_samples_num--;
      }
    }
  }
  const int sample_end = request.frame_end + 1;
  for (const int i : prepared.samples.index_range()) {
    SoundAnimationSamples &samples = prepared.samples[i];
    const int frames_num = std::min(samples.last_frame, sample_end) - samples.first_frame + 1;
    samples.values.resize(deferred[i] ? 0 : std::max(frames_num, 0));
    if (!deferred[i] && samples.last_frame > sample_end) {
      /* Later requests of the preparation find only the frames that are written. */
      const std::optional<Bounds<int>> &stored = stored_before[i];
      if (frames_num > 0) {
        const Bounds<int> written(samples.first_frame, sample_end);
        r_stored_frames.add_overwrite(samples.property,
                                      stored ? bounds::merge(written, *stored) : written);
      }
      else if (stored) {
        r_stored_frames.add_overwrite(samples.property, *stored);
      }
      else {
        r_stored_frames.remove(samples.property);
      }
    }
  }

  /* Evaluate only the paths of the samples that need the frame. Multiple samples can depend on
   * the same path, such as the volume of a Meta strip. */
  Map<ParsedRNAPathRef, int> path_users;
  Set<ParsedRNAPathRef> active_paths;
  Vector<int> active_samples;
  next_start = 0;
  next_end = 0;
  for (int frame = bake_start; frame <= sample_end && next_end < sample_ends.size(); frame++) {
    for (; next_start < sample_starts.size() && sample_starts[next_start].first == frame;
         next_start++)
    {
      const int i = sample_starts[next_start].second;
      if (deferred[i]) {
        continue;
      }
      active_samples.append(i);
      for (const ParsedRNAPathRef path : prepared.samples[i].paths) {
        if (path_users.lookup_or_add(path, 0)++ == 0) {
          active_paths.add(path);
        }
      }
    }
    if (!active_samples.is_empty()) {
      BKE_scene_frame_set(scene_eval, float(frame));
      sound_evaluate_scene_audio_animation(
          depsgraph, scene_eval, BKE_scene_ctime_get(scene_eval), active_paths);
      for (const int i : active_samples) {
        SoundAnimationSamples &samples = prepared.samples[i];
        const float multiplier = samples.multiplier ? *samples.multiplier : 1.0f;
        samples.values[frame - samples.first_frame] = *samples.value * multiplier;
      }
    }
    for (; next_end < sample_ends.size() && sample_ends[next_end].first == frame; next_end++) {
      const int i = sample_ends[next_end].second;
      if (deferred[i]) {
        continue;
      }
      active_samples.remove_first_occurrence_and_reorder(i);
      for (const ParsedRNAPathRef path : prepared.samples[i].paths) {
        if (--path_users.lookup(path) == 0) {
          active_paths.remove(path);
        }
      }
    }
  }
  if (deferred_start != INT_MAX) {
    request.frame_end = std::min(request.frame_end, deferred_start - 2);
  }
  scene_eval->r.cfra = current_scene_frame;
  scene_eval->r.subframe = current_scene_subframe;
  /* Also restores the NLA strip controls evaluated along with the sampled properties, at the time
   * of the graph's evaluation. */
  Set<ParsedRNAPathRef> sampled_paths;
  for (const SoundAnimationSamples &samples : prepared.samples) {
    for (const ParsedRNAPathRef path : samples.paths) {
      sampled_paths.add(path);
    }
  }
  sound_evaluate_scene_audio_animation(
      depsgraph, scene_eval, DEG_get_ctime(depsgraph), sampled_paths);
  for (const std::pair<float *, float> &current_value : current_values) {
    *current_value.first = current_value.second;
  }
  return true;
}

static void sound_write_automatic_scene_audio_animation(const SoundPreparedAnimation &prepared)
{
  for (const SoundAnimationHeldFrames &held : prepared.held_frames) {
    std::lock_guard<aud::ILockable> lock(*held.property);
    float value;
    held.property->read(held.frame, &value);
    held.property->writeConstantRange(&value, held.frames.min, held.frames.max + 1);
  }
  for (const SoundAnimationSamples &samples : prepared.samples) {
    if (!samples.values.is_empty()) {
      samples.property->write(
          samples.values.data(), samples.first_frame, int(samples.values.size()));
      samples.property->discardBefore(samples.read_start);
    }
  }
}

/* Write the animation after the cache was reset. Frames that aren't sampled use the current
 * values. */
static void sound_write_reset_scene_audio_animation(const SoundPreparedAnimation &prepared)
{
  for (const SoundAnimationSamples &samples : prepared.samples) {
    samples.property->write(&samples.current_value);
  }
  for (const std::pair<bke::sound::AnimateableProperty *, float> &value : prepared.static_values) {
    value.first->write(&value.second);
  }
  sound_write_automatic_scene_audio_animation(prepared);
}

static void sound_commit_automatic_scene_audio_animation(
    Depsgraph *depsgraph,
    const SoundPreparedAnimation &prepared,
    const std::optional<uint64_t> &frame_change_handlers_hash)
{
  Scene *scene_eval = prepared.request.scene_eval;
  bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
  /* Scenes used by Scene strips are not evaluated at their own frames, so only the graph's Scene
   * has values for its current frame. Other Scenes were written while holding the sound lock. */
  if (prepared.request.reset && scene_eval == DEG_get_evaluated_scene(depsgraph)) {
    const bke::AudioAnimationWriteState old_write_state = audio.animation_write_state;
    audio.animation_cache_dirty = true;
    sound_reset_scene_audio_animation(scene_eval);
    sound_write_reset_scene_audio_animation(prepared);
    audio.animation_write_state = bke::AudioAnimationWriteState::Bake;
    sound_write_scene_audio_properties_at_frame(
        scene_eval, prepared.classification.driven, BKE_scene_frame_get(scene_eval));
    if (frame_change_handlers_hash.has_value()) {
      sound_write_scene_audio_properties_at_frame(
          scene_eval, prepared.classification.direct, BKE_scene_frame_get(scene_eval));
    }
    audio.animation_write_state = old_write_state;
  }
  sound_store_scene_audio_animation_cache(
      scene_eval,
      {prepared.request.frame_start, prepared.request.frame_end},
      prepared.request.extend,
      frame_change_handlers_hash,
      bke::AudioAnimationCacheType::Automatic);
  if (prepared.request.reset) {
    sound_sync_scene_audio_current_frame(depsgraph, scene_eval);
  }
}

static void sound_collect_explicit_bake_scenes(Scene *scene_eval,
                                               Set<const Scene *> &visited_scenes,
                                               Vector<Scene *> &r_scenes)
{
  if (!visited_scenes.add(scene_eval)) {
    return;
  }

  if (!DEG_is_evaluated(scene_eval)) {
    return;
  }
  r_scenes.append(scene_eval);
  if (scene_eval->ed == nullptr) {
    return;
  }

  seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
    if (strip->type == STRIP_TYPE_SCENE && strip->scene != nullptr) {
      sound_collect_explicit_bake_scenes(strip->scene, visited_scenes, r_scenes);
    }
    return true;
  });
}

/* Only needed for an invalid range. Walk all reachable Scenes here so a failed mapping cannot
 * leave an unvisited child's stale animation active. Keep clean compatible Explicit caches. */
static void sound_discard_incompatible_scene_audio_animation(
    Depsgraph *depsgraph,
    Scene *scene_eval,
    const Map<Scene *, Vector<Bounds<int>>> &ranges,
    const std::optional<uint64_t> &frame_change_handlers_hash,
    const bool discard_scene = true)
{
  Set<const Scene *> visited_scenes;
  Vector<Scene *> scenes;
  sound_collect_explicit_bake_scenes(scene_eval, visited_scenes, scenes);
  const bool playback_was_playing = sound_animation_pause_playback(scene_eval);
  for (Scene *scene_eval_to_discard : scenes) {
    if (!discard_scene && scene_eval_to_discard == scene_eval) {
      continue;
    }
    const bke::SceneAudioRuntime &audio = scene_eval_to_discard->runtime->audio;
    if (sound_scene_audio_animation_is_read(audio)) {
      /* Readers of recorded audio still use the stored values. */
      continue;
    }
    const Vector<Bounds<int>> *frames = ranges.lookup_ptr(scene_eval_to_discard);
    if (audio.animation_cache_type != bke::AudioAnimationCacheType::Explicit ||
        !sound_scene_audio_animation_cache_is_compatible(
            audio,
            frame_change_handlers_hash,
            frames ? frames->as_span() : audio.cached_animation_frames.as_span()))
    {
      sound_discard_scene_audio_animation_cache(depsgraph, scene_eval_to_discard);
    }
  }
  sound_animation_resume_playback(scene_eval, playback_was_playing);
}

/**
 * Prepare the Automatic caches of the Scenes used by Scene strips of \a scene_eval to cover the
 * frames that the strips play during \a frames. Then prepare \a scene_eval itself if
 * \a sample_scene is set.
 * Its cache only grows when all nested Scenes cover the frames added to it, so that the frames of
 * a cache of the graph's Scene always include the animation of its nested Scenes.
 *
 * Sampling stops when \a work is used up, after at least one frame of each sampled Scene. Unless
 * \a work is INT64_MAX, Audaspace doesn't fill frames when writing the samples, see
 * #sound_animation_hold_filled_frames.
 */
void sound_prepare_scene_audio_animation(Depsgraph *depsgraph,
                                         Scene *scene_eval,
                                         const Bounds<int> frames,
                                         const bool sample_scene,
                                         int64_t work)
{
  const std::optional<uint64_t> frame_change_handlers_hash = sound_frame_change_handlers_hash();
  const bool limited = work != INT64_MAX;

  Vector<SoundAnimationBakeRequest> scene_requests;
  Vector<Bounds<int>> nested_frames = {frames};
  if (sample_scene) {
    sound_scene_audio_animation_requests(
        scene_eval, {frames}, frame_change_handlers_hash, scene_requests);
    if (scene_requests.is_empty()) {
      return;
    }
    nested_frames.clear();
    for (const SoundAnimationBakeRequest &scene_request : scene_requests) {
      nested_frames.append({scene_request.frame_start, scene_request.frame_end});
    }
  }

  Set<const Scene *> scene_path;
  Map<Scene *, Vector<Bounds<int>>> ranges;
  for (const Bounds<int> &nested : nested_frames) {
    if (!sound_collect_scene_audio_animation_ranges(
            scene_eval, nested.min, nested.max, scene_path, ranges))
    {
      sound_discard_incompatible_scene_audio_animation(
          depsgraph, scene_eval, ranges, frame_change_handlers_hash, sample_scene);
      return;
    }
  }

  /* Check compatibility only after all references have contributed their ranges. A global
   * visited set during traversal would miss both wider sibling references and their descendants.
   * Sort to always spend the work on the same Scenes first, keeping the order of their frames. */
  Vector<SoundAnimationBakeRequest> requests;
  for (const auto item : ranges.items()) {
    if (item.key != scene_eval) {
      sound_scene_audio_animation_requests(
          item.key, item.value, frame_change_handlers_hash, requests);
    }
  }
  std::stable_sort(requests.begin(),
                   requests.end(),
                   [](const SoundAnimationBakeRequest &a, const SoundAnimationBakeRequest &b) {
                     const int order = strcmp(a.scene_eval->id.name, b.scene_eval->id.name);
                     return order != 0 ?
                                order < 0 :
                                a.scene_eval->id.session_uid < b.scene_eval->id.session_uid;
                   });

  /* Frames that properties store once the samples of earlier requests are written. */
  Map<bke::sound::AnimateableProperty *, Bounds<int>> stored_frames;
  Vector<SoundPreparedAnimation> prepared;
  bool nested_complete = true;
  for (const SoundAnimationBakeRequest &request : requests) {
    SoundPreparedAnimation animation;
    animation.request = request;
    if (!sound_sample_automatic_scene_audio_animation(
            depsgraph, animation, frame_change_handlers_hash, stored_frames, work, limited))
    {
      sound_discard_incompatible_scene_audio_animation(
          depsgraph, scene_eval, ranges, frame_change_handlers_hash, sample_scene);
      return;
    }
    nested_complete &= animation.request.frame_end == request.frame_end;
    prepared.append(std::move(animation));
  }
  for (const SoundAnimationBakeRequest &scene_request : scene_requests) {
    SoundPreparedAnimation animation;
    animation.request = scene_request;
    if (!nested_complete) {
      if (!scene_request.reset) {
        break;
      }
      /* Discard outdated animation, but only add frames once nested Scenes cover them. */
      animation.request.frame_end = animation.request.frame_start - 1;
    }
    if (!sound_sample_automatic_scene_audio_animation(
            depsgraph, animation, frame_change_handlers_hash, stored_frames, work, limited))
    {
      sound_discard_incompatible_scene_audio_animation(
          depsgraph, scene_eval, ranges, frame_change_handlers_hash, sample_scene);
      return;
    }
    prepared.append(std::move(animation));
  }

  /* Commit only after every Scene has been sampled, so a failed child cannot publish a
   * partially sampled animation. Frames are published at once under the sound lock. Resetting the
   * graph's Scene also resets Speakers and the listener, that happens while playback is paused. */
  const Vector<Scene *> live_only_scenes = sound_live_only_scenes_with_cache(scene_eval);
  const bool reset_scene = !prepared.is_empty() &&
                           prepared.last().request.scene_eval == scene_eval &&
                           prepared.last().request.reset;
  const bool playback_was_playing = (reset_scene || !live_only_scenes.is_empty()) &&
                                    sound_animation_pause_playback(scene_eval);
  for (Scene *live_only_scene : live_only_scenes) {
    sound_discard_live_only_scene_audio_animation_cache(live_only_scene);
  }
  BKE_sound_lock();
  for (const SoundPreparedAnimation &animation : prepared) {
    if (!animation.request.reset) {
      sound_write_automatic_scene_audio_animation(animation);
    }
    else if (animation.request.scene_eval != scene_eval) {
      sound_reset_scene_audio_animation_no_lock(animation.request.scene_eval);
      sound_write_reset_scene_audio_animation(animation);
    }
  }
  BKE_sound_unlock();
  for (const SoundPreparedAnimation &animation : prepared) {
    sound_commit_automatic_scene_audio_animation(depsgraph, animation, frame_change_handlers_hash);
  }
  sound_animation_resume_playback(scene_eval, playback_was_playing);
}

/**
 * Call \a fn for every Scene strip of the Scene that plays the sequencer of its Scene during
 * \a begin to \a end (in seconds of the Scene's audio), with the frames of the played Scene whose
 * audio starts in that time, which can be none. Also for the Scene strips of the played Scenes.
 * \a reference holds the IDs of the entries of the Scene strips from the graph's Scene down to the
 * strip, see #bke::sound::SequenceData::getReferenceAnimProperty.
 */
static void sound_foreach_nested_scene_frames(
    Scene *scene_eval,
    const double begin,
    const double end,
    Set<const Scene *> &scene_path,
    Vector<int> &reference,
    const FunctionRef<void(Scene &nested_scene_eval, Span<int> reference, Bounds<int> frames)> fn)
{
  if (scene_eval->ed == nullptr) {
    return;
  }
  seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
    double sound_begin, sound_end;
    if (!sound_scene_strip_uses_sequencer(strip) || !DEG_is_evaluated(strip->scene) ||
        strip->runtime == nullptr || strip->runtime->scene_sound == nullptr ||
        !sound_entry_sound_range(
            scene_eval, strip->runtime->scene_sound, begin, end, sound_begin, sound_end) ||
        !scene_path.add(strip->scene))
    {
      return true;
    }
    reference.append(strip->runtime->scene_sound->getID());
    /* Tolerate rounding errors of frames that start at the begin or end. */
    constexpr double epsilon = 1e-6;
    const double fps = strip->scene->frames_per_second();
    const double first = std::max(std::ceil(sound_begin * fps - epsilon), 0.0);
    const double last = std::ceil(sound_end * fps - epsilon) - 1.0;
    if (last < INT_MAX) {
      fn(*strip->scene, reference, {int(std::min(first, last + 1.0)), int(last)});
    }
    sound_foreach_nested_scene_frames(
        strip->scene, sound_begin, sound_end, scene_path, reference, fn);
    reference.remove_last();
    scene_path.remove(strip->scene);
    return true;
  });
}

/**
 * Current values of the animated properties of a Scene used by Scene strips that are not sampled
 * at the frames that the strips play: driven ones, and directly animated ones while frame-change
 * handlers can change them. Only of strips that can be heard during \a frames.
 */
static void sound_collect_nested_scene_evaluated_values(Scene &scene_eval,
                                                        const Bounds<int> frames,
                                                        const bool has_frame_change_handlers,
                                                        Vector<SoundPropertyValue> &r_values)
{
  const SoundSceneAudioAnimationClassification classification =
      sound_scene_audio_animation_classify(
          sound_scene_animated_paths(&scene_eval), &scene_eval, frames);
  sound_collect_scene_audio_values(&scene_eval, classification.driven, r_values);
  if (has_frame_change_handlers) {
    sound_collect_scene_audio_values(&scene_eval, classification.direct, r_values);
  }
}

/**
 * Scenes used by Scene strips are evaluated at the frame of the graph's Scene, like for video.
 * Their direct animation follows the time that the strips play instead, see
 * #sound_prepare_scene_audio_animation. Call \a fn with the evaluated values of their other
 * animated properties and the frames that are played during the evaluated frame, so that audio of
 * the frame uses the values of its evaluation, like for the graph's Scene. Scene strips can play
 * the same frames during other frames of the graph's Scene, the values are stored per reference.
 */
void sound_foreach_nested_scene_evaluated_value(
    Depsgraph *depsgraph,
    const FunctionRef<void(Scene &nested_scene_eval,
                           Span<int> reference,
                           const SoundPropertyValue &value,
                           Bounds<int> frames)> fn)
{
  Scene *scene_eval = DEG_get_evaluated_scene(depsgraph);
  const double fps = scene_eval->frames_per_second();
  const double begin = scene_eval->r.cfra / fps;
  const double end = (scene_eval->r.cfra + 1) / fps;
  const bool has_frame_change_handlers = sound_frame_change_handlers_hash().has_value();
  Set<const Scene *> scene_path = {scene_eval};
  Vector<int> reference;
  sound_foreach_nested_scene_frames(
      scene_eval,
      begin,
      end,
      scene_path,
      reference,
      [&](Scene &nested_scene_eval, const Span<int> nested_reference, const Bounds<int> frames) {
        /* Also strips next to the frames, audio interpolates with their values. */
        Vector<SoundPropertyValue> values;
        sound_collect_nested_scene_evaluated_values(nested_scene_eval,
                                                    Bounds<int>(frames.min - 1, frames.max + 1),
                                                    has_frame_change_handlers,
                                                    values);
        for (const SoundPropertyValue &value : values) {
          fn(nested_scene_eval, nested_reference, value, frames);
        }
      });
}

/* The property that a reference reads instead of the property of the value, added with the value
 * if it doesn't exist yet. */
bke::sound::AnimateableProperty &sound_reference_property(
    Scene &scene_eval,
    const Span<int> reference,
    const int entry_id,
    const bke::sound::AnimateablePropertyType type,
    const float value)
{
  return *scene_eval.runtime->audio.sound_scene->addReferenceAnimProperty(
      std::vector<int>(reference.begin(), reference.end()), entry_id, type, value);
}

/* Values of a property of a Scene used by Scene strips for one reference, recorded by an Explicit
 * bake. */
struct SoundNestedBakeValues {
  Scene *scene_orig;
  Vector<int> reference;
  int entry_id;
  bke::sound::AnimateablePropertyType type;
  /* Value of the first evaluated frame during which the reference plays the Scene. */
  float first_value;
  Map<int, float> values;
};

/**
 * Write the recorded values into the caches that were prepared for the bake. Frames without a
 * recorded value keep the value of the frame before, earlier frames the first value, which audio
 * of the first frame is interpolated with.
 */
static void sound_write_nested_scene_bake_values(
    Depsgraph *depsgraph,
    const Map<std::pair<std::shared_ptr<bke::sound::AnimateableProperty>, Vector<int>>,
              SoundNestedBakeValues> &nested_values)
{
  BKE_sound_lock();
  for (const SoundNestedBakeValues &item : nested_values.values()) {
    Scene *scene_eval = DEG_get_evaluated(depsgraph, item.scene_orig);
    if (!DEG_is_evaluated(scene_eval)) {
      continue;
    }
    bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
    if (audio.animation_cache_dirty ||
        audio.animation_cache_type == bke::AudioAnimationCacheType::None)
    {
      continue;
    }
    bke::sound::AnimateableProperty &property = sound_reference_property(
        *scene_eval, item.reference, item.entry_id, item.type, item.first_value);
    property.write(&item.first_value);
    if (!item.values.is_empty()) {
      int first = INT_MAX;
      int last = INT_MIN;
      for (const int frame : item.values.keys()) {
        first = std::min(first, frame);
        last = std::max(last, frame);
      }
      Array<float> buffer(last - first + 1);
      buffer[0] = item.values.lookup(first);
      for (const int i : buffer.index_range().drop_front(1)) {
        buffer[i] = item.values.lookup_default(first + i, buffer[i - 1]);
      }
      property.write(buffer.data(), first, int(buffer.size()));
    }
    /* Only Explicit caches hold values that depend on the evaluation. */
    audio.animation_cache_type = bke::AudioAnimationCacheType::Explicit;
  }
  BKE_sound_unlock();
}

/* Playback prepares this many seconds of audio animation ahead of the current frame. This covers
 * the audio device buffer, interpolation and short delays of the playback steps, so that audio
 * rarely falls back to the current values. */
#  define SOUND_ANIMATION_PLAYBACK_SECONDS 1.0
/* Work that one playback step spends on preparing audio animation, see
 * #sound_sample_automatic_scene_audio_animation. Takes a few milliseconds. */
#  define SOUND_ANIMATION_PLAYBACK_WORK 16384

void sound_reset_scene_audio_animation_no_lock(Scene *scene)
{
  sound_verify_evaluated_id(&scene->id);

  const float default_location[3] = {0.0f, 0.0f, 0.0f};
  const float default_orientation[4] = {1.0f, 0.0f, 0.0f, 0.0f};
  const float default_value = 1.0f;
  /* #AnimateableProperty::reset() keeps the first value. Restore Audaspace's defaults before
   * rewriting the properties for the current scene. */

  /* Values recorded per reference to the Scenes used by Scene strips depend on the evaluation of
   * this Scene, see #sound_foreach_nested_scene_evaluated_value. */
  Set<const Scene *> visited_scenes = {scene};
  sound_foreach_nested_scene(scene, visited_scenes, [](Scene &nested_scene) {
    bke::SceneAudioRuntime &nested_audio = nested_scene.runtime->audio;
    if (nested_audio.sound_scene) {
      nested_audio.sound_scene->clearReferenceAnimProperties();
    }
    if (nested_audio.animation_cache_type == bke::AudioAnimationCacheType::Explicit) {
      nested_audio.animation_cache_dirty = true;
    }
  });

  if (scene->runtime->audio.sound_scene != nullptr) {
    scene->runtime->audio.sound_scene->clearReferenceAnimProperties();
    bke::sound::AnimateableProperty *volume = scene->runtime->audio.sound_scene->getAnimProperty(
        bke::sound::AP_VOLUME);
    volume->reset();
    bke::sound::AnimateableProperty *location = scene->runtime->audio.sound_scene->getAnimProperty(
        bke::sound::AP_LOCATION);
    location->reset();
    location->write(default_location);
    bke::sound::AnimateableProperty *orientation =
        scene->runtime->audio.sound_scene->getAnimProperty(bke::sound::AP_ORIENTATION);
    orientation->reset();
    orientation->write(default_orientation);
  }

  for (const AUD_SequenceEntry &handle : scene->runtime->audio.speaker_handles) {
    bke::sound::AnimateableProperty *volume = handle->getAnimProperty(bke::sound::AP_VOLUME);
    volume->reset();
    volume->write(&default_value);
    bke::sound::AnimateableProperty *pitch = handle->getAnimProperty(bke::sound::AP_PITCH);
    pitch->reset();
    pitch->write(&default_value);
    bke::sound::AnimateableProperty *location = handle->getAnimProperty(bke::sound::AP_LOCATION);
    location->reset();
    location->write(default_location);
    bke::sound::AnimateableProperty *orientation = handle->getAnimProperty(
        bke::sound::AP_ORIENTATION);
    orientation->reset();
    orientation->write(default_orientation);
  }

  if (scene->ed != nullptr) {
    seq::foreach_strip(&scene->ed->seqbase, [&](Strip *strip) {
      if (strip->runtime == nullptr || strip->runtime->scene_sound == nullptr) {
        return true;
      }

      /* The pitch holds the retiming, which is not cached. */
      AUD_SequenceEntry handle = strip->runtime->scene_sound;
      handle->getAnimProperty(bke::sound::AP_VOLUME)->reset();
      handle->getAnimProperty(bke::sound::AP_PANNING)->reset();
      return true;
    });
  }
}

void sound_reset_scene_audio_animation(Scene *scene)
{
  BKE_sound_lock();
  sound_reset_scene_audio_animation_no_lock(scene);
  BKE_sound_unlock();
}

void sound_discard_scene_audio_animation_cache(Depsgraph *depsgraph, Scene *scene)
{
  sound_reset_scene_audio_animation(scene);

  bke::SceneAudioRuntime &audio = scene->runtime->audio;
  sound_clear_scene_audio_animation_cache_state(audio);
  /* Without a cache, the evaluated values of nested Scenes are written again. */
  sound_sync_scene_audio_current_frame(depsgraph, scene);
}

#endif

void BKE_sound_invalidate_scene_audio_animation_cache(Scene *scene)
{
  BLI_assert(DEG_is_evaluated(scene));
  scene->runtime->audio.animation_cache_dirty = true;
}

void BKE_sound_ensure_playback_audio_animation(Main *bmain,
                                               Scene *scene_orig,
                                               Depsgraph *depsgraph)
{
#ifndef WITH_AUDASPACE
  UNUSED_VARS(bmain, scene_orig, depsgraph);
#else
  const std::optional<uint64_t> frame_change_handlers_hash = sound_frame_change_handlers_hash();

  BKE_scene_graph_evaluated_ensure(depsgraph, bmain);
  Scene *scene_eval = DEG_get_evaluated(depsgraph, scene_orig);
  if (!DEG_is_evaluated(scene_eval)) {
    return;
  }
  bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
  const int frame_start = scene_orig->playback_start();
  const int frame_end = scene_orig->playback_end();
  if (sound_scene_audio_animation_cache_is_compatible(
          audio, frame_change_handlers_hash, {Bounds<int>(frame_start, frame_end)}) ||
      sound_scene_audio_animation_is_read(audio))
  {
    return;
  }
  if (audio.animation_cache_type == bke::AudioAnimationCacheType::Explicit) {
    /* Explicit caches are only used when they cover the whole playback range. */
    audio.animation_cache_dirty = true;
  }

  const int frame = std::clamp(scene_orig->r.cfra, frame_start, frame_end);
  const int frames_ahead = int(std::ceil(scene_eval->frames_per_second() *
                                         SOUND_ANIMATION_PLAYBACK_SECONDS)) +
                           SOUND_ANIMATION_FRAMES_AHEAD;
  /* Extend the prepared frames once less than the look-ahead remains, then by about as many
   * frames, so that preparation doesn't run at every step. */
  if (sound_scene_audio_animation_cache_is_compatible(
          audio,
          frame_change_handlers_hash,
          {Bounds<int>(frame, std::min(frame_end, frame + frames_ahead))}))
  {
    return;
  }
  sound_prepare_scene_audio_animation(
      depsgraph,
      scene_eval,
      {frame, int(std::min(int64_t(frame_end), int64_t(frame) + 2 * frames_ahead))},
      true,
      SOUND_ANIMATION_PLAYBACK_WORK);
#endif
}

void BKE_sound_discard_outdated_audio_animation(Main *bmain, Depsgraph *depsgraph)
{
#ifndef WITH_AUDASPACE
  UNUSED_VARS(bmain, depsgraph);
#else
  Scene *scene_eval = DEG_get_evaluated_scene(depsgraph);
  bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
  /* Renders don't scrub. Other readers still use the stored values, and forward playback prepares
   * the caches at its next step. */
  if (DEG_get_mode(depsgraph) == DAG_EVAL_RENDER || sound_scene_audio_animation_is_read(audio) ||
      sound_animation_is_playing(bmain))
  {
    return;
  }
  /* Changes of the Scenes used by Scene strips also make the cache of the graph's Scene
   * outdated. The caches of those Scenes are kept while it is not, even when they are marked as
   * dirty, since its cache only covers frames that include their animation. */
  if (!audio.animation_cache_dirty &&
      (audio.animation_cache_type == bke::AudioAnimationCacheType::None ||
       audio.animation_cache_frame_change_handlers_hash == sound_frame_change_handlers_hash()))
  {
    return;
  }
  Vector<Scene *> scenes = {scene_eval};
  Set<const Scene *> visited_scenes = {scene_eval};
  sound_foreach_nested_scene(
      scene_eval, visited_scenes, [&](Scene &nested_scene) { scenes.append(&nested_scene); });
  /* A device can still mix audio of an earlier frame change, like a scrubbed frame. It hears
   * either the outdated or the current values. The writes below don't lock the device
   * themselves. */
  BKE_sound_lock();
  Vector<Scene *> discarded_scenes;
  for (Scene *cache_scene_eval : scenes) {
    bke::SceneAudioRuntime &cache = cache_scene_eval->runtime->audio;
    if ((cache_scene_eval == scene_eval || cache.animation_cache_dirty) &&
        (cache.animation_cache_type != bke::AudioAnimationCacheType::None ||
         sound_scene_audio_animation_cache_has_data(cache)))
    {
      sound_reset_scene_audio_animation_no_lock(cache_scene_eval);
      sound_clear_scene_audio_animation_cache_state(cache);
      discarded_scenes.append(cache_scene_eval);
    }
  }
  for (Scene *cache_scene_eval : discarded_scenes) {
    /* Without a cache, the evaluated values of nested Scenes are written again. */
    sound_sync_scene_audio_current_frame(depsgraph, cache_scene_eval);
  }
  BKE_sound_unlock();
#endif
}

std::shared_ptr<bke::SoundAnimationUse> BKE_sound_audio_animation_use(const Scene *scene)
{
#ifdef WITH_AUDASPACE
  sound_verify_evaluated_id(&scene->id);
  std::weak_ptr<bke::SoundAnimationUse> &animation_use = scene->runtime->audio.animation_use;
  std::shared_ptr<bke::SoundAnimationUse> use = animation_use.lock();
  if (!use) {
    use = std::make_shared<bke::SoundAnimationUse>();
    animation_use = use;
  }
  return use;
#else
  UNUSED_VARS(scene);
  return nullptr;
#endif
}

bool BKE_sound_bake_animation(Main *bmain,
                              Scene *scene_orig,
                              Depsgraph *depsgraph,
                              const int frame_start,
                              const int frame_end)
{
#ifndef WITH_AUDASPACE
  UNUSED_VARS(bmain, scene_orig, depsgraph, frame_start, frame_end);
  return true;
#else
  BKE_scene_graph_evaluated_ensure(depsgraph, bmain);
  Scene *scene_eval = DEG_get_evaluated(depsgraph, scene_orig);

  /* Discard all reachable caches, including those of Scenes that are no longer played. */
  Set<const Scene *> visited_scenes;
  Vector<Scene *> scenes;
  sound_collect_explicit_bake_scenes(scene_eval, visited_scenes, scenes);
  for (Scene *scene_eval_to_bake : scenes) {
    if (sound_scene_audio_animation_is_read(scene_eval_to_bake->runtime->audio)) {
      /* Readers that don't lock the device read the animation that would be replaced. */
      return false;
    }
  }
  const bool playback_was_playing = sound_animation_pause_playback(scene_eval);
  for (Scene *scene_eval_to_bake : scenes) {
    sound_reset_scene_audio_animation(scene_eval_to_bake);
    bke::SceneAudioRuntime &audio = scene_eval_to_bake->runtime->audio;
    sound_clear_scene_audio_animation_cache_state(audio);
  }

  /* Scenes used by Scene strips are evaluated at the frames of this graph's Scene. Their values
   * that depend on the evaluation are recorded for the frames that the strips play. */
  Map<std::pair<std::shared_ptr<bke::sound::AnimateableProperty>, Vector<int>>,
      SoundNestedBakeValues>
      nested_values;
  const int old_frame = scene_orig->r.cfra;
  for (int frame = frame_start > 0 ? frame_start - 1 : 0; frame <= frame_end + 1; frame++) {
    scene_orig->r.cfra = frame;
    /* Make sure the camera is updated, since it will affect stereo/surround output. */
    BKE_scene_camera_switch_update(scene_orig);
    BKE_scene_graph_update_for_newframe(depsgraph);
    sound_foreach_nested_scene_evaluated_value(
        depsgraph,
        [&](Scene &nested_scene_eval,
            const Span<int> reference,
            const SoundPropertyValue &value,
            const Bounds<int> nested_frames) {
          SoundNestedBakeValues &values = nested_values.lookup_or_add_cb(
              {value.property, Vector<int>(reference)}, [&]() {
                return SoundNestedBakeValues{sound_original_scene(&nested_scene_eval),
                                             Vector<int>(reference),
                                             value.entry_id,
                                             value.type,
                                             value.value};
              });
          for (int nested_frame = nested_frames.min; nested_frame <= nested_frames.max;
               nested_frame++)
          {
            values.values.add_overwrite(nested_frame, value.value);
          }
        });
  }

  scene_orig->r.cfra = old_frame;
  BKE_scene_graph_update_for_newframe(depsgraph);

  scene_eval = DEG_get_evaluated(depsgraph, scene_orig);
  if (!DEG_is_evaluated(scene_eval)) {
    sound_animation_resume_playback(scene_eval, playback_was_playing);
    return true;
  }
  /* The full evaluation only advances this graph's Scene. Scenes used by Scene strips get the
   * directly evaluable animation of the frames that the strips play, as for playback and
   * rendering. */
  sound_prepare_scene_audio_animation(
      depsgraph, scene_eval, {frame_start, frame_end}, false, INT64_MAX);
  sound_write_nested_scene_bake_values(depsgraph, nested_values);

  const std::optional<uint64_t> frame_change_handlers_hash = sound_frame_change_handlers_hash();
  sound_store_scene_audio_animation_cache(scene_eval,
                                          {frame_start, frame_end},
                                          false,
                                          frame_change_handlers_hash,
                                          bke::AudioAnimationCacheType::Explicit);
  sound_animation_resume_playback(scene_eval, playback_was_playing);
  return true;
#endif
}

}  // namespace blender
