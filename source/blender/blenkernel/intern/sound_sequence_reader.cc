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
      m_status(0),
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

template<typename Iterator, typename Entry>
void SequenceReader::updateHandles(Iterator eit,
                                   const Iterator end,
                                   const Entry &entry,
                                   const bool add)
{
  // both lists are sorted by entry ID, keep the handles of entries that still exist
  auto hit = m_handles.begin();
  int index = 0;

  while (hit != m_handles.end() && eit != end) {
    const int result = (*hit)->compare(entry(*eit));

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
                entry(*eit), m_device, m_reference, m_reference_properties.get()));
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
          entry(*eit), m_device, m_reference, m_reference_properties.get()));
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
    case Source::Model:
      return nullptr;
    case Source::Published:
      version = m_sequence->m_published.get();
      break;
    case Source::Parent:
      version = m_parent_version;
      break;
  }

  // versions with the same entry status have the same entries, the handles keep their index
  if (version && version->entry_status != m_entry_status) {
    updateHandles(
        version->entries.begin(),
        version->entries.end(),
        [](const TimelineEntry &entry) -> const std::shared_ptr<SequenceEntry> & {
          return entry.entry;
        },
        add);
    // without the added handles, the next update adds them
    if (add)
      m_entry_status = version->entry_status;
  }

  return version;
}

EntryView SequenceReader::entryView(const TimelineVersion *version, const SequenceHandle &handle)
{
  if (!version)
    return handle.modelView();

  const TimelineEntry &entry = version->entries[handle.m_index];

  return {entry.state.get(),
          entry.status,
          entry.pos_status,
          entry.sound_status,
          entry.sequence < 0 ? nullptr : version->sequences[entry.sequence].get()};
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

  if (m_source != Source::Model && !version)
    return;

  for (auto &handle : m_handles) {
    handle->seek(entryView(version, *handle), position / (double)m_specs.rate, m_sequence->m_fps);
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

  if (m_source != Source::Model && !version) {
    // a Parent reader that wasn't given a version yet, which its handle always does
    std::fill(buffer, buffer + m_specs.channels * length, 0.0f);
    m_position += length;
    eos = false;
    return;
  }

  const SequenceState &state = version ? *version->state : *m_sequence->m_state;
  const int status = version ? version->status : m_sequence->m_status;

  if (status != m_status) {
    m_device.setSpeedOfSound(state.speed_of_sound);
    m_device.setDistanceModel(state.distance_model);
    m_device.setDopplerFactor(state.doppler_factor);

    m_status = status;
  }

  if (!version && m_sequence->m_entry_status != m_entry_status) {
    updateHandles(
        m_sequence->m_entries.begin(),
        m_sequence->m_entries.end(),
        [](const std::shared_ptr<SequenceEntry> &entry) -> const std::shared_ptr<SequenceEntry> & {
          return entry;
        },
        true);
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
      handle->update(entryView(version, *handle), time, frame, m_sequence->m_fps);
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
