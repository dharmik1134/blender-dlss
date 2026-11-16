/* SPDX-FileCopyrightText: 2009-2016 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#include "sound_sequence_handle.hh"

#if defined(WITH_AUDASPACE)

#  include "sound_animateable_time_stretch_pitch_scale_reader.hh"
#  include "sound_sequence.hh"
#  include "sound_sequence_data.hh"
#  include "sound_sequence_entry.hh"
#  include "sound_sequence_reader.hh"
#  include <Exception.h>
#  include <devices/ReadDevice.h>

#  include <mutex>

#  define KEEP_TIME 10
#  define POSITION_EPSILON (1.0 / aud::RATE_48000)

namespace blender::bke::sound {

void SequenceHandle::start(const EntryView &view)
{
  // we already tried to start, aborting
  if (!m_valid)
    return;

  // in case the sound is playing, we need to stop first
  stop();

  const std::shared_ptr<aud::ISound> &sound = view.state->sound;

  // let's try playing
  if (sound.get()) {
    try {
      // a sequence reads the animated properties of this entry's reference to it
      std::shared_ptr<Sequence> sequence = std::dynamic_pointer_cast<Sequence>(sound);

      if (sequence) {
        std::vector<int> reference = m_reference;
        reference.push_back(m_entry->m_id);

        // The sequence is mixed with the versions published with the versions of this entry.
        // An entry that plays a sequence playing this one doesn't have a version and stays
        // silent, see TimelineVersion::cyclic.
        if (view.sequence) {
          m_sequence_reader = std::make_shared<SequenceReader>(sequence->m_sequence,
                                                               sequence->getSpecs(),
                                                               aud::ResampleQuality::FASTEST,
                                                               std::move(reference),
                                                               SequenceReader::Source::Parent);
          m_sequence_reader->setParentVersion(view.sequence);
          m_handle = m_device.play(m_sequence_reader, true);
        }
      }
#  if defined(WITH_RUBBERBAND)
      else if (view.state->time_stretch) {
        // the time stretch of the state is read, which strips replace when their retiming changes
        m_time_stretch_reader = std::static_pointer_cast<AnimateableTimeStretchPitchScale>(sound)
                                    ->createReader(view.state->time_stretch.get());
        m_handle = m_device.play(m_time_stretch_reader, true);
      }
#  endif
      else
        m_handle = m_device.play(sound, true);

      m_3dhandle = std::dynamic_pointer_cast<aud::I3DHandle>(m_handle);
    }
    catch (aud::Exception &) {
      // handle stays invalid in case we get an exception
    }

    // after starting we have to set the properties, so let's ensure that
    m_status--;
  }

  // if the sound could not be played, we invalidate
  m_valid = m_handle.get();
}

bool SequenceHandle::updatePosition(const EntryView &view, double position)
{
  const EntryState &state = *view.state;

  if (m_handle.get()) {
    // we currently have a handle, let's check where we are
    if (position - POSITION_EPSILON >= state.end) {
      if (position >= state.end + KEEP_TIME)
        // far end, stopping
        stop();
      else {
        // close end, just pausing
        m_handle->pause();
        return true;
      }
    }
    else if (position + POSITION_EPSILON >= state.begin) {
      // inside, resuming
      m_handle->resume();
      return true;
    }
    else {
      if (position < state.begin - KEEP_TIME)
        // far beginning, stopping
        stop();
      else {
        // close beginning, just pausing
        m_handle->pause();
        return true;
      }
    }
  }
  else {
    // we don't have a handle, let's start if we should be playing
    if (position + POSITION_EPSILON >= state.begin && position - POSITION_EPSILON <= state.end) {
      start(view);
      return m_valid;
    }
  }

  return false;
}

SequenceHandle::SequenceHandle(std::shared_ptr<SequenceEntry> entry,
                               aud::ReadDevice &device,
                               const std::vector<int> &reference,
                               const ReferenceProperties *reference_properties)
    : m_entry(entry),
      m_index(-1),
      m_valid(true),
      m_status(0),
      m_pos_status(0),
      m_sound_status(0),
      m_device(device),
      m_reference(reference),
      m_reference_properties(reference_properties)
{
}

SequenceHandle::~SequenceHandle()
{
  stop();
}

int SequenceHandle::compare(std::shared_ptr<SequenceEntry> entry) const
{
  if (m_entry->getID() < entry->getID())
    return -1;
  else if (m_entry->getID() == entry->getID())
    return 0;
  return 1;
}

void SequenceHandle::stop()
{
  if (m_handle.get())
    m_handle->stop();
  m_handle = nullptr;
  m_3dhandle = nullptr;
  m_sequence_reader = nullptr;
  m_time_stretch_reader = nullptr;
}

void SequenceHandle::setVersionedReaders(const EntryView &view)
{
  if (m_sequence_reader)
    m_sequence_reader->setParentVersion(view.sequence);
#  if defined(WITH_RUBBERBAND)
  if (m_time_stretch_reader)
    m_time_stretch_reader->setTimeStretch(view.state->time_stretch.get());
#  endif
}

void SequenceHandle::update(const EntryView &view, double position, float frame, float fps)
{
  const int sound_status = view.sound_status;

  // the played sequence and time stretch are read with the version of this view, also when seeking
  if (m_sound_status == sound_status)
    setVersionedReaders(view);

  if (m_sound_status != sound_status) {
    // if a new sound has been set, it's possible to get valid again!
    m_sound_status = sound_status;
    m_valid = true;

    // stop whatever sound has been playing
    stop();

    // seek starts and seeks to the correct position
    if (!seek(view, position, fps))
      // no handle, aborting
      return;
  }
  else {
    if (!m_valid)
      // invalid, aborting
      return;

    if (m_handle.get()) {
      // we have a handle, let's update the position
      if (!updatePosition(view, position))
        // lost handle, aborting
        return;
    }
    else {
      // we don't have a handle, let's see if we can start
      if (!seek(view, position, fps))
        return;
    }
  }

  std::lock_guard<aud::ILockable> lock(*m_entry);
  if (m_pos_status != view.pos_status) {
    m_pos_status = view.pos_status;

    // position changed, need to seek
    if (!seek(view, position, fps))
      // lost handle, aborting
      return;
  }

  // so far everything alright and handle is there, let's keep going

  if (m_status != view.status) {
    const EntryState &state = *view.state;
    m_3dhandle->setRelative(state.relative);
    m_3dhandle->setVolumeMaximum(state.volume_max);
    m_3dhandle->setVolumeMinimum(state.volume_min);
    m_3dhandle->setDistanceMaximum(state.distance_max);
    m_3dhandle->setDistanceReference(state.distance_reference);
    m_3dhandle->setAttenuation(state.attenuation);
    m_3dhandle->setConeAngleOuter(state.cone_angle_outer);
    m_3dhandle->setConeAngleInner(state.cone_angle_inner);
    m_3dhandle->setConeVolumeOuter(state.cone_volume_outer);

    m_status = view.status;
  }

  AnimateableProperty *volume = &m_entry->m_volume;
  AnimateableProperty *panning = &m_entry->m_panning;

  if (!m_reference.empty()) {
    if (AnimateableProperty *reference_volume = SequenceData::getReferenceAnimProperty(
            view.reference_replacements, m_reference_properties, m_entry->m_id, AP_VOLUME))
      volume = reference_volume;
    if (AnimateableProperty *reference_panning = SequenceData::getReferenceAnimProperty(
            view.reference_replacements, m_reference_properties, m_entry->m_id, AP_PANNING))
      panning = reference_panning;
  }

  float value;

  volume->read(frame, &value);
  m_handle->setVolume(value);
  view.state->pitch->read(frame, &value);
  m_handle->setPitch(value);
  panning->read(frame, &value);
  aud::SoftwareDevice::setPanning(m_handle.get(), value);

  aud::Vector3 v, v2;
  aud::Quaternion q;

  m_entry->m_orientation.read(frame, q.get());
  m_3dhandle->setOrientation(q);
  m_entry->m_location.read(frame, v.get());
  m_3dhandle->setLocation(v);
  m_entry->m_location.read(frame + 1, v2.get());
  v2 -= v;
  m_3dhandle->setVelocity(v2 * fps);

  if (view.state->muted)
    m_handle->setVolume(0);
}

bool SequenceHandle::seek(const EntryView &view, double position, const float fps)
{
  if (!m_valid)
    // sound not valid, aborting
    return false;

  if (m_sound_status != view.sound_status) {
    // the sound changed, the next update starts the new one
    stop();
    return false;
  }

  setVersionedReaders(view);

  if (!updatePosition(view, position))
    // no handle, aborting
    return false;

  std::lock_guard<aud::ILockable> lock(*m_entry);

  const double seekpos = m_entry->getSoundPosition(*view.state, position, fps);

  m_handle->setPitch(1.0f);
  m_handle->seek(seekpos);

  return true;
}

}  // namespace blender::bke::sound

#endif
