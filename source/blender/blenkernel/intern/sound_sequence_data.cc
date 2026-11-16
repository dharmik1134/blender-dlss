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
      m_entry_status(0),
      m_id(0),
      m_modified(false),
      m_fps(fps),
      m_volume(1, 1.0f),
      m_location(3),
      m_orientation(4)
{
  std::shared_ptr<SequenceState> state = std::make_shared<SequenceState>();
  state->muted = muted;
  m_state = std::move(state);

  std::shared_ptr<TimelineVersion> version = std::make_shared<TimelineVersion>();
  version->state = m_state;
  version->fps = m_fps;
  m_published = std::move(version);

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

  m_modified = true;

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
    m_modified = true;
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
      m_modified = true;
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
  m_modified = true;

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

SequenceData *SequenceData::playedSequence(const EntryState &state)
{
  Sequence *sequence = dynamic_cast<Sequence *>(state.sound.get());
  return sequence ? sequence->m_sequence.get() : nullptr;
}

std::shared_ptr<const TimelineVersion> SequenceData::publish(TimelinePublication &publication)
{
  // Lock order as when reading: this sequence, its entries, the sequences they play.
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  auto published = publication.versions.find(this);
  if (published != publication.versions.end())
    return published->second;

  // Entries of sequences that this one plays and that play this one don't get a version.
  publication.versions[this] = nullptr;

  bool changed = m_modified || m_published->fps != m_fps || m_published->cyclic;

  // Without changes in this sequence, the entries that play sequences are the same.
  for (int i = 0; !changed && i < int(m_published->sequence_entries.size()); i++) {
    const TimelineEntry &entry = m_published->entries[m_published->sequence_entries[i]];
    changed = playedSequence(*entry.state)->publish(publication) != m_published->sequences[i];
  }

  if (!changed) {
    publication.versions[this] = m_published;
    return m_published;
  }

  std::shared_ptr<TimelineVersion> version = std::make_shared<TimelineVersion>();
  version->entry_status = m_entry_status;
  version->state = m_state;
  version->fps = m_fps;
  version->reference_replacements = m_reference_replacements;
  version->entries.reserve(m_entries.size());

  for (const std::shared_ptr<SequenceEntry> &entry : m_entries) {
    TimelineEntry &published_entry = version->entries.emplace_back();
    published_entry.entry = entry;
    {
      std::lock_guard<std::recursive_mutex> entry_lock(entry->m_mutex);
      published_entry.state = entry->m_state;
      published_entry.status = entry->m_status;
      published_entry.pos_status = entry->m_pos_status;
      published_entry.sound_status = entry->m_sound_status;
    }
    published_entry.sequence = -1;
    if (SequenceData *played = playedSequence(*published_entry.state)) {
      std::shared_ptr<const TimelineVersion> played_version = played->publish(publication);
      if (played_version) {
        published_entry.sequence = int(version->sequences.size());
        version->sequences.push_back(std::move(played_version));
        version->sequence_entries.push_back(int(version->entries.size()) - 1);
      }
      else
        version->cyclic = true;
    }
  }

  // readers don't keep versions, the caller destroys the replaced one after unlocking
  publication.replaced.push_back(std::move(m_published));
  m_published = version;
  m_modified = false;
  publication.versions[this] = version;

  return m_published;
}

std::shared_ptr<ReferenceProperties> &SequenceData::ensureReferenceProperties(
    const std::vector<int> &reference)
{
  std::shared_ptr<ReferenceProperties> &properties = m_reference_properties[reference];

  if (!properties)
    properties = std::make_shared<ReferenceProperties>();

  return properties;
}

std::shared_ptr<const ReferenceProperties> SequenceData::getReferenceProperties(
    const std::vector<int> &reference)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  return ensureReferenceProperties(reference);
}

const ReferenceProperties *SequenceData::findReferenceReplacements(
    const TimelineVersion &version, const std::vector<int> &reference)
{
  if (!version.reference_replacements)
    return nullptr;

  auto properties = version.reference_replacements->find(reference);

  return properties == version.reference_replacements->end() ? nullptr : properties->second.get();
}

AnimateableProperty *SequenceData::getReferenceAnimProperty(
    const ReferenceProperties *replacements,
    const ReferenceProperties *properties,
    int entry,
    AnimateablePropertyType type)
{
  const auto key = std::make_pair(entry, type);

  for (const ReferenceProperties *set : {replacements, properties}) {
    if (set) {
      auto property = set->find(key);
      if (property != set->end())
        return property->second.get();
    }
  }

  return nullptr;
}

AnimateableProperty *SequenceData::addReferenceAnimProperty(const std::vector<int> &reference,
                                                            int entry,
                                                            AnimateablePropertyType type,
                                                            float value)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  const auto key = std::make_pair(entry, type);

  if (m_reference_replacements) {
    auto replacements = m_reference_replacements->find(reference);
    if (replacements != m_reference_replacements->end()) {
      auto property = replacements->second->find(key);
      if (property != replacements->second->end())
        return property->second.get();
    }
  }

  std::shared_ptr<AnimateableProperty> &property = (*ensureReferenceProperties(reference))[key];

  if (!property)
    property = std::make_shared<AnimateableProperty>(1, value);

  return property.get();
}

void SequenceData::setReferenceAnimProperty(const std::vector<int> &reference,
                                            int entry,
                                            AnimateablePropertyType type,
                                            std::shared_ptr<AnimateableProperty> property)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  // versions keep the replacements they were published with, the other sets are shared
  std::shared_ptr<ReferenceReplacements> replacements =
      m_reference_replacements ?
          std::make_shared<ReferenceReplacements>(*m_reference_replacements) :
          std::make_shared<ReferenceReplacements>();
  std::shared_ptr<const ReferenceProperties> &old_properties = (*replacements)[reference];
  std::shared_ptr<ReferenceProperties> properties = old_properties ?
                                                        std::make_shared<ReferenceProperties>(
                                                            *old_properties) :
                                                        std::make_shared<ReferenceProperties>();
  (*properties)[std::make_pair(entry, type)] = std::move(property);
  old_properties = std::move(properties);

  // the caller's thread releases the replaced map, readers don't keep it
  m_reference_replacements = std::move(replacements);
  m_modified = true;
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

  if (m_reference_replacements) {
    m_reference_replacements = nullptr;
    m_modified = true;
  }
}

}  // namespace blender::bke::sound

#endif
