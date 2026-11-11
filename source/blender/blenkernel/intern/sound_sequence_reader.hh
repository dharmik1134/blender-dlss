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
struct EntryView;

/**
 * This reader plays back sequenced entries.
 */
class SequenceReader : public aud::IReader {
 public:
  /** What the reader mixes. */
  enum class Source {
    /** The current entries and state of the sequence. */
    Model,
    /** The latest published version of the sequence, see SequenceData::publish(). */
    Published,
    /**
     * The version of the sequence that the reader of the entry playing it provides, or the owner
     * of the reader, see setParentVersion().
     */
    Parent,
  };

 private:
  /**
   * What the reader mixes.
   */
  const Source m_source;

  /**
   * The version that a Parent reader mixes, owned by the version of the sequence that plays it,
   * or by the owner of the reader. Only used while the reader of that sequence reads, which keeps
   * the version, or while the owner keeps it.
   */
  const TimelineVersion *m_parent_version;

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

  /**
   * Retrieves the version that the reader mixes and updates the handles to its entries. The
   * sequence must be locked.
   * \param add Whether to add handles for added entries. Like readers of the current entries,
   *        seeking only seeks the existing handles, reading adds them.
   * \return The version, or nullptr if the reader mixes the current entries or a Parent reader
   *         doesn't have a version.
   */
  const TimelineVersion *updateVersion(bool add);

  /**
   * Removes handles of removed entries and adds handles for added entries, so that the handles
   * play the entries, which are sorted by their ID.
   * \param entry Returns the entry of an element of the range.
   * \param add Whether to add handles for added entries.
   */
  template<typename Iterator, typename Entry>
  void updateHandles(Iterator begin, Iterator end, const Entry &entry, bool add);

  /**
   * Retrieves the state of the entry of a handle.
   * \param version The version that the reader mixes, or nullptr.
   * \param handle The handle.
   */
  static EntryView entryView(const TimelineVersion *version, const SequenceHandle &handle);

 public:
  /**
   * Creates a resampling reader.
   * \param sequence The sequence data.
   * \param specs The output specification.
   * \param quality Resampling quality vs performance option.
   * \param reference The IDs of the entries that play the sequence, whose animated properties
   *        are read, see SequenceData::getReferenceAnimProperty().
   * \param source What the reader mixes.
   */
  SequenceReader(std::shared_ptr<SequenceData> sequence,
                 aud::Specs specs,
                 aud::ResampleQuality quality = aud::ResampleQuality::FASTEST,
                 std::vector<int> reference = std::vector<int>(),
                 Source source = Source::Model);

  /**
   * Destroys the reader.
   */
  ~SequenceReader();

  /**
   * Sets the version that a Parent reader mixes, see Source::Parent. Called by the handle that
   * plays the reader before each read and seek, while holding the lock of the playing sequence,
   * or by the owner of the reader before reading it.
   * \param version The version, which the version of the playing sequence or the owner keeps
   *        while the reader uses it.
   */
  void setParentVersion(const TimelineVersion *version);

  virtual bool isSeekable() const;
  virtual void seek(int position);
  virtual int getLength() const;
  virtual int getPosition() const;
  virtual aud::Specs getSpecs() const;
  virtual void read(int &length, bool &eos, aud::sample_t *buffer);
};

}  // namespace blender::bke::sound

#endif
