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

#  include <IReader.h>
#  include <devices/ReadDevice.h>

#  include <vector>

namespace blender::bke::sound {

class SequenceHandle;

/**
 * This reader plays back sequenced entries.
 */
class SequenceReader : public aud::IReader {
 private:
  /**
   * The current position.
   */
  int m_position;

  /**
   * The output specification of the reader.
   */
  const aud::Specs m_specs;

  /**
   * The read device used to mix the sounds correctly.
   */
  aud::ReadDevice m_device;

  /**
   * Saves the sequence the reader belongs to.
   */
  std::shared_ptr<SequenceData> m_sequence;

  /**
   * The animated properties of the reference that plays the sequence, see
   * SequenceData::getReferenceProperties(). Null if a device plays the sequence. The handles use
   * them, so they are destroyed after the handles.
   */
  std::shared_ptr<const SequenceData::ReferenceProperties> m_reference_properties;

  /**
   * The list of playback handles for the entries.
   */
  std::list<std::shared_ptr<SequenceHandle>> m_handles;

  /**
   * Last status read from the sequence.
   */
  int m_status;

  /**
   * Last entry status read from the sequence.
   */
  int m_entry_status;

  /**
   * The IDs of the entries that play the sequence, empty if a device plays it, see
   * SequenceData::getReferenceAnimProperty().
   */
  std::vector<int> m_reference;

  // delete copy constructor and operator=
  SequenceReader(const SequenceReader &) = delete;
  SequenceReader &operator=(const SequenceReader &) = delete;

 public:
  /**
   * Creates a resampling reader.
   * \param sequence The sequence data.
   * \param specs The output specification.
   * \param quality Resampling quality vs performance option.
   * \param reference The IDs of the entries that play the sequence, whose animated properties
   *        are read, see SequenceData::getReferenceAnimProperty().
   */
  SequenceReader(std::shared_ptr<SequenceData> sequence,
                 aud::Specs specs,
                 aud::ResampleQuality quality = aud::ResampleQuality::FASTEST,
                 std::vector<int> reference = std::vector<int>());

  /**
   * Destroys the reader.
   */
  ~SequenceReader();

  virtual bool isSeekable() const;
  virtual void seek(int position);
  virtual int getLength() const;
  virtual int getPosition() const;
  virtual aud::Specs getSpecs() const;
  virtual void read(int &length, bool &eos, aud::sample_t *buffer);
};

}  // namespace blender::bke::sound

#endif
