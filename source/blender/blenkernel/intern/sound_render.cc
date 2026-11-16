/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 *
 * Audio of rendered frames: recording the timeline versions and the values of Scenes used by
 * Scene strips per frame, and mixing them for movie writers.
 */

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>

#include "BLI_array.hh"
#include "BLI_bounds.hh"
#include "BLI_map.hh"
#include "BLI_set.hh"
#include "BLI_span.hh"
#include "BLI_vector.hh"

#include "DNA_scene_types.h"
#include "DNA_sequence_types.h"

#ifdef WITH_AUDASPACE
#  include <devices/DeviceManager.h>
#endif

#include "BKE_scene_runtime.hh"
#include "BKE_sound.hh"
#include "BKE_sound_sample.hh"

#include "sound_intern.hh"
#include "sound_sequence.hh"
#include "sound_sequence_entry.hh"
#include "sound_sequence_reader.hh"

#include "DEG_depsgraph_query.hh"

#include "SEQ_iterator.hh"
#include "SEQ_sequencer.hh"

namespace blender {

#ifdef WITH_AUDASPACE

namespace bke {

/* The frames of a Scene used by Scene strips whose values were recorded for a reference to it. */
struct SoundRecordedReference {
  /* The last recorded frame of the recording's Scene during which the reference plays the
   * Scene. */
  int last_frame;
  /* Reading the reference before this frame of the recording's Scene reads recorded values. */
  int read_frame;
  /* Frames of the played Scene that started during a recorded frame, with that frame of the
   * recording's Scene. Starts with the frames that contain the last frame read with recorded
   * values. */
  Vector<std::pair<Bounds<int>, int>> started_frames;
};

/* A property of a reference whose values were written while recording: the Sequence that owns it,
 * the reference, the entry and the type, see #sound_recording_reference_property. */
struct SoundReferencePropertyKey {
  const bke::sound::Sequence *sequence;
  Vector<int> reference;
  int entry_id;
  bke::sound::AnimateablePropertyType type;

  uint64_t hash() const
  {
    return get_default_hash(sequence, reference, entry_id, int(type));
  }
  friend bool operator==(const SoundReferencePropertyKey &a,
                         const SoundReferencePropertyKey &b) = default;
};

struct SoundRecordedReferenceProperty {
  /* Keeps the Sequence of the key, so that its address isn't reused. */
  AUD_Sequence sequence;
  /* The last written frame of the played Scene. */
  int last_frame = INT_MIN;
};

/* Mixed audio that some readers of a recording didn't read yet. */
struct SoundMixedBlock {
  int64_t sample;
  int readers;
  Array<uint8_t> data;
};

/**
 * The movie writer reads the audio of a rendered frame after later frames were evaluated.
 *
 * Evaluation changes the entries and states of the Sequences and publishes them, see
 * #sound_publish_scene. The version of the Sequence of the recording's Scene that evaluating a
 * frame published is recorded for the frame by #BKE_sound_record_scene_audio_animation, and
 * readers mix it when they reach that frame. Versions keep the versions of Sequences of Scenes
 * used by Scene strips that were published with them, and share entry states and versions that
 * didn't change. Readers release the versions before the one they mix, so that the recorded
 * versions only cover the frames between the reader and the evaluated frame.
 *
 * Values of single frames are stored per frame instead. Values that Scene strips read from the
 * Scenes they play are versioned per reference, see #sound_recording_reference_property.
 */
struct SoundRecording {
  /* Held while evaluating and recording a frame, and while applying the recorded state and
   * reading audio. */
  std::mutex mutex;
  /* Protects the state below, evaluation changes it from any thread. */
  std::mutex state_mutex;
  /* The Sequence of the recording's Scene, whose versions are recorded. Set when the recording is
   * created. */
  AUD_Sequence sequence;
  /* Recorded versions of #sequence with their frames, in the order of the frames. Starts with the
   * version that readers mix, or that they mix first, published when the recording started. */
  Vector<std::pair<int, std::shared_ptr<const bke::sound::TimelineVersion>>> versions;
  /* Only used by the evaluating thread. */
  bool has_recorded_frame = false;
  /* Values of Scenes used by Scene strips are recorded per reference for the frames that start
   * during the evaluated frame. Reading a frame also reads values of the frames after it. Used
   * while holding #mutex. */
  Map<std::pair<const bke::sound::Sequence *, Vector<int>>, SoundRecordedReference> references;
  /* Audio before this time (in seconds) only reads values of references that were recorded. Used
   * while holding #mutex. */
  double references_recorded_time = std::numeric_limits<double>::infinity();
  /* Properties of references whose values were written, used like #references. */
  Map<SoundReferencePropertyKey, SoundRecordedReferenceProperty> reference_properties;

  /* Mixdown of the recorded audio, used while holding #mutex. Each block is mixed once with the
   * state of its frame, and kept until all readers read it. */
  AUD_Device mixdown;
  /* The reader of #sequence that the mixdown plays, which mixes the recorded version of the frame
   * that it reads, see #sound_recording_version. */
  std::shared_ptr<bke::sound::SequenceReader> mixdown_reader;
  aud::DeviceSpecs mixdown_specs;
  int mixdown_readers = 0;
  int64_t mixdown_sample = 0;
  Vector<SoundMixedBlock> mixed_blocks;
};

}  // namespace bke

/**
 * The recorded version that audio of the frame is mixed with: the last one that was recorded up
 * to the frame, see #bke::SoundRecording. Readers only read forward, earlier versions are
 * destroyed here. The version stays valid until the next call.
 */
static const bke::sound::TimelineVersion *sound_recording_version(bke::SoundRecording &recording,
                                                                  const int frame)
{
  /* Destroyed after unlocking. */
  Vector<std::shared_ptr<const bke::sound::TimelineVersion>> released;
  std::lock_guard lock(recording.state_mutex);
  Vector<std::pair<int, std::shared_ptr<const bke::sound::TimelineVersion>>> &versions =
      recording.versions;
  int64_t reached = 0;
  while (reached + 1 < versions.size() && versions[reached + 1].first <= frame) {
    reached++;
  }
  for (const int64_t i : IndexRange(reached)) {
    released.append(std::move(versions[i].second));
  }
  versions.remove(0, reached);
  return versions.is_empty() ? nullptr : versions.first().second.get();
}

/* Whether a version of a Sequence has the entry, see #bke::sound::TimelineVersion::entries. */
static bool sound_version_has_entry(const bke::sound::TimelineVersion &version,
                                    const bke::sound::SequenceEntry &entry)
{
  const int id = entry.getID();
  const auto it = std::lower_bound(version.entries.begin(),
                                   version.entries.end(),
                                   id,
                                   [](const bke::sound::TimelineEntry &item, const int id) {
                                     return item.entry->getID() < id;
                                   });
  return it != version.entries.end() && it->entry.get() == &entry;
}

/**
 * The property that values of a reference to a Scene used by Scene strips are written to for the
 * frames that start during the evaluated frame, see
 * #sound_foreach_nested_scene_evaluated_value. Readers of the recording read earlier frames of the
 * recording's Scene later. When the reference plays frames again that the recording wrote values
 * for, like when a handler moves its Scene strip, the values are written to a new property
 * instead, which replaces the property of the reference. Versions recorded before keep reading
 * the replaced property, see #bke::sound::TimelineVersion::reference_replacements.
 */
static bke::sound::AnimateableProperty &sound_recording_reference_property(
    bke::SoundRecording &recording,
    const AUD_Sequence &sequence,
    const Span<int> reference,
    const SoundPropertyValue &value,
    bke::sound::AnimateableProperty &property,
    const Bounds<int> frames,
    const int frame)
{
  bke::SoundRecordedReferenceProperty &recorded = recording.reference_properties.lookup_or_add_cb(
      {sequence.get(), Vector<int>(reference), value.entry_id, value.type},
      [&]() { return bke::SoundRecordedReferenceProperty{sequence}; });
  /* The reference plays written frames again, also when it plays an earlier frame again without
   * starting a frame. */
  const bool again = frames.min <= frames.max ? frames.min <= recorded.last_frame :
                                                frames.max < recorded.last_frame;
  bke::sound::AnimateableProperty *written = &property;
  if (again) {
    std::shared_ptr<bke::sound::AnimateableProperty> replacement =
        std::make_shared<bke::sound::AnimateableProperty>(1, value.value);
    written = replacement.get();
    sequence->setReferenceAnimProperty(std::vector<int>(reference.begin(), reference.end()),
                                       value.entry_id,
                                       value.type,
                                       std::move(replacement));
    /* Readers read the earlier values before this frame, which don't change anymore. Only the
     * frames that the reference plays from here on are waited for. */
    if (bke::SoundRecordedReference *played = recording.references.lookup_ptr(
            {sequence.get(), Vector<int>(reference)}))
    {
      played->read_frame = std::max(played->read_frame, frame);
      played->started_frames.clear();
    }
  }
  if (frames.min <= frames.max || again || recorded.last_frame == INT_MIN) {
    recorded.last_frame = frames.max;
  }
  return *written;
}

/* Hold the value of a property that is written as framed value since its creation for the frames
 * before \a frame, which were not recorded. */
static void sound_hold_recorded_frame(bke::sound::AnimateableProperty *property,
                                      const int frame,
                                      const int frames_before)
{
  std::lock_guard<aud::ILockable> lock(*property);
  if (!property->isAnimated()) {
    return;
  }
  float value[4];
  property->read(frame, value);
  for (int held_frame = std::max(frame - frames_before, 0); held_frame < frame; held_frame++) {
    property->write(value, held_frame, 1);
  }
}

static void sound_hold_recorded_speaker_frame(const AUD_SequenceEntry &handle,
                                              const int frame,
                                              const int frames_before)
{
  for (const bke::sound::AnimateablePropertyType type : {bke::sound::AP_VOLUME,
                                                         bke::sound::AP_PITCH,
                                                         bke::sound::AP_LOCATION,
                                                         bke::sound::AP_ORIENTATION})
  {
    sound_hold_recorded_frame(handle->getAnimProperty(type), frame, frames_before);
  }
}

/* Scenes used by Scene strips are mixed into the recorded audio. */
static void sound_recording_attach(const std::shared_ptr<bke::SoundRecording> &recording,
                                   const Scene *scene_eval)
{
  Set<const Scene *> visited_scenes = {scene_eval};
  sound_foreach_nested_scene(scene_eval, visited_scenes, [&](Scene &scene) {
    std::weak_ptr<bke::SoundRecording> &scene_recording = scene.runtime->audio.recording;
    if (scene_recording.lock() != recording) {
      scene_recording = recording;
    }
  });
}

/**
 * Free the values of single frames that the mixdown of the recording doesn't read anymore, so that
 * their memory doesn't grow with the length of the render. The mixdown only reads forward, and
 * also reads the frame before its position, which the audio of that frame is interpolated with.
 * Pitch is kept, seeking integrates it from the start of the entry. An Explicit cache keeps all
 * its frames.
 */
static void sound_recording_discard_read_frames(bke::SoundRecording &recording,
                                                const Scene *scene_eval)
{
  const bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
  if (recording.mixdown_readers == 0 ||
      audio.animation_cache_type == bke::AudioAnimationCacheType::Explicit)
  {
    return;
  }
  /* Readers convert their position to frames with the FPS of the version they mix, which differs
   * from the evaluated one after the FPS changed. */
  double fps = scene_eval->frames_per_second();
  {
    std::lock_guard lock(recording.state_mutex);
    if (audio.sound_scene == recording.sequence && !recording.versions.is_empty()) {
      fps = recording.versions.first().second->fps;
    }
  }
  /* One more frame covers the single precision frames of the audio reader. */
  const int frame =
      int(std::floor(double(recording.mixdown_sample) / recording.mixdown_specs.rate * fps)) - 2;
  for (const bke::sound::AnimateablePropertyType type :
       {bke::sound::AP_VOLUME, bke::sound::AP_LOCATION, bke::sound::AP_ORIENTATION})
  {
    audio.sound_scene->getAnimProperty(type)->discardBefore(frame);
    for (const AUD_SequenceEntry &handle : audio.speaker_handles) {
      handle->getAnimProperty(type)->discardBefore(frame);
    }
  }
  if (scene_eval->ed != nullptr) {
    seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
      if (strip->runtime != nullptr && strip->runtime->scene_sound != nullptr) {
        strip->runtime->scene_sound->getAnimProperty(bke::sound::AP_VOLUME)->discardBefore(frame);
        strip->runtime->scene_sound->getAnimProperty(bke::sound::AP_PANNING)->discardBefore(frame);
      }
      return true;
    });
  }
}

static void sound_recording_record_reference(bke::SoundRecording &recording,
                                             const bke::sound::Sequence *sequence,
                                             const Span<int> reference,
                                             const Bounds<int> frames,
                                             const int frame)
{
  bke::SoundRecordedReference &recorded = recording.references.lookup_or_add_cb(
      {sequence, Vector<int>(reference)},
      [&]() { return bke::SoundRecordedReference{frame, frame}; });
  recorded.last_frame = frame;
  if (frames.min <= frames.max &&
      (recorded.started_frames.is_empty() || recorded.started_frames.last().second != frame))
  {
    recorded.started_frames.append({frames, frame});
  }
}

/**
 * Update #bke::SoundRecording::references_recorded_time after recording the evaluated frame.
 * Reading a frame of a played Scene also reads the next frames, see #SOUND_ANIMATION_FRAMES_AHEAD.
 * The frames before the last recorded ones are read with recorded values from the start of the
 * frame of the recording's Scene during which the first of them started.
 */
static void sound_recording_update_references(bke::SoundRecording &recording,
                                              const Scene *scene_eval)
{
  const int frame = scene_eval->r.cfra;
  recording.references_recorded_time = std::numeric_limits<double>::infinity();
  recording.references.remove_if([&](const auto &item) {
    bke::SoundRecordedReference &recorded = item.value;
    /* All values of references that don't play anymore are recorded. */
    if (recorded.last_frame != frame) {
      return true;
    }
    Vector<std::pair<Bounds<int>, int>> &started = recorded.started_frames;
    if (!started.is_empty()) {
      const int read_until = started.last().first.max - (SOUND_ANIMATION_FRAMES_AHEAD - 1);
      const int64_t index = std::find_if(started.begin(),
                                         started.end(),
                                         [&](const std::pair<Bounds<int>, int> &item) {
                                           return item.first.max >= read_until;
                                         }) -
                            started.begin();
      /* Frames before the first started one are read from the start of the reference. Frames that
       * were read with recorded values stay so when the played frames jump. */
      if (index > 0 || read_until >= started[index].first.min) {
        recorded.read_frame = std::max(recorded.read_frame, started[index].second);
        started.remove(0, index);
      }
    }
    recording.references_recorded_time = std::min(
        recording.references_recorded_time, recorded.read_frame / scene_eval->frames_per_second());
    return false;
  });
}

static void sound_recording_record_frame(const std::shared_ptr<bke::SoundRecording> &recording,
                                         Scene *scene_eval)
{
  const int frame = scene_eval->r.cfra;
  const bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
  if (!recording->has_recorded_frame &&
      audio.animation_cache_type != bke::AudioAnimationCacheType::Explicit)
  {
    /* Speakers and the listener are written as framed values since their creation. The frame
     * before the first recorded one is not evaluated, it holds the first values instead of their
     * defaults, which audio of the first frame would be interpolated with. */
    sound_hold_recorded_frame(
        audio.sound_scene->getAnimProperty(bke::sound::AP_LOCATION), frame, 1);
    sound_hold_recorded_frame(
        audio.sound_scene->getAnimProperty(bke::sound::AP_ORIENTATION), frame, 1);
    for (const AUD_SequenceEntry &handle : audio.speaker_handles) {
      sound_hold_recorded_speaker_frame(handle, frame, 1);
    }
    /* The Scene volume and the volume and pan of strips can keep a value of an earlier recording
     * or playback before the first recorded frame. */
    sound_hold_recorded_frame(audio.sound_scene->getAnimProperty(bke::sound::AP_VOLUME), frame, 1);
    if (scene_eval->ed != nullptr) {
      seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
        if (strip->runtime != nullptr && strip->runtime->scene_sound != nullptr) {
          const AUD_SequenceEntry &handle = strip->runtime->scene_sound;
          sound_hold_recorded_frame(handle->getAnimProperty(bke::sound::AP_VOLUME), frame, 1);
          sound_hold_recorded_frame(handle->getAnimProperty(bke::sound::AP_PANNING), frame, 1);
        }
        return true;
      });
    }
  }
  sound_recording_attach(recording, scene_eval);
  if (audio.sound_scene == recording->sequence) {
    /* Evaluation published its changes, also publish later ones. */
    std::shared_ptr<const bke::sound::TimelineVersion> version = audio.sound_scene->publish();
    std::shared_ptr<const bke::sound::TimelineVersion> previous;
    {
      std::lock_guard lock(recording->state_mutex);
      /* Readers keep the last recorded version. */
      previous = recording->versions.last().second;
      if (version != previous) {
        recording->versions.append({frame, std::move(version)});
      }
    }
    if (recording->has_recorded_frame) {
      for (const AUD_SequenceEntry &handle : audio.speaker_handles) {
        if (!sound_version_has_entry(*previous, *handle)) {
          /* Speaker entries are created again when their Object is copied. Readers use the new
           * entry from this frame on, like at the first recorded frame. */
          sound_hold_recorded_speaker_frame(handle, frame, 1);
        }
      }
    }
  }
  recording->has_recorded_frame = true;
  sound_recording_discard_read_frames(*recording, scene_eval);
}

void BKE_sound_recording_mixdown_open(bke::SoundRecording &recording,
                                      const Scene *scene,
                                      const aud::DeviceSpecs &specs,
                                      const int start,
                                      const float volume,
                                      const int64_t sample)
{
  std::lock_guard lock(recording.mutex);
  if (recording.mixdown_readers == 0) {
    sound_verify_evaluated_id(&scene->id);
    if (recording.sequence) {
      recording.mixdown_reader = recording.sequence->createVersionReader(
          specs.specs, aud::ResampleQuality::MEDIUM);
      {
        std::lock_guard state_lock(recording.state_mutex);
        recording.mixdown_reader->setParentVersion(recording.versions.first().second.get());
      }
      recording.mixdown = sound_mixdown_device(
          scene, recording.mixdown_reader, specs, start, volume);
    }
    recording.mixdown_specs = specs;
    recording.mixdown_sample = sample;
  }
  recording.mixdown_readers++;
}

void BKE_sound_recording_mixdown_read(bke::SoundRecording &recording,
                                      const int64_t sample,
                                      const int frame,
                                      uchar *buffer,
                                      const int length)
{
  const int64_t size = int64_t(length) * AUD_DEVICE_SAMPLE_SIZE(recording.mixdown_specs);
  for (const int64_t i : recording.mixed_blocks.index_range()) {
    bke::SoundMixedBlock &block = recording.mixed_blocks[i];
    if (block.sample == sample && block.data.size() == size) {
      memcpy(buffer, block.data.data(), size);
      if (--block.readers == 0) {
        recording.mixed_blocks.remove(i);
      }
      return;
    }
  }
  BLI_assert(sample == recording.mixdown_sample);
  if (recording.mixdown_reader) {
    recording.mixdown_reader->setParentVersion(sound_recording_version(recording, frame));
  }
  bke::sound_device_read(recording.mixdown, buffer, length);
  recording.mixdown_sample += length;
  if (recording.mixdown_readers > 1) {
    recording.mixed_blocks.append(
        {sample, recording.mixdown_readers - 1, Array<uint8_t>(Span<uint8_t>(buffer, size))});
  }
}

void BKE_sound_recording_mixdown_close(bke::SoundRecording &recording, const int64_t sample)
{
  std::lock_guard lock(recording.mutex);
  recording.mixdown_readers--;
  recording.mixed_blocks.remove_if(
      [&](bke::SoundMixedBlock &block) { return block.sample >= sample && --block.readers == 0; });
  if (recording.mixdown_readers == 0) {
    recording.mixdown.reset();
    recording.mixdown_reader.reset();
  }
}

#endif

void BKE_sound_record_scene_audio_animation(Depsgraph *depsgraph)
{
#ifdef WITH_AUDASPACE
  Scene *scene_eval = DEG_get_evaluated_scene(depsgraph);
  if (scene_eval->runtime->audio.sound_scene == nullptr) {
    return;
  }
  /* Speakers and the listener are always written as framed values. */
  SoundSceneAudioProperties properties;
  properties.scene_volume = true;
  if (scene_eval->ed != nullptr) {
    seq::foreach_strip(&scene_eval->ed->seqbase, [&](Strip *strip) {
      if (strip->runtime != nullptr && strip->runtime->scene_sound != nullptr) {
        properties.strip_volumes.add(strip->runtime->scene_sound);
        properties.strip_pans.add(strip->runtime->scene_sound);
      }
      return true;
    });
  }
  bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
  const bke::AudioAnimationWriteState old_write_state = audio.animation_write_state;
  audio.animation_write_state = bke::AudioAnimationWriteState::Bake;
  sound_write_scene_audio_properties_at_frame(scene_eval, properties, scene_eval->r.cfra);
  audio.animation_write_state = old_write_state;

  /* Scenes used by Scene strips are not evaluated at their own frames, prepare the frames that
   * are played during this frame. */
  sound_prepare_scene_audio_animation(
      depsgraph, scene_eval, {scene_eval->r.cfra, scene_eval->r.cfra}, false, INT64_MAX);
  const std::shared_ptr<bke::SoundRecording> recording = audio.recording.lock();
  sound_foreach_nested_scene_evaluated_value(
      depsgraph,
      [&](Scene &nested_scene_eval,
          const Span<int> reference,
          const SoundPropertyValue &value,
          const Bounds<int> frames) {
        bke::sound::AnimateableProperty *property = &sound_reference_property(
            nested_scene_eval, reference, value.entry_id, value.type, value.value);
        if (recording) {
          property = &sound_recording_reference_property(
              *recording,
              nested_scene_eval.runtime->audio.sound_scene,
              reference,
              value,
              *property,
              frames,
              scene_eval->r.cfra);
        }
        if (!property->isAnimated()) {
          /* Frames before the first recorded one have its value, also the frame that the
           * reference plays when no frame starts during the evaluated frame. */
          property->write(&value.value);
          if (frames.min > frames.max) {
            property->write(&value.value, frames.max, 1);
          }
        }
        if (frames.min <= frames.max) {
          const Array<float> values(frames.max - frames.min + 1, value.value);
          property->write(values.data(), frames.min, int(values.size()));
          /* Like the Automatic cache, keep only the frames that audio of a strip reads. */
          if (nested_scene_eval.runtime->audio.animation_cache_type !=
              bke::AudioAnimationCacheType::Explicit)
          {
            property->discardBefore(value.read_start);
          }
        }
        if (recording) {
          sound_recording_record_reference(*recording,
                                           nested_scene_eval.runtime->audio.sound_scene.get(),
                                           reference,
                                           frames,
                                           scene_eval->r.cfra);
        }
      });
  if (recording) {
    sound_recording_update_references(*recording, scene_eval);
    sound_recording_record_frame(recording, scene_eval);
  }
#else
  UNUSED_VARS(depsgraph);
#endif
}

void BKE_sound_end_scene_audio_recording(Depsgraph *depsgraph)
{
#ifdef WITH_AUDASPACE
  /* An Explicit cache already holds the recorded values, other recorded values are discarded. */
  Scene *scene_eval = DEG_get_evaluated_scene(depsgraph);
  bke::SceneAudioRuntime &audio = scene_eval->runtime->audio;
  audio.recording.reset();
  Set<const Scene *> visited_scenes = {scene_eval};
  sound_foreach_nested_scene(scene_eval, visited_scenes, [&](Scene &scene) {
    bke::SceneAudioRuntime &nested_audio = scene.runtime->audio;
    if (!nested_audio.recording.expired() &&
        nested_audio.animation_cache_type != bke::AudioAnimationCacheType::Explicit)
    {
      /* Values of frames before changes of the Scene were kept for the recording. */
      nested_audio.animation_cache_dirty = true;
      /* Values that depend on the evaluation were recorded per reference for the rendered frames,
       * references read the current values again. */
      if (nested_audio.sound_scene) {
        nested_audio.sound_scene->clearReferenceAnimProperties();
      }
    }
    nested_audio.recording.reset();
  });
  if (audio.animation_cache_type != bke::AudioAnimationCacheType::Explicit) {
    sound_discard_scene_audio_animation_cache(depsgraph, scene_eval);
  }
  /* Readers read the values of references that are left, without the replaced ones. */
  sound_publish_scene(scene_eval);
#else
  UNUSED_VARS(depsgraph);
#endif
}

std::shared_ptr<bke::SoundRecording> BKE_sound_recording_ensure(const Scene *scene)
{
#ifdef WITH_AUDASPACE
  sound_verify_evaluated_id(&scene->id);
  bke::SceneAudioRuntime &audio = scene->runtime->audio;
  std::shared_ptr<bke::SoundRecording> recording = audio.recording.lock();
  if (!recording) {
    recording = std::make_shared<bke::SoundRecording>();
    if (audio.sound_scene) {
      /* Readers mix the current state until they reach a recorded frame. */
      recording->sequence = audio.sound_scene;
      recording->versions.append({INT_MIN, audio.sound_scene->publish()});
    }
    audio.recording = recording;
  }
  sound_recording_attach(recording, scene);
  return recording;
#else
  UNUSED_VARS(scene);
  return nullptr;
#endif
}

std::unique_lock<std::mutex> BKE_sound_recording_lock(bke::SoundRecording &recording)
{
#ifdef WITH_AUDASPACE
  return std::unique_lock(recording.mutex);
#else
  UNUSED_VARS(recording);
  return {};
#endif
}

bool BKE_sound_recording_references_recorded(const bke::SoundRecording &recording,
                                             const double time)
{
#ifdef WITH_AUDASPACE
  return time <= recording.references_recorded_time;
#else
  UNUSED_VARS(recording, time);
  return true;
#endif
}

}  // namespace blender
