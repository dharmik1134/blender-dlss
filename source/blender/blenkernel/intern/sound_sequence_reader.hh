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
  std::shared_ptr<const ReferenceProperties> m_reference_properties;

  /**
   * The replaced properties of the reference in the version that the reader mixes, see
   * SequenceData::findReferenceReplacements(), or nullptr. Set by updateVersion(), valid while the
   * version is.
   */
  const ReferenceProperties *m_reference_replacements;

  /**
   * The list of playback handles for the entries.
   */
  std::list<std::shared_ptr<SequenceHandle>> m_handles;

  /**
   * The listener settings of the sequence that the device uses.
   */
  SequenceState m_listener;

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
   * \param add Whether to add handles for added entries. Seeking only seeks the existing
   *        handles, reading adds them.
   * \return The version, or nullptr if a Parent reader doesn't have a version.
   */
  const TimelineVersion *updateVersion(bool add);

  /**
   * Removes handles of removed entries and adds handles for added entries, so that the handles
   * play the entries of the version, which are sorted by their ID.
   * \param add Whether to add handles for added entries.
   */
  void updateHandles(const TimelineVersion &version, bool add);

  /**
   * Retrieves the state of the entry of a handle.
   * \param version The version that the reader mixes.
   * \param handle The handle.
   */
  EntryView entryView(const TimelineVersion &version, const SequenceHandle &handle) const;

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
                 Source source = Source::Published);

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
