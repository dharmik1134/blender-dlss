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

class SequenceEntry;

/**
 * Represents a playing sequenced entry.
 */
class SequenceHandle {
 private:
  /// The entry this handle belongs to.
  std::shared_ptr<SequenceEntry> m_entry;

  /// The handle in the read device.
  std::shared_ptr<aud::IHandle> m_handle;

  /// The 3D handle in the read device.
  std::shared_ptr<aud::I3DHandle> m_3dhandle;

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
  const SequenceData::ReferenceProperties *m_reference_properties;

  // delete copy constructor and operator=
  SequenceHandle(const SequenceHandle &) = delete;
  SequenceHandle &operator=(const SequenceHandle &) = delete;

  /**
   * Starts playing back the handle.
   */
  void start();

  /**
   * Updates the handle state depending on position.
   * \param position Current playback position in seconds.
   * \return Whether the handle is valid.
   */
  bool updatePosition(double position);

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
                 const SequenceData::ReferenceProperties *reference_properties);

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
   * \param position The current time during playback.
   * \param frame The current frame during playback.
   * \param fps The animation frames per second.
   */
  void update(double position, float frame, float fps);

  /**
   * Seeks the handle to a specific time position.
   * \param position The time to seek to.
   * \param fps The animation frames per second.
   * \return Whether the handle is valid.
   */
  bool seek(double position, float fps);
};

}  // namespace blender::bke::sound

#endif
