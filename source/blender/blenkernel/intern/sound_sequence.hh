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
#  include <ISound.h>
#  include <devices/I3DDevice.h>
#  include <respec/Specification.h>

#  include <list>
#  include <vector>

namespace blender::bke::sound {

class SequenceEntry;
class SequenceData;
struct EntryState;
struct SequenceState;
class SequenceReader;
struct TimelineVersion;

/**
 * This sound represents sequenced entries to play a sound scene.
 */
class Sequence : public aud::ISound {
  friend class SequenceData;
  friend class SequenceHandle;
  friend class SequenceReader;

 private:
  /// The sequence.
  std::shared_ptr<SequenceData> m_sequence;

  // delete copy constructor and operator=
  Sequence(const Sequence &) = delete;
  Sequence &operator=(const Sequence &) = delete;

 public:
  /**
   * Creates a new sound scene.
   * \param specs The output audio data specification.
   * \param fps The FPS of the scene.
   * \param muted Whether the whole scene is muted.
   */
  Sequence(aud::Specs specs, float fps, bool muted);

  /**
   * Retrieves the audio output specification of readers that don't have their own, like
   * createReader() and the readers of references.
   * \return The specification.
   */
  aud::Specs getSpecs() const;

  /**
   * Retrieves the scene's FPS.
   * \return The scene's FPS.
   */
  float getFPS() const;

  /**
   * Sets the scene's FPS.
   * \param fps The new FPS.
   */
  void setFPS(float fps);

  /**
   * Retrieves the state of the scene apart from its FPS, see SequenceData::getState().
   * \return The state.
   */
  std::shared_ptr<const SequenceState> getState() const;

  /**
   * Replaces the state of the scene apart from its FPS, see SequenceData::setState().
   * \param state The new state.
   */
  void setState(std::shared_ptr<const SequenceState> state);

  /**
   * Publishes the entries and state of the sequence and of the sequences it plays as new
   * versions, which readers of published versions read from then on, see
   * SequenceData::publish(). Replaced versions that nothing else keeps are destroyed by the
   * calling thread.
   * \return The published version of the sequence.
   */
  std::shared_ptr<const TimelineVersion> publish();

  /**
   * Retrieves one of the animated properties of the sound.
   * \param type Which animated property to retrieve.
   * \return A pointer to the animated property, valid as long as the
   *         sound is.
   */
  AnimateableProperty *getAnimProperty(AnimateablePropertyType type);

  /**
   * Adds a new entry to the scene.
   * \param sound The sound this entry should play.
   * \param begin The start time.
   * \param end The end time or a negative value if determined by the sound.
   * \param skip How much seconds should be skipped at the beginning.
   * \return The entry added.
   */
  std::shared_ptr<SequenceEntry> add(std::shared_ptr<aud::ISound> sound,
                                     double begin,
                                     double end,
                                     double skip);

  /**
   * Removes an entry from the scene.
   * \param entry The entry to remove.
   */
  void remove(std::shared_ptr<SequenceEntry> entry);

  /**
   * Destroys removed entries that nothing else uses anymore, see
   * SequenceData::releaseRemovedEntries().
   */
  void releaseRemovedEntries();

  /**
   * Replaces the state of one of the entries, see SequenceData::setEntryState().
   */
  void setEntryState(const std::shared_ptr<SequenceEntry> &entry,
                     std::shared_ptr<const EntryState> state);

  /**
   * Whether readers of the sequence exist.
   */
  bool isRead() const;

  /**
   * Retrieves an animated property that a reference to the scene reads instead of a property of
   * the scene or of one of its entries, and adds it if the reference doesn't have it yet, see
   * SequenceData::getReferenceAnimProperty().
   * \param reference The IDs of the entries from the scene that a device plays down to the entry
   *        that plays this scene.
   * \param entry The ID of the entry of the property, or -1 for a property of the scene.
   * \param type Which animated property to retrieve.
   * \param value The value of an added property.
   * \return A pointer to the animated property. It becomes invalid when setReferenceAnimProperty()
   *         replaces the same property or clearReferenceAnimProperties() is called, see
   *         SequenceData::getReferenceAnimProperty() for its lifetime and locking requirements.
   */
  AnimateableProperty *addReferenceAnimProperty(const std::vector<int> &reference,
                                                int entry,
                                                AnimateablePropertyType type,
                                                float value);

  /**
   * Replaces an animated property of a reference to the scene, see
   * SequenceData::setReferenceAnimProperty().
   * \param reference The IDs of the entries from the scene that a device plays down to the entry
   *        that plays this scene.
   * \param entry The ID of the entry of the property, or -1 for a property of the scene.
   * \param type Which animated property to replace.
   * \param property The new property.
   */
  void setReferenceAnimProperty(const std::vector<int> &reference,
                                int entry,
                                AnimateablePropertyType type,
                                std::unique_ptr<AnimateableProperty> property);

  /**
   * Removes the animated properties of all references to the scene.
   */
  void clearReferenceAnimProperties();

  /**
   * Creates a reader for a reference to the scene, which reads the animated properties of the
   * reference, see getReferenceAnimProperty().
   * \param reference The IDs of the entries from the scene that a device plays down to the entry
   *        that plays this scene.
   * \return The reader.
   */
  std::shared_ptr<aud::IReader> createReferenceReader(std::vector<int> reference);

  /**
   * Creates a new reader with its own output specification and resampling quality.
   * \param specs The output specification of the reader.
   * \param quality The resampling quality.
   * \return The new reader.
   */
  std::shared_ptr<aud::IReader> createQualityReader(aud::Specs specs,
                                                    aud::ResampleQuality quality);

  /**
   * Creates a reader that mixes the published versions of the sequence instead of its current
   * entries, see publish(). Each read uses the latest version.
   * \param specs The output specification of the reader.
   * \param quality The resampling quality.
   * \return The new reader.
   */
  std::shared_ptr<aud::IReader> createPublishedReader(aud::Specs specs,
                                                      aud::ResampleQuality quality);

  /**
   * Creates a reader that mixes the version of the sequence that its owner sets with
   * SequenceReader::setParentVersion(), like a version that publish() returned earlier.
   * \param specs The output specification of the reader.
   * \param quality The resampling quality.
   * \return The new reader.
   */
  std::shared_ptr<SequenceReader> createVersionReader(aud::Specs specs,
                                                      aud::ResampleQuality quality);

  virtual std::shared_ptr<aud::IReader> createReader();
};

}  // namespace blender::bke::sound

#endif
