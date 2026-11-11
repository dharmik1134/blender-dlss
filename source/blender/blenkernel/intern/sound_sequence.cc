/* SPDX-FileCopyrightText: 2009-2016 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#include "sound_sequence.hh"

#if defined(WITH_AUDASPACE)

#  include "sound_sequence_data.hh"
#  include "sound_sequence_reader.hh"

namespace blender::bke::sound {

Sequence::Sequence(aud::Specs specs, float fps, bool muted)
{
  m_sequence = std::shared_ptr<SequenceData>(new SequenceData(specs, fps, muted));
}

aud::Specs Sequence::getSpecs() const
{
  return m_sequence->getSpecs();
}

float Sequence::getFPS() const
{
  return m_sequence->getFPS();
}

void Sequence::setFPS(float fps)
{
  m_sequence->setFPS(fps);
}

std::shared_ptr<const SequenceState> Sequence::getState() const
{
  return m_sequence->getState();
}

void Sequence::setState(std::shared_ptr<const SequenceState> state)
{
  m_sequence->setState(std::move(state));
}

std::shared_ptr<const TimelineVersion> Sequence::publish()
{
  // destroys the replaced versions after the sequences are unlocked
  TimelinePublication publication;
  return m_sequence->publish(publication);
}

AnimateableProperty *Sequence::getAnimProperty(AnimateablePropertyType type)
{
  return m_sequence->getAnimProperty(type);
}

std::shared_ptr<SequenceEntry> Sequence::add(std::shared_ptr<aud::ISound> sound,
                                             double begin,
                                             double end,
                                             double skip)
{
  return m_sequence->add(sound, begin, end, skip);
}

void Sequence::remove(std::shared_ptr<SequenceEntry> entry)
{
  m_sequence->remove(entry);
}

void Sequence::releaseRemovedEntries()
{
  m_sequence->releaseRemovedEntries();
}

void Sequence::setEntryState(const std::shared_ptr<SequenceEntry> &entry,
                             std::shared_ptr<const EntryState> state)
{
  m_sequence->setEntryState(entry, std::move(state));
}

bool Sequence::isRead() const
{
  // readers keep the data, only the sequence keeps it otherwise
  return m_sequence.use_count() > 1;
}

AnimateableProperty *Sequence::addReferenceAnimProperty(const std::vector<int> &reference,
                                                        int entry,
                                                        AnimateablePropertyType type,
                                                        float value)
{
  return m_sequence->addReferenceAnimProperty(reference, entry, type, value);
}

void Sequence::setReferenceAnimProperty(const std::vector<int> &reference,
                                        int entry,
                                        AnimateablePropertyType type,
                                        std::unique_ptr<AnimateableProperty> property)
{
  m_sequence->setReferenceAnimProperty(reference, entry, type, std::move(property));
}

void Sequence::clearReferenceAnimProperties()
{
  m_sequence->clearReferenceAnimProperties();
}

std::shared_ptr<aud::IReader> Sequence::createReferenceReader(std::vector<int> reference)
{
  return std::shared_ptr<aud::IReader>(new SequenceReader(
      m_sequence, m_sequence->getSpecs(), aud::ResampleQuality::FASTEST, std::move(reference)));
}

std::shared_ptr<aud::IReader> Sequence::createQualityReader(aud::Specs specs,
                                                            aud::ResampleQuality quality)
{
  return std::shared_ptr<aud::IReader>(new SequenceReader(m_sequence, specs, quality));
}

std::shared_ptr<aud::IReader> Sequence::createPublishedReader(aud::Specs specs,
                                                              aud::ResampleQuality quality)
{
  return std::shared_ptr<aud::IReader>(new SequenceReader(
      m_sequence, specs, quality, std::vector<int>(), SequenceReader::Source::Published));
}

std::shared_ptr<SequenceReader> Sequence::createVersionReader(aud::Specs specs,
                                                              aud::ResampleQuality quality)
{
  return std::make_shared<SequenceReader>(
      m_sequence, specs, quality, std::vector<int>(), SequenceReader::Source::Parent);
}

std::shared_ptr<aud::IReader> Sequence::createReader()
{
  return std::shared_ptr<aud::IReader>(new SequenceReader(m_sequence, m_sequence->getSpecs()));
}

}  // namespace blender::bke::sound

#endif
