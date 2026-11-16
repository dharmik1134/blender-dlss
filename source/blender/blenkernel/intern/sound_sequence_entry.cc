/* SPDX-FileCopyrightText: 2009-2016 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#include "sound_sequence_entry.hh"

#if defined(WITH_AUDASPACE)

#  include "sound_sequence_reader.hh"

#  include <algorithm>
#  include <cstdint>
#  include <limits>
#  include <mutex>

namespace blender::bke::sound {

SequenceEntry::SequenceEntry(
    std::shared_ptr<aud::ISound> sound, double begin, double end, double skip, int id)
    : m_status(0),
      m_pos_status(1),
      m_sound_status(0),
      m_id(id),
      m_volume(1, 1.0f),
      m_location(3),
      m_orientation(4)
{
  std::shared_ptr<EntryState> state = std::make_shared<EntryState>();
  state->sound = sound;
  state->begin = begin;
  state->end = end;
  state->skip = skip;
  state->pitch = std::make_shared<AnimateableProperty>(1, 1.0f);

  aud::Quaternion q;
  m_orientation.write(q.get());
  float f = 1;
  m_volume.write(&f);
  state->pitch->write(&f);
  m_state = std::move(state);
}

SequenceEntry::~SequenceEntry() {}

void SequenceEntry::lock()
{
  m_mutex.lock();
}

void SequenceEntry::unlock()
{
  m_mutex.unlock();
}

std::shared_ptr<const EntryState> SequenceEntry::getState()
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  return m_state;
}

std::shared_ptr<const EntryState> SequenceEntry::setState(std::shared_ptr<const EntryState> state)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  const EntryState &old = *m_state;

  if (old.sound.get() != state->sound.get())
    m_sound_status++;

  if (old.begin != state->begin || old.skip != state->skip || old.end != state->end)
    m_pos_status++;

  if (old.relative != state->relative || old.volume_max != state->volume_max ||
      old.volume_min != state->volume_min || old.distance_max != state->distance_max ||
      old.distance_reference != state->distance_reference ||
      old.attenuation != state->attenuation || old.cone_angle_outer != state->cone_angle_outer ||
      old.cone_angle_inner != state->cone_angle_inner ||
      old.cone_volume_outer != state->cone_volume_outer)
    m_status++;

  // readers don't keep states, the caller releases the replaced one
  std::swap(m_state, state);
  return state;
}

double SequenceEntry::getSoundPosition(const EntryState &state, double position, const float fps)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);
  AnimateableProperty &pitch = *state.pitch;
  std::lock_guard<aud::ILockable> pitch_lock(pitch);

  const double begin = state.begin;
  const double skip = state.skip;
  const double seek_frame = std::max(0.0, (position - begin) * fps) + skip * fps;
  if (seek_frame <= 0)
    return 0;

  // each pitch value applies to a whole frame, starting at the truncated entry origin
  const int64_t whole_frames = seek_frame;
  const double fraction = seek_frame - whole_frames;

  if (!pitch.isAnimated()) {
    const float value = pitch.readSingle(0);
    return (value * double(whole_frames) + value * fraction) / fps;
  }

  const int64_t frame_start = int((begin - skip) * fps);
  const int64_t buffer_start = pitch.getBufferPosition();
  const int64_t last = buffer_start + pitch.getBufferLength() - 1;

  // the values before and after the stored frames are constant, don't walk them frame by frame
  const int64_t leading_end = std::min(whole_frames,
                                       std::max(int64_t(0), buffer_start - frame_start));
  const int64_t stored_end = std::max(leading_end, std::min(whole_frames, last - frame_start));

  double target_frame = pitch.readSingle(0) * double(leading_end);
  for (int64_t i = leading_end; i < stored_end; i++)
    target_frame += pitch.readSingle(frame_start + i);
  target_frame += pitch.readSingle(last) * double(whole_frames - stored_end);
  target_frame += pitch.readSingle(frame_start + whole_frames) * fraction;

  return target_frame / fps;
}

bool SequenceEntry::getSoundRange(
    double begin, double end, const float fps, double &sound_begin, double &sound_end)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  begin = std::max(begin, m_state->begin);
  if (m_state->end >= 0)
    end = std::min(end, m_state->end);
  if (begin >= end)
    return false;

  // pitch is never negative, so the sound position doesn't decrease
  sound_begin = getSoundPosition(*m_state, begin, fps);
  sound_end = getSoundPosition(*m_state, end, fps);
  return true;
}

int SequenceEntry::getID() const
{
  return m_id;
}

AnimateableProperty *SequenceEntry::getAnimProperty(AnimateablePropertyType type)
{
  switch (type) {
    case AP_VOLUME:
      return &m_volume;
    case AP_PITCH: {
      std::lock_guard<std::recursive_mutex> lock(m_mutex);
      return m_state->pitch.get();
    }
    case AP_PANNING:
      return &m_panning;
    case AP_LOCATION:
      return &m_location;
    case AP_ORIENTATION:
      return &m_orientation;
    default:
      return nullptr;
  }
}

}  // namespace blender::bke::sound

#endif
