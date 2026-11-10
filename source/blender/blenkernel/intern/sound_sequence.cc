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

void Sequence::mute(bool muted)
{
  m_sequence->mute(muted);
}

bool Sequence::isMuted() const
{
  return m_sequence->isMuted();
}

float Sequence::getSpeedOfSound() const
{
  return m_sequence->getSpeedOfSound();
}

void Sequence::setSpeedOfSound(float speed)
{
  m_sequence->setSpeedOfSound(speed);
}

float Sequence::getDopplerFactor() const
{
  return m_sequence->getDopplerFactor();
}

void Sequence::setDopplerFactor(float factor)
{
  m_sequence->setDopplerFactor(factor);
}

aud::DistanceModel Sequence::getDistanceModel() const
{
  return m_sequence->getDistanceModel();
}

void Sequence::setDistanceModel(aud::DistanceModel model)
{
  m_sequence->setDistanceModel(model);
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

std::shared_ptr<aud::IReader> Sequence::createReader()
{
  return std::shared_ptr<aud::IReader>(new SequenceReader(m_sequence, m_sequence->getSpecs()));
}

}  // namespace blender::bke::sound

#endif
