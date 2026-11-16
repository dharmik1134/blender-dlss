/* SPDX-FileCopyrightText: 2009-2025 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#pragma once

#if defined(WITH_AUDASPACE) && defined(WITH_RUBBERBAND)

#  include "sound_animateable_property.hh"
#  include <fx/Effect.h>
#  include <fx/TimeStretchPitchScale.h>

namespace blender::bke::sound {

class AnimateableTimeStretchPitchScaleReader;

/**
 * This sound allows a sound to be time-stretched and pitch scaled with animation support
 * \note The reader has to be seekable.
 */
class AnimateableTimeStretchPitchScale : public aud::Effect {
 private:
  /**
   * The FPS of the animation system.
   */
  float m_fps;

  /**
   * The animateable time-stretch property.
   */
  std::shared_ptr<AnimateableProperty> m_timeStretch;

  /**
   * The animateable pitch-scale property.
   */
  std::shared_ptr<AnimateableProperty> m_pitchScale;

  /**
   * Rubberband stretcher quality options.
   */
  aud::StretcherQuality m_quality;

  /**
   * Whether to preserve the vocal formants for the stretcher.
   */
  bool m_preserveFormant;

  // delete copy constructor and operator=
  AnimateableTimeStretchPitchScale(const AnimateableTimeStretchPitchScale &) = delete;
  AnimateableTimeStretchPitchScale &operator=(const AnimateableTimeStretchPitchScale &) = delete;

 public:
  /**
   * Creates a new time-stretch, pitch-scaled sound that can be animated.
   * \param sound The input sound.
   * \param fps The fps of the animation system.
   * \param timeRatio The starting factor by which to stretch or compress time.
   * \param pitchScale The starting factor by which to adjust the pitch.
   * \param quality The processing quality level of the stretcher.
   * \param preserveFormant Whether to preserve the vocal formants for the stretcher.
   */
  AnimateableTimeStretchPitchScale(std::shared_ptr<aud::ISound> sound,
                                   float fps,
                                   float timeStretch,
                                   float pitchScale,
                                   aud::StretcherQuality quality,
                                   bool preserveFormant);

  /**
   * Creates a new time-stretch, pitch-scaled sound that can be animated.
   * \param sound The input sound.
   * \param fps The fps of the anumation system.
   * \param timeRatio The animateable time-stretch property.
   * \param pitchScale The animateable pitch-scale property.
   * \param quality The processing quality level of the stretcher.
   * \param preserveFormant Whether to preserve the vocal formants for the stretcher.
   */
  AnimateableTimeStretchPitchScale(std::shared_ptr<aud::ISound> sound,
                                   float fps,
                                   std::shared_ptr<AnimateableProperty> timeStretch,
                                   std::shared_ptr<AnimateableProperty> pitchScale,
                                   aud::StretcherQuality quality,
                                   bool preserveFormant);

  /**
   * Returns whether formant preservation is enabled.
   */
  bool getPreserveFormant() const;

  /**
   * Returns the quality of the stretcher.
   */
  aud::StretcherQuality getStretcherQuality() const;

  /**
   * Retrieves one of the animated properties of the sound.
   * \param type Which animated property to retrieve.
   * \return A shared pointer to the animated property
   */
  std::shared_ptr<AnimateableProperty> getAnimProperty(AnimateablePropertyType type);

  /**
   * Retrieves the animation system's FPS.
   * \return The animation system's FPS.
   */
  float getFPS() const;

  /**
   * Sets the animation system's FPS.
   * \param fps The new FPS.
   */
  void setFPS(float fps);

  virtual std::shared_ptr<aud::IReader> createReader();

  /**
   * Creates a reader that reads another time-stretch property than the one of the sound, see
   * AnimateableTimeStretchPitchScaleReader::setTimeStretch().
   * \param timeStretch The property, which the caller keeps while the reader uses it.
   * \return The reader.
   */
  std::shared_ptr<AnimateableTimeStretchPitchScaleReader> createReader(
      AnimateableProperty *timeStretch);
};

}  // namespace blender::bke::sound

#endif
