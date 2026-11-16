/* SPDX-FileCopyrightText: 2009-2025 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#pragma once

#if defined(WITH_AUDASPACE) && defined(WITH_RUBBERBAND)

#  include "sound_animateable_time_stretch_pitch_scale.hh"
#  include <fx/TimeStretchPitchScaleReader.h>

namespace blender::bke::sound {

/**
 * This class reads from another reader and applies time-stretching and pitch scaling with support
 * for animating both properties.
 */
class AnimateableTimeStretchPitchScaleReader : public aud::TimeStretchPitchScaleReader {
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
   * The time-stretch property that is read, m_timeStretch or the one that the owner of the reader
   * sets, see setTimeStretch().
   */
  AnimateableProperty *m_timeStretchRead;

  /**
   * The animateable pitch-scale property.
   */
  std::shared_ptr<AnimateableProperty> m_pitchScale;

  // delete copy constructor and operator=
  AnimateableTimeStretchPitchScaleReader(const AnimateableTimeStretchPitchScaleReader &) = delete;
  AnimateableTimeStretchPitchScaleReader &operator=(
      const AnimateableTimeStretchPitchScaleReader &) = delete;

 public:
  /**
   * Creates a new animateable time-stretch, pitch scale reader.
   * \param reader The input reader.
   * \param fps The FPS of the animation system.
   * \param timeStretch The animateable time-stretch property.
   * \param pitchScale The animateable pitch-scale property.
   * \param quality The stretcher quality options.
   * \param preserveFormant Whether to preserve vocal formants.
   * \param timeStretchRead The time-stretch property that is read instead of \a timeStretch,
   *        see setTimeStretch(), or nullptr.
   */
  AnimateableTimeStretchPitchScaleReader(std::shared_ptr<aud::IReader> reader,
                                         float fp,
                                         std::shared_ptr<AnimateableProperty> timeStretch,
                                         std::shared_ptr<AnimateableProperty> pitchScale,
                                         aud::StretcherQuality quality,
                                         bool preserveFormant,
                                         AnimateableProperty *timeStretchRead = nullptr);

  /**
   * Sets the time-stretch property that is read instead of the one of the sound, like the one of
   * a published version of an entry playing the sound, see EntryState::time_stretch. Its owner
   * sets it before each read and seek and keeps it while the reader uses it.
   * \param timeStretch The property.
   */
  void setTimeStretch(AnimateableProperty *timeStretch);

  virtual void read(int &length, bool &eos, aud::sample_t *buffer) override;

  virtual void seek(int position) override;
};

}  // namespace blender::bke::sound

#endif
