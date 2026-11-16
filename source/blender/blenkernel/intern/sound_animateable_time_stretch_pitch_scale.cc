/* SPDX-FileCopyrightText: 2009-2025 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#include "sound_animateable_time_stretch_pitch_scale.hh"

#if defined(WITH_AUDASPACE) && defined(WITH_RUBBERBAND)

#  include "sound_animateable_time_stretch_pitch_scale_reader.hh"

namespace blender::bke::sound {

AnimateableTimeStretchPitchScale::AnimateableTimeStretchPitchScale(
    std::shared_ptr<aud::ISound> sound,
    float fps,
    float timeStretch,
    float pitchScale,
    aud::StretcherQuality quality,
    bool preserveFormant)
    : aud::Effect(sound),
      m_fps(fps),
      m_timeStretch(std::make_shared<AnimateableProperty>(1, timeStretch)),
      m_pitchScale(std::make_shared<AnimateableProperty>(1, pitchScale)),
      m_quality(quality),
      m_preserveFormant(preserveFormant)
{
}

AnimateableTimeStretchPitchScale::AnimateableTimeStretchPitchScale(
    std::shared_ptr<aud::ISound> sound,
    float fps,
    std::shared_ptr<AnimateableProperty> timeStretch,
    std::shared_ptr<AnimateableProperty> pitchScale,
    aud::StretcherQuality quality,
    bool preserveFormant)
    : aud::Effect(sound),
      m_fps(fps),
      m_timeStretch(timeStretch),
      m_pitchScale(pitchScale),
      m_quality(quality),
      m_preserveFormant(preserveFormant)
{
}

std::shared_ptr<aud::IReader> AnimateableTimeStretchPitchScale::createReader()
{
  return std::make_shared<AnimateableTimeStretchPitchScaleReader>(
      getReader(), m_fps, m_timeStretch, m_pitchScale, m_quality, m_preserveFormant);
}

std::shared_ptr<AnimateableTimeStretchPitchScaleReader> AnimateableTimeStretchPitchScale::
    createReader(AnimateableProperty *timeStretch)
{
  return std::make_shared<AnimateableTimeStretchPitchScaleReader>(
      getReader(), m_fps, m_timeStretch, m_pitchScale, m_quality, m_preserveFormant, timeStretch);
}

bool AnimateableTimeStretchPitchScale::getPreserveFormant() const
{
  return m_preserveFormant;
}

aud::StretcherQuality AnimateableTimeStretchPitchScale::getStretcherQuality() const
{
  return m_quality;
}

std::shared_ptr<AnimateableProperty> AnimateableTimeStretchPitchScale::getAnimProperty(
    AnimateablePropertyType type)
{
  switch (type) {
    case AP_TIME_STRETCH:
      return m_timeStretch;
    case AP_PITCH_SCALE:
      return m_pitchScale;
    default:
      return nullptr;
  }
}

float AnimateableTimeStretchPitchScale::getFPS() const
{
  return m_fps;
}

void AnimateableTimeStretchPitchScale::setFPS(float fps)
{
  m_fps = fps;
}

}  // namespace blender::bke::sound

#endif
