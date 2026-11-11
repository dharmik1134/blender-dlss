/* SPDX-FileCopyrightText: 2009-2016 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#include "sound_sequence_reader.hh"

#if defined(WITH_AUDASPACE)

#  include "sound_sequence_data.hh"
#  include "sound_sequence_handle.hh"
#  include <Exception.h>

#  include <algorithm>
#  include <cmath>
#  include <mutex>

namespace blender::bke::sound {

SequenceReader::SequenceReader(std::shared_ptr<SequenceData> sequence,
                               aud::Specs specs,
                               aud::ResampleQuality quality,
                               std::vector<int> reference)
    : m_position(0),
      m_specs(specs),
      m_device(specs),
      m_sequence(sequence),
      m_status(0),
      m_entry_status(0),
      m_reference(std::move(reference))
{
  m_device.setQuality(quality);

  if (!m_reference.empty())
    m_reference_properties = sequence->getReferenceProperties(m_reference);
}

SequenceReader::~SequenceReader() {}

bool SequenceReader::isSeekable() const
{
  return true;
}

void SequenceReader::seek(int position)
{
  if (position < 0)
    return;

  m_position = position;

  // the same lock order as read(): sequence, then entries
  std::lock_guard<aud::ILockable> lock(*m_sequence);

  for (auto &handle : m_handles) {
    handle->seek(position / (double)m_specs.rate, m_sequence->m_fps);
  }
}

int SequenceReader::getLength() const
{
  return -1;
}

int SequenceReader::getPosition() const
{
  return m_position;
}

aud::Specs SequenceReader::getSpecs() const
{
  return m_specs;
}

void SequenceReader::read(int &length, bool &eos, aud::sample_t *buffer)
{
  std::lock_guard<aud::ILockable> lock(*m_sequence);

  const SequenceState &state = *m_sequence->m_state;

  if (m_sequence->m_status != m_status) {
    m_device.setSpeedOfSound(state.speed_of_sound);
    m_device.setDistanceModel(state.distance_model);
    m_device.setDopplerFactor(state.doppler_factor);

    m_status = m_sequence->m_status;
  }

  if (m_sequence->m_entry_status != m_entry_status) {
    std::list<std::shared_ptr<SequenceHandle>> handles;

    auto hit = m_handles.begin();
    auto eit = m_sequence->m_entries.begin();

    int result;
    std::shared_ptr<SequenceHandle> handle;

    while (hit != m_handles.end() && eit != m_sequence->m_entries.end()) {
      handle = *hit;
      std::shared_ptr<SequenceEntry> entry = *eit;

      result = handle->compare(entry);

      if (result < 0) {
        try {
          handle = std::shared_ptr<SequenceHandle>(
              new SequenceHandle(entry, m_device, m_reference, m_reference_properties.get()));
          handles.push_back(handle);
        }
        catch (aud::Exception &) {
        }
        eit++;
      }
      else if (result == 0) {
        handles.push_back(handle);
        hit++;
        eit++;
      }
      else {
        handle->stop();
        hit++;
      }
    }

    while (hit != m_handles.end()) {
      (*hit)->stop();
      hit++;
    }

    while (eit != m_sequence->m_entries.end()) {
      try {
        handle = std::shared_ptr<SequenceHandle>(
            new SequenceHandle(*eit, m_device, m_reference, m_reference_properties.get()));
        handles.push_back(handle);
      }
      catch (aud::Exception &) {
      }
      eit++;
    }

    m_handles = handles;

    m_entry_status = m_sequence->m_entry_status;
  }

  AnimateableProperty *volume_property = &m_sequence->m_volume;

  if (m_reference_properties) {
    if (AnimateableProperty *reference_volume = SequenceData::getReferenceAnimProperty(
            *m_reference_properties, -1, AP_VOLUME))
      volume_property = reference_volume;
  }

  const aud::Specs specs = m_specs;
  int pos = 0;
  double time = double(m_position) / double(specs.rate);
  float volume, frame;
  int len, cfra;
  aud::Vector3 v, v2;
  aud::Quaternion q;

  while (pos < length) {
    frame = time * m_sequence->m_fps;
    cfra = int(std::floor(frame));

    len = int(std::ceil((cfra + 1) / m_sequence->m_fps * specs.rate)) - m_position - pos;
    len = std::min(length - pos, len);
    len = std::max(len, 1);

    for (auto &handle : m_handles) {
      handle->update(time, frame, m_sequence->m_fps);
    }

    volume_property->read(frame, &volume);
    if (state.muted)
      volume = 0.0f;
    m_device.setVolume(volume);

    m_sequence->m_orientation.read(frame, q.get());
    m_device.setListenerOrientation(q);
    m_sequence->m_location.read(frame, v.get());
    m_device.setListenerLocation(v);
    m_sequence->m_location.read(frame + 1, v2.get());
    v2 -= v;
    m_device.setListenerVelocity(v2 * m_sequence->m_fps);

    m_device.read(reinterpret_cast<aud::data_t *>(buffer + specs.channels * pos), len);

    pos += len;
    time += double(len) / double(specs.rate);
  }

  m_position += length;

  eos = false;
}

}  // namespace blender::bke::sound

#endif
