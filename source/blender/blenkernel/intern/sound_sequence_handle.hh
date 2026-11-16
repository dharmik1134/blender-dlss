/* SPDX-FileCopyrightText: 2009-2016 Jörg Müller
 * SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

/** \file
 * \ingroup bke
 */

#pragma once

#if defined(WITH_AUDASPACE)

#  include "sound_sequence_data.hh"

#  include <Audaspace.h>

#  include <memory>
#  include <vector>

namespace aud {
class ReadDevice;
class IHandle;
class I3DHandle;
}  // namespace aud

namespace blender::bke::sound {

class AnimateableTimeStretchPitchScaleReader;
class SequenceEntry;
class SequenceReader;
struct EntryState;

/**
 * The state of an entry that a handle plays, from a published version or from the entry.
 */
struct EntryView {
  /// The state of the entry.
  const EntryState *state;

  /// The status, positional status and sound status of the entry, see SequenceEntry.
  int status;
  int pos_status;
  int sound_status;

  /// The version of the sequence that the entry plays, see TimelineEntry::sequence, or nullptr.
  const TimelineVersion *sequence;

  /// The replaced properties of the reference that plays the sequence of the entry in the version,
  /// see SequenceData::findReferenceReplacements(), or nullptr.
  const ReferenceProperties *reference_replacements;
};

/**
 * Represents a playing sequenced entry.
 */
class SequenceHandle {
  friend class SequenceReader;

 private:
  /// The entry this handle belongs to.
  std::shared_ptr<SequenceEntry> m_entry;

  /// The handle in the read device.
  std::shared_ptr<aud::IHandle> m_handle;

  /// The 3D handle in the read device.
  std::shared_ptr<aud::I3DHandle> m_3dhandle;

  /// The reader of the sequence that the entry plays when it reads the versions that the views
  /// of the entry provide, see EntryView::sequence.
  std::shared_ptr<SequenceReader> m_sequence_reader;

  /// The reader of an animated time-stretch sound, which reads the time stretch of the entry's
  /// state, see EntryState::time_stretch.
  std::shared_ptr<AnimateableTimeStretchPitchScaleReader> m_time_stretch_reader;

  /// The index of the entry in the versions that the reader of this handle reads, see
  /// TimelineVersion::entries.
  int m_index;

  /// Whether the sound is playable.
  bool m_valid;

  /// The last read status from the entry.
  int m_status;

  /// The last position status from the entry.
  int m_pos_status;

  /// The last sound status from the entry.
  int m_sound_status;

  /// The read device this handle is played on.
  aud::ReadDevice &m_device;

  /// The IDs of the entries that play the sequence of the entry, see
  /// SequenceData::getReferenceAnimProperty().
  std::vector<int> m_reference;

  /// The animated properties of the reference, owned by the reader of the reference, or nullptr
  /// if a device plays the sequence of the entry.
  const ReferenceProperties *m_reference_properties;

  // delete copy constructor and operator=
  SequenceHandle(const SequenceHandle &) = delete;
  SequenceHandle &operator=(const SequenceHandle &) = delete;

  /**
   * Starts playing back the handle.
   * \param view The state of the entry.
   */
  void start(const EntryView &view);

  /**
   * Updates the handle state depending on position.
   * \param view The state of the entry.
   * \param position Current playback position in seconds.
   * \return Whether the handle is valid.
   */
  bool updatePosition(const EntryView &view, double position);

  /// Lets the readers of a played sequence or time stretch read the state of the view.
  void setVersionedReaders(const EntryView &view);

 public:
  /**
   * Creates a new sequenced handle.
   * \param entry The entry this handle plays.
   * \param device The read device to play on.
   * \param reference The IDs of the entries that play the sequence of the entry.
   * \param reference_properties The animated properties of the reference, or nullptr.
   */
  SequenceHandle(std::shared_ptr<SequenceEntry> entry,
                 aud::ReadDevice &device,
                 const std::vector<int> &reference,
                 const ReferenceProperties *reference_properties);

  /**
   * Destroys the handle.
   */
  ~SequenceHandle();

  /**
   * Compares whether this handle is playing the same entry as supplied.
   * \param entry The entry to compare to.
   * \return Whether the entries ID is smaller, equal or bigger.
   */
  int compare(std::shared_ptr<SequenceEntry> entry) const;

  /**
   * Stops playing back the handle.
   */
  void stop();

  /**
   * Updates the handle for playback.
   * \param view The state of the entry.
   * \param position The current time during playback.
   * \param frame The current frame during playback.
   * \param fps The animation frames per second.
   */
  void update(const EntryView &view, double position, float frame, float fps);

  /**
   * Seeks the handle to a specific time position.
   * \param view The state of the entry.
   * \param position The time to seek to.
   * \param fps The animation frames per second.
   * \return Whether the handle is valid.
   */
  bool seek(const EntryView &view, double position, float fps);
};

}  // namespace blender::bke::sound

#endif
