/* SPDX-FileCopyrightText: 2009-2016 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#include "sound_sequence_data.hh"

#if defined(WITH_AUDASPACE)

#  include "sound_sequence_entry.hh"
#  include "sound_sequence_reader.hh"

#  include <mutex>

namespace blender::bke::sound {

SequenceData::SequenceData(aud::Specs specs, float fps, bool muted)
    : m_specs(specs),
      m_status(0),
      m_entry_status(0),
      m_id(0),
      m_muted(muted),
      m_fps(fps),
      m_speed_of_sound(343.3f),
      m_doppler_factor(1),
      m_distance_model(aud::DISTANCE_MODEL_INVERSE_CLAMPED),
      m_volume(1, 1.0f),
      m_location(3),
      m_orientation(4)
{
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

void SequenceData::mute(bool muted)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  m_muted = muted;
}

bool SequenceData::isMuted() const
{
  return m_muted;
}

float SequenceData::getSpeedOfSound() const
{
  return m_speed_of_sound;
}

void SequenceData::setSpeedOfSound(float speed)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  m_speed_of_sound = speed;
  m_status++;
}

float SequenceData::getDopplerFactor() const
{
  return m_doppler_factor;
}

void SequenceData::setDopplerFactor(float factor)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  m_doppler_factor = factor;
  m_status++;
}

aud::DistanceModel SequenceData::getDistanceModel() const
{
  return m_distance_model;
}

void SequenceData::setDistanceModel(aud::DistanceModel model)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  m_distance_model = model;
  m_status++;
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
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  std::shared_ptr<SequenceEntry> entry = std::shared_ptr<SequenceEntry>(
      new SequenceEntry(sound, begin, end, skip, m_id++));

  m_entries.push_back(entry);
  m_entry_status++;

  return entry;
}

void SequenceData::remove(std::shared_ptr<SequenceEntry> entry)
{
  std::lock_guard<std::recursive_mutex> lock(m_mutex);

  m_entries.remove(entry);
  m_entry_status++;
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
