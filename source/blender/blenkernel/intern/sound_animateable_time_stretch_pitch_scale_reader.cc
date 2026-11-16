/* SPDX-FileCopyrightText: 2009-2025 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#include "sound_animateable_time_stretch_pitch_scale_reader.hh"

#if defined(WITH_AUDASPACE) && defined(WITH_RUBBERBAND)

#  include <IReader.h>

namespace blender::bke::sound {

AnimateableTimeStretchPitchScaleReader::AnimateableTimeStretchPitchScaleReader(
    std::shared_ptr<aud::IReader> reader,
    float fps,
    std::shared_ptr<AnimateableProperty> timeStretch,
    std::shared_ptr<AnimateableProperty> pitchScale,
    aud::StretcherQuality quality,
    bool preserveFormant,
    AnimateableProperty *timeStretchRead)
    : aud::TimeStretchPitchScaleReader(
          reader,
          (timeStretchRead ? timeStretchRead : timeStretch.get())->readSingle(0),
          pitchScale->readSingle(0),
          quality,
          preserveFormant),
      m_fps(fps),
      m_timeStretch(timeStretch),
      m_timeStretchRead(timeStretchRead ? timeStretchRead : timeStretch.get()),
      m_pitchScale(pitchScale)
{
}

void AnimateableTimeStretchPitchScaleReader::setTimeStretch(AnimateableProperty *timeStretch)
{
  m_timeStretchRead = timeStretch;
}

void AnimateableTimeStretchPitchScaleReader::read(int &length, bool &eos, aud::sample_t *buffer)
{
  int position = getPosition();

  double time = double(position) / double(m_reader->getSpecs().rate);
  float frame = time * m_fps;

  float timeRatio = m_timeStretchRead->readSingle(frame);
  setTimeRatio(timeRatio);
  float pitchScale = m_pitchScale->readSingle(frame);
  setPitchScale(pitchScale);
  aud::TimeStretchPitchScaleReader::read(length, eos, buffer);
}

void AnimateableTimeStretchPitchScaleReader::seek(int position)
{
  const double sampleRate = double(m_reader->getSpecs().rate);
  const double samplesPerFrame = sampleRate / m_fps;
  const double frame = double(position) / samplesPerFrame;

  float timeRatio = m_timeStretchRead->readSingle(frame);
  setTimeRatio(timeRatio);
  float pitchScale = m_pitchScale->readSingle(frame);
  setPitchScale(pitchScale);

  const int totalFrames = static_cast<int>(frame);

  float ratio = 1.0f;

  double inputSamplePos = 0.0;

  AnimateableProperty &timeStretch = *m_timeStretchRead;
  std::lock_guard<aud::ILockable> lock(timeStretch);

  const int bufferFrames = timeStretch.getBufferPosition() + timeStretch.getBufferLength();

  // the ratios are read in parts, frames before the buffer have the ratio of its first frame
  aud::sample_t animationSamples[256];

  for (int frameIndex = 0; frameIndex < std::min(bufferFrames, totalFrames); frameIndex++) {
    if (frameIndex % 256 == 0)
      timeStretch.readFrames(frameIndex,
                             std::min(std::min(bufferFrames, totalFrames) - frameIndex, 256),
                             animationSamples);

    ratio = std::max(animationSamples[frameIndex % 256], 1.0f / 256.0f);
    inputSamplePos += samplesPerFrame / ratio;
  }

  if (totalFrames > bufferFrames) {
    // The position is past the end of animation buffer and so use the last read ratio
    // This already includes the fractional frame
    inputSamplePos += (samplesPerFrame * (frame - bufferFrames)) / ratio;
  }
  else {
    // The position is before the end of the animation buffer and so read one last time for the
    // remaining fractional frame
    double remainderFrame = frame - totalFrames;

    float remainderRatio = std::max(timeStretch.readSingle(frame), 1.0f / 256.0f);

    inputSamplePos += (samplesPerFrame * remainderFrame) / remainderRatio;
  }

  m_reader->seek(static_cast<int>(inputSamplePos));
  m_finishedReader = false;
  m_stretcher->reset();
  reset();
  m_position = position;
}

}  // namespace blender::bke::sound

#endif
