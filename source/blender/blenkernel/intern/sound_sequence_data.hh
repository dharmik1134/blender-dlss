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
#  include <devices/I3DDevice.h>
#  include <respec/Specification.h>
#  include <util/ILockable.h>

#  include <list>
#  include <map>
#  include <memory>
#  include <mutex>
#  include <vector>

namespace aud {
class ISound;
}  // namespace aud

namespace blender::bke::sound {

class SequenceEntry;
struct EntryState;

/**
 * The state of a sequence that is read when mixing, apart from its FPS and animated properties.
 * Sequences replace their state as a whole, so readers always see a consistent one.
 */
struct SequenceState {
  /// Whether the whole scene is muted.
  bool muted = false;

  /// Speed of Sound.
  float speed_of_sound = 343.3f;

  /// Doppler factor.
  float doppler_factor = 1.0f;

  /// Distance model.
  aud::DistanceModel distance_model = aud::DISTANCE_MODEL_INVERSE_CLAMPED;

  bool operator==(const SequenceState &other) const = default;
};

/**
 * This class represents sequenced entries to play a sound scene.
 */
class SequenceData : public aud::ILockable {
  friend class SequenceReader;

 public:
  /// The animated properties of a reference to the scene by entry ID, -1 for the scene, and type.
  typedef std::map<std::pair<int, AnimateablePropertyType>, std::unique_ptr<AnimateableProperty>>
      ReferenceProperties;

 private:
  /// The specification of readers that don't have their own, like the readers of references.
  const aud::Specs m_specs;

  /// The status of the sequence. Changes every time a listener setting changes.
  int m_status;

  /// The entry status. Changes every time an entry is removed or added.
  int m_entry_status;

  /// The next unused ID for the entries.
  int m_id;

  /// The sequenced entries.
  std::list<std::shared_ptr<SequenceEntry>> m_entries;

  /// Removed entries that readers may still play, see releaseRemovedEntries().
  std::vector<std::shared_ptr<SequenceEntry>> m_removed_entries;

  /// Sequences that entries played before their sound was replaced, which readers of the entries
  /// may still read, see setEntryState().
  std::vector<std::shared_ptr<aud::ISound>> m_replaced_sequences;

  /// The state of the sequence apart from its FPS, replaced as a whole and never modified.
  std::shared_ptr<const SequenceState> m_state;

  /// The FPS of the scene.
  float m_fps;

  /// The animated volume.
  AnimateableProperty m_volume;

  /// The animated listener location.
  AnimateableProperty m_location;

  /// The animated listener orientation.
  AnimateableProperty m_orientation;

  /// The animated properties of references to the scene by reference, see
  /// getReferenceProperties(). Readers of a reference keep its properties.
  std::map<std::vector<int>, std::shared_ptr<ReferenceProperties>> m_reference_properties;

  /**
   * Retrieves the animated properties of a reference and adds them if they don't exist yet, see
   * getReferenceProperties().
   */
  std::shared_ptr<ReferenceProperties> &ensureReferenceProperties(
      const std::vector<int> &reference);

  /// The mutex for locking.
  mutable std::recursive_mutex m_mutex;

  // delete copy constructor and operator=
  SequenceData(const SequenceData &) = delete;
  SequenceData &operator=(const SequenceData &) = delete;

 public:
  /**
   * Creates a new sound scene.
   * \param specs The output audio data specification.
   * \param fps The FPS of the scene.
   * \param muted Whether the whole scene is muted.
   */
  SequenceData(aud::Specs specs, float fps, bool muted);
  virtual ~SequenceData();

  /**
   * Locks the sequence.
   */
  virtual void lock();

  /**
   * Unlocks the previously locked sequence.
   */
  virtual void unlock();

  /**
   * Retrieves the audio output specification of readers that don't have their own.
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
   * Retrieves the state of the sequence apart from its FPS.
   * \return The state, which is never modified.
   */
  std::shared_ptr<const SequenceState> getState() const;

  /**
   * Replaces the state of the sequence apart from its FPS. Readers apply changed listener
   * settings.
   * \param state The new state.
   */
  void setState(std::shared_ptr<const SequenceState> state);

  /**
   * Retrieves one of the animated properties of the sequence.
   * \param type Which animated property to retrieve.
   * \return A pointer to the animated property, valid as long as the
   *         sequence is.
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
   * Removes an entry from the scene. The sequence keeps the entry until no reader uses it
   * anymore, see releaseRemovedEntries().
   * \param entry The entry to remove.
   */
  void remove(std::shared_ptr<SequenceEntry> entry);

  /**
   * Replaces the state of one of the entries, see SequenceEntry::setState(). When the entry
   * played another sequence, readers of the entry keep reading it until they notice the change,
   * so the sequence keeps it until they stopped, see releaseRemovedEntries().
   * \param entry The entry.
   * \param state The new state.
   */
  void setEntryState(const std::shared_ptr<SequenceEntry> &entry,
                     std::shared_ptr<const EntryState> state);

  /**
   * Destroys removed entries and replaced sequences that nothing else uses anymore. Readers stop
   * using a removed entry in their next read, but never destroy it, since the sequence still
   * keeps it, so that entries and their sounds and animated properties aren't destroyed on a
   * mixing thread. Called when adding and removing entries; call it regularly from a thread that
   * isn't mixing.
   */
  void releaseRemovedEntries();

  /**
   * Retrieves the animated properties that a reference to the scene reads instead of properties
   * of the scene or of its entries, see getReferenceAnimProperty(). References are the entries of
   * other scenes that play the scene. With these properties, references can have different
   * animation. The properties of a reference stay the same object while the caller keeps them,
   * so readers of a reference look them up once.
   * \param reference The IDs of the entries from the scene that a device plays down to the entry
   *        that plays this scene, see SequenceEntry::getID().
   * \return The properties of the reference, empty if it doesn't have any yet.
   */
  std::shared_ptr<const ReferenceProperties> getReferenceProperties(
      const std::vector<int> &reference);

  /**
   * Retrieves an animated property of a reference to the scene. Readers use the volume of the
   * scene and the volume and panning of its entries.
   * \param properties The properties of the reference, see getReferenceProperties().
   * \param entry The ID of the entry of the property, or -1 for a property of the scene.
   * \param type Which animated property to retrieve.
   * \return A pointer to the animated property, or nullptr if the reference doesn't have it. The
   *         sequence owns the property: the pointer becomes invalid when
   *         setReferenceAnimProperty() replaces the same property, when
   *         clearReferenceAnimProperties() is called or when the sequence is destroyed. The caller
   *         must hold lock() for as long as it uses the pointer and during the lookup, as readers
   *         do for a whole read.
   */
  static AnimateableProperty *getReferenceAnimProperty(const ReferenceProperties &properties,
                                                       int entry,
                                                       AnimateablePropertyType type);

  /**
   * Retrieves an animated property of a reference to the scene like getReferenceAnimProperty(),
   * and adds it if the reference doesn't have it yet.
   * \param reference The IDs of the entries from the scene that a device plays down to the entry
   *        that plays this scene.
   * \param entry The ID of the entry of the property, or -1 for a property of the scene.
   * \param type Which animated property to retrieve.
   * \param value The value of an added property.
   * \return A pointer to the animated property, with the same lifetime and locking requirements
   *         as the one of getReferenceAnimProperty().
   */
  AnimateableProperty *addReferenceAnimProperty(const std::vector<int> &reference,
                                                int entry,
                                                AnimateablePropertyType type,
                                                float value);

  /**
   * Replaces an animated property of a reference to the scene, see getReferenceAnimProperty().
   * Readers read either the replaced or the new property during a read. The replaced property is
   * destroyed, pointers to it become invalid.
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
   * Removes the animated properties of all references to the scene, which read the properties of
   * the scene and its entries again.
   */
  void clearReferenceAnimProperties();
};

}  // namespace blender::bke::sound

#endif
