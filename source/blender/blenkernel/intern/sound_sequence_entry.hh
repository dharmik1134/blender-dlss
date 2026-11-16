/* SPDX-FileCopyrightText: 2009-2016 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#pragma once

#if defined(WITH_AUDASPACE)

#  include "sound_animateable_property.hh"
#  include "sound_sequence_data.hh"
#  include <util/ILockable.h>

#  include <limits>
#  include <memory>
#  include <mutex>

namespace aud {
class ISound;
}  // namespace aud

namespace blender::bke::sound {

/**
 * The state of a sequenced entry that is read when mixing, apart from its animated properties.
 * Entries replace their state as a whole, so readers always see a consistent one.
 */
struct EntryState {
  /// The sound this entry plays.
  std::shared_ptr<aud::ISound> sound;

  /// The begin time.
  double begin = 0;

  /// The end time.
  double end = 0;

  /// How many seconds are skipped at the beginning.
  double skip = 0;

  /// Whether the entry is muted.
  bool muted = false;

  /// Whether the position to the listener is relative or absolute
  bool relative = true;

  /// Maximum volume.
  float volume_max = 1.0f;

  /// Minimum volume.
  float volume_min = 0.0f;

  /// Maximum distance.
  float distance_max = std::numeric_limits<float>::max();

  /// Reference distance;
  float distance_reference = 1.0f;

  /// Attenuation
  float attenuation = 1.0f;

  /// Cone outer angle.
  float cone_angle_outer = 360.0f;

  /// Cone inner angle.
  float cone_angle_inner = 360.0f;

  /// Cone outer volume.
  float cone_volume_outer = 0.0f;

  /// The animated pitch. Strips replace it as a whole when their retiming changes, speakers write
  /// the values of evaluated frames to it.
  std::shared_ptr<AnimateableProperty> pitch;

  /// The animated time stretch of the sound if it is an AnimateableTimeStretchPitchScale, which
  /// strips replace like the pitch, otherwise nullptr. Readers of the sound read this one instead
  /// of the property of the sound.
  std::shared_ptr<AnimateableProperty> time_stretch;

  bool operator==(const EntryState &other) const = default;
};

/**
 * This class represents a sequenced entry in a sequencer sound.
 */
class SequenceEntry : public aud::ILockable {
  friend class SequenceData;
  friend class SequenceHandle;

 private:
  /// The status of the entry. Changes every time a non-animated 3D parameter changes.
  int m_status;

  /// The positional status of the entry. Changes every time the entry is moved.
  int m_pos_status;

  /// The sound status, changed when the sound is changed.
  int m_sound_status;

  /// The unique (regarding the sound) ID of the entry.
  int m_id;

  /// The state of the entry, replaced as a whole and never modified.
  std::shared_ptr<const EntryState> m_state;

  /// The mutex for locking.
  std::recursive_mutex m_mutex;

  /// The animated volume.
  AnimateableProperty m_volume;

  /// The animated panning.
  AnimateableProperty m_panning;

  /// The animated location.
  AnimateableProperty m_location;

  /// The animated orientation.
  AnimateableProperty m_orientation;

  // delete copy constructor and operator=
  SequenceEntry(const SequenceEntry &) = delete;
  SequenceEntry &operator=(const SequenceEntry &) = delete;

  /**
   * Retrieves the position in the sound that seeking to a sequence position results in.
   * \param state The state of the entry, its current one or a published one.
   * \param position The position in the sequence in seconds.
   * \param fps The FPS of the sequence.
   * \return The position in the sound in seconds.
   */
  double getSoundPosition(const EntryState &state, double position, float fps);

 public:
  /**
   * Creates a new sequenced entry.
   * \param sound The sound this entry should play.
   * \param begin The start time.
   * \param end The end time or a negative value if determined by the sound.
   * \param skip How much seconds should be skipped at the beginning.
   * \param id The ID of the entry.
   */
  SequenceEntry(std::shared_ptr<aud::ISound> sound, double begin, double end, double skip, int id);

  virtual ~SequenceEntry();

  /**
   * Locks the entry.
   */
  virtual void lock();

  /**
   * Unlocks the previously locked entry.
   */
  virtual void unlock();

  /**
   * Retrieves the state of the entry.
   * \return The state, which is never modified.
   */
  std::shared_ptr<const EntryState> getState();

  /**
   * Replaces the state of the entry. Readers apply the changes, restart the sound when it changed
   * and seek when the entry moved.
   * \param state The new state.
   * \return The replaced state, for the caller to release after unlocking, see
   *         SequenceData::setEntryState().
   */
  std::shared_ptr<const EntryState> setState(std::shared_ptr<const EntryState> state);

  /**
   * Retrieves the part of the sound that is played during a part of the sequence.
   * \param begin The start of the part of the sequence in seconds.
   * \param end The end of the part of the sequence in seconds.
   * \param fps The FPS of the sequence.
   * \param[out] sound_begin The start position in the sound in seconds.
   * \param[out] sound_end The end position in the sound in seconds.
   * \return Whether the entry is played during the part of the sequence.
   */
  bool getSoundRange(double begin, double end, float fps, double &sound_begin, double &sound_end);

  /**
   * Retrieves the ID of the entry.
   * \return The ID of the entry.
   */
  int getID() const;

  /**
   * Retrieves one of the animated properties of the entry.
   * \param type Which animated property to retrieve.
   * \return A pointer to the animated property, valid as long as the entry is, and for the pitch
   *         as long as the state of the entry keeps it, see EntryState::pitch.
   */
  AnimateableProperty *getAnimProperty(AnimateablePropertyType type);
};

}  // namespace blender::bke::sound

#endif
