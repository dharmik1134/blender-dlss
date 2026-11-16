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
                               std::vector<int> reference,
                               const Source source)
    : m_source(source),
      m_parent_version(nullptr),
      m_position(0),
      m_specs(specs),
      m_device(specs),
      m_sequence(sequence),
      m_reference_replacements(nullptr),
      m_entry_status(0),
      m_reference(std::move(reference))
{
  m_device.setQuality(quality);

  if (!m_reference.empty())
    m_reference_properties = sequence->getReferenceProperties(m_reference);
}

SequenceReader::~SequenceReader() {}

void SequenceReader::setParentVersion(const TimelineVersion *version)
{
  m_parent_version = version;
}

void SequenceReader::updateHandles(const TimelineVersion &version, const bool add)
{
  // both lists are sorted by entry ID, keep the handles of entries that still exist
  auto hit = m_handles.begin();
  auto eit = version.entries.begin();
  const auto end = version.entries.end();
  int index = 0;

  while (hit != m_handles.end() && eit != end) {
    const int result = (*hit)->compare(eit->entry);

    if (result < 0) {
      // the entry of the handle was removed
      (*hit)->stop();
      hit = m_handles.erase(hit);
    }
    else if (result == 0) {
      (*hit)->m_index = index;
      hit++;
      eit++;
      index++;
    }
    else if (!add) {
      eit++;
      index++;
    }
    else {
      // the entry was added before the handle's entry
      try {
        auto handle = m_handles.insert(
            hit,
            std::make_shared<SequenceHandle>(
                eit->entry, m_device, m_reference, m_reference_properties.get()));
        (*handle)->m_index = index;
      }
      catch (aud::Exception &) {
      }
      eit++;
      index++;
    }
  }

  while (hit != m_handles.end()) {
    (*hit)->stop();
    hit = m_handles.erase(hit);
  }

  while (add && eit != end) {
    try {
      m_handles.push_back(std::make_shared<SequenceHandle>(
          eit->entry, m_device, m_reference, m_reference_properties.get()));
      m_handles.back()->m_index = index;
    }
    catch (aud::Exception &) {
    }
    eit++;
    index++;
  }
}

const TimelineVersion *SequenceReader::updateVersion(const bool add)
{
  const TimelineVersion *version = nullptr;

  switch (m_source) {
    case Source::Published:
      version = m_sequence->m_published.get();
      break;
    case Source::Parent:
      version = m_parent_version;
      break;
  }

  // versions with the same entry status have the same entries, the handles keep their index
  if (version && version->entry_status != m_entry_status) {
    updateHandles(*version, add);
    // without the added handles, the next update adds them
    if (add)
      m_entry_status = version->entry_status;
  }

  // the properties of the reference that the version replaced
  m_reference_replacements = version && !m_reference.empty() ?
                                 SequenceData::findReferenceReplacements(*version, m_reference) :
                                 nullptr;

  return version;
}

EntryView SequenceReader::entryView(const TimelineVersion &version,
                                    const SequenceHandle &handle) const
{
  const TimelineEntry &entry = version.entries[handle.m_index];

  return {entry.state.get(),
          entry.status,
          entry.pos_status,
          entry.sound_status,
          entry.sequence < 0 ? nullptr : version.sequences[entry.sequence].get(),
          m_reference_replacements};
}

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

  const TimelineVersion *version = updateVersion(false);

  if (!version)
    return;

  for (auto &handle : m_handles) {
    handle->seek(entryView(*version, *handle), position / (double)m_specs.rate, version->fps);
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

  const TimelineVersion *version = updateVersion(true);

  if (!version) {
    // a Parent reader that wasn't given a version yet, which its handle always does
    std::fill(buffer, buffer + m_specs.channels * length, 0.0f);
    m_position += length;
    eos = false;
    return;
  }

  const SequenceState &state = *version->state;
  const float fps = version->fps;
  // the device starts with the default settings
  if (state.speed_of_sound != m_listener.speed_of_sound ||
      state.distance_model != m_listener.distance_model ||
      state.doppler_factor != m_listener.doppler_factor)
  {
    m_device.setSpeedOfSound(state.speed_of_sound);
    m_device.setDistanceModel(state.distance_model);
    m_device.setDopplerFactor(state.doppler_factor);

    m_listener = state;
  }

  AnimateableProperty *volume_property = &m_sequence->m_volume;

  if (!m_reference.empty()) {
    if (AnimateableProperty *reference_volume = SequenceData::getReferenceAnimProperty(
            m_reference_replacements, m_reference_properties.get(), -1, AP_VOLUME))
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
    frame = time * fps;
    cfra = int(std::floor(frame));

    len = int(std::ceil((cfra + 1) / fps * specs.rate)) - m_position - pos;
    len = std::min(length - pos, len);
    len = std::max(len, 1);

    for (auto &handle : m_handles) {
      handle->update(entryView(*version, *handle), time, frame, fps);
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
    m_device.setListenerVelocity(v2 * fps);

    m_device.read(reinterpret_cast<aud::data_t *>(buffer + specs.channels * pos), len);

    pos += len;
    time += double(len) / double(specs.rate);
  }

  m_position += length;

  eos = false;
}

}  // namespace blender::bke::sound

#endif
