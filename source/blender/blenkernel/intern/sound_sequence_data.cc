/* SPDX-FileCopyrightText: 2009-2016 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#include "sound_sequence_data.hh"

#if defined(WITH_AUDASPACE)

#  include "sound_sequence.hh"
#  include "sound_sequence_entry.hh"
#  include "sound_sequence_reader.hh"

#  include <algorithm>
#  include <mutex>

namespace blender::bke::sound {

SequenceData::SequenceData(aud::Specs specs, float fps, bool muted)
    : m_specs(specs),
      m_status(0),
      m_entry_status(0),
      m_id(0),
      m_fps(fps),
      m_volume(1, 1.0f),
      m_location(3),
      m_orientation(4)
{
  std::shared_ptr<SequenceState> state = std::make_shared<SequenceState>();
  state->muted = muted;
  m_state = std::move(state);

  aud::Quaternion q;
  m_orientation.write(q.get());
  float f = 1;
  m_volume.write(&f);
}

SequenceData::~SequenceData() {}

void SequenceData::lock()
{
  m_mutex.lock();
}

void SequenceData::unlock()
{
  m_mutex.unlock();
}

aud::Specs SequenceData::getSpecs() const
{
  return m_specs;
}

float SequenceData::getFPS() const
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  return m_fps;
}

void SequenceData::setFPS(float fps)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  m_fps = fps;
}

std::shared_ptr<const SequenceState> SequenceData::getState() const
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  return m_state;
}

void SequenceData::setState(std::shared_ptr<const SequenceState> state)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  const SequenceState &old = *m_state;

  if (old.speed_of_sound != state->speed_of_sound || old.doppler_factor != state->doppler_factor ||
      old.distance_model != state->distance_model)
    m_status++;

  // the replaced state is released by the caller's thread, readers don't keep states
  m_state = std::move(state);
}

AnimateableProperty *SequenceData::getAnimProperty(AnimateablePropertyType type)
{
  switch (type) {
    case AP_VOLUME:
      return &m_volume;
    case AP_LOCATION:
      return &m_location;
    case AP_ORIENTATION:
      return &m_orientation;
    default:
      return nullptr;
  }
}

std::shared_ptr<SequenceEntry> SequenceData::add(std::shared_ptr<aud::ISound> sound,
                                                 double begin,
                                                 double end,
                                                 double skip)
{
  std::shared_ptr<SequenceEntry> entry;

  {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);

    entry = std::shared_ptr<SequenceEntry>(new SequenceEntry(sound, begin, end, skip, m_id++));

    m_entries.push_back(entry);
    m_entry_status++;
  }

  releaseRemovedEntries();

  return entry;
}

void SequenceData::remove(std::shared_ptr<SequenceEntry> entry)
{
  {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);

    auto it = std::find(m_entries.begin(), m_entries.end(), entry);

    if (it != m_entries.end()) {
      m_removed_entries.push_back(std::move(*it));
      m_entries.erase(it);
      m_entry_status++;
    }
  }

  releaseRemovedEntries();
}

void SequenceData::setEntryState(const std::shared_ptr<SequenceEntry> &entry,
                                 std::shared_ptr<const EntryState> state)
{
  // destroyed after unlocking
  std::shared_ptr<const EntryState> replaced;

  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  std::shared_ptr<aud::ISound> sound = state->sound;
  replaced = entry->setState(std::move(state));

  // readers of a sequence keep its data, not the sequence that the entry keeps
  if (replaced->sound != sound && std::dynamic_pointer_cast<Sequence>(replaced->sound))
    m_replaced_sequences.push_back(replaced->sound);
}

void SequenceData::releaseRemovedEntries()
{
  // destroyed after unlocking
  std::vector<std::shared_ptr<SequenceEntry>> released;
  std::vector<std::shared_ptr<aud::ISound>> released_sequences;

  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  // Readers of a sequence are only created from the sequence, if nothing else keeps it, readers
  // that still keep its data can only drop it.
  for (auto it = m_replaced_sequences.begin(); it != m_replaced_sequences.end();) {
    if (it->use_count() == 1 && !std::static_pointer_cast<Sequence>(*it)->isRead()) {
      released_sequences.push_back(std::move(*it));
      it = m_replaced_sequences.erase(it);
    }
    else
      it++;
  }

  // Readers only get references to entries that aren't removed, while not holding the lock they
  // can only drop them. An entry that only the sequence keeps can't be used anymore.
  for (auto it = m_removed_entries.begin(); it != m_removed_entries.end();) {
    if (it->use_count() == 1) {
      released.push_back(std::move(*it));
      it = m_removed_entries.erase(it);
    }
    else
      it++;
  }
}

std::shared_ptr<SequenceData::ReferenceProperties> &SequenceData::ensureReferenceProperties(
    const std::vector<int> &reference)
{
  std::shared_ptr<ReferenceProperties> &properties = m_reference_properties[reference];

  if (!properties)
    properties = std::make_shared<ReferenceProperties>();

  return properties;
}

std::shared_ptr<const SequenceData::ReferenceProperties> SequenceData::getReferenceProperties(
    const std::vector<int> &reference)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  return ensureReferenceProperties(reference);
}

AnimateableProperty *SequenceData::getReferenceAnimProperty(const ReferenceProperties &properties,
                                                            int entry,
                                                            AnimateablePropertyType type)
{
  auto property = properties.find(std::make_pair(entry, type));

  return property == properties.end() ? nullptr : property->second.get();
}

AnimateableProperty *SequenceData::addReferenceAnimProperty(const std::vector<int> &reference,
                                                            int entry,
                                                            AnimateablePropertyType type,
                                                            float value)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  std::unique_ptr<AnimateableProperty> &property = (*ensureReferenceProperties(
      reference))[std::make_pair(entry, type)];

  if (!property)
    property = std::unique_ptr<AnimateableProperty>(new AnimateableProperty(1, value));

  return property.get();
}

void SequenceData::setReferenceAnimProperty(const std::vector<int> &reference,
                                            int entry,
                                            AnimateablePropertyType type,
                                            std::unique_ptr<AnimateableProperty> property)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  (*ensureReferenceProperties(reference))[std::make_pair(entry, type)] = std::move(property);
}

void SequenceData::clearReferenceAnimProperties()
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  // the properties of references that readers keep stay the same object
  for (auto it = m_reference_properties.begin(); it != m_reference_properties.end();) {
    if (it->second.use_count() > 1) {
      it->second->clear();
      it++;
    }
    else
      it = m_reference_properties.erase(it);
  }
}

}  // namespace blender::bke::sound

#endif
