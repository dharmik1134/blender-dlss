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

#  include <cstdint>
#  include <list>
#  include <map>
#  include <memory>
#  include <mutex>
#  include <vector>

namespace aud {
class ISound;
}  // namespace aud

namespace blender::bke::sound {

class SequenceData;
class SequenceEntry;
struct EntryState;
struct TimelineVersion;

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
 * The animated properties of a reference to a scene, by entry ID (-1 for the scene) and type,
 * which readers of the reference read instead of the properties of the scene and its entries.
 * References are the entries of other scenes that play the scene, so that they can have different
 * animation.
 */
using ReferenceProperties =
    std::map<std::pair<int, AnimateablePropertyType>, std::shared_ptr<AnimateableProperty>>;

/**
 * Properties of references that replace the ones that the references got first, by reference: the
 * IDs of the entries from the scene that a device plays down to the entry that plays the scene,
 * see SequenceData::setReferenceAnimProperty(). The map and its sets are never modified once a
 * sequence keeps them.
 */
using ReferenceReplacements =
    std::map<std::vector<int>, std::shared_ptr<const ReferenceProperties>>;

/**
 * An entry of a published version of a sequence, see TimelineVersion.
 */
struct TimelineEntry {
  /// The entry, which identifies the entry across versions and keeps its animated properties.
  std::shared_ptr<SequenceEntry> entry;

  /// The state of the entry when the version was published.
  std::shared_ptr<const EntryState> state;

  /// The index of the version of the sequence that the entry plays in TimelineVersion::sequences,
  /// or -1 if the entry doesn't play a sequence or plays a sequence that plays this one, see
  /// TimelineVersion::cyclic.
  int sequence;

  /// The status, positional status and sound status of the entry when the version was published,
  /// see SequenceEntry. They only increase, so readers notice changes by comparing them.
  int status;
  int pos_status;
  int sound_status;
};

/**
 * The entries and state of a sequence as one evaluation of its scene left them, which readers mix
 * instead of the entries that evaluation changes, see SequenceData::publish(). A version is never
 * modified. It keeps the versions of the sequences that its entries play which were published
 * together with it, so that readers of those sequences mix the same evaluation. The version keeps
 * the FPS, the replaced reference properties and, in the EntryState of each entry, the pitch and
 * time stretch tracks. The other animated properties (volume, panning, location and orientation
 * of the sequence and its entries, and the base properties of references) are frame-indexed
 * tracks that writers fill per frame, readers read them from the sequence and its entries.
 */
struct TimelineVersion {
  /// The entry status of the sequence, the entries of versions with the same status are the same
  /// in the same order, see SequenceData::m_entry_status.
  int entry_status = 0;

  /// Whether an entry plays a sequence that plays this one, whose version the entry doesn't keep,
  /// so that versions don't keep each other. Readers don't mix such entries, and the sequence is
  /// published again with each publication.
  bool cyclic = false;

  /// The state of the sequence apart from its FPS.
  std::shared_ptr<const SequenceState> state;

  /// The FPS of the sequence, which readers convert times to frames of the animated properties
  /// with.
  float fps = 0.0f;

  /// The properties of references that were replaced when the version was published, which
  /// readers read instead of the ones of SequenceData::getReferenceProperties(), or nullptr.
  /// Recorded versions keep the ones of their frame, see SequenceData::setReferenceAnimProperty().
  std::shared_ptr<const ReferenceReplacements> reference_replacements;

  /// The entries, sorted by their ID.
  std::vector<TimelineEntry> entries;

  /// The versions of the sequences that entries play, published with this version.
  std::vector<std::shared_ptr<const TimelineVersion>> sequences;

  /// The indices of the entries that play a sequence, in the order of #sequences.
  std::vector<int> sequence_entries;
};

/**
 * Publishing versions of sequences that play each other, see SequenceData::publish(). Destroying
 * it destroys replaced versions, which must not happen while holding the lock of a sequence.
 */
struct TimelinePublication {
  /// The version of each sequence published or kept by this publication, nullptr while the
  /// sequences it plays are published.
  std::map<const SequenceData *, std::shared_ptr<const TimelineVersion>> versions;

  /// Versions that were replaced, destroyed with the publication.
  std::vector<std::shared_ptr<const TimelineVersion>> replaced;
};

/**
 * This class represents sequenced entries to play a sound scene.
 */
class SequenceData : public aud::ILockable {
  friend class SequenceReader;

 private:
  /// The specification of readers that don't have their own, like the readers of references.
  const aud::Specs m_specs;

  /// The entry status. Changes every time an entry is removed or added.
  int m_entry_status;

  /// The next unused ID for the entries.
  int m_id;

  /// Whether entries were added or removed, or the state of the sequence or of one of its entries
  /// was replaced since the last publication, see publish().
  bool m_modified;

  /// The latest published version, never nullptr. Readers that read published versions read it
  /// while holding the lock without keeping it, so only publish() and the destructor release
  /// versions.
  std::shared_ptr<const TimelineVersion> m_published;

  /// The sequenced entries.
  std::list<std::shared_ptr<SequenceEntry>> m_entries;

  /// Removed entries that readers may still play, see releaseRemovedEntries().
  std::vector<std::shared_ptr<SequenceEntry>> m_removed_entries;

  /// Sequences that entries played before their sound was replaced, which readers of the entries
  /// may still read, see setEntryState().
  std::vector<std::shared_ptr<aud::ISound>> m_replaced_sequences;

  /// The state of the sequence apart from its FPS, replaced as a whole and never modified.
  std::shared_ptr<const SequenceState> m_state;

  /// The FPS of the scene, which readers read from published versions.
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

  /// The replaced properties of references, replaced as a whole, see
  /// TimelineVersion::reference_replacements.
  std::shared_ptr<const ReferenceReplacements> m_reference_replacements;

  /**
   * Retrieves the animated properties of a reference and adds them if they don't exist yet, see
   * getReferenceProperties().
   */
  std::shared_ptr<ReferenceProperties> &ensureReferenceProperties(
      const std::vector<int> &reference);

  /// The mutex for locking.
  mutable std::recursive_mutex m_mutex;

  /**
   * Retrieves the data of the sequence that an entry state plays.
   * \param state The state.
   * \return The data, or nullptr if the state plays another sound.
   */
  static SequenceData *playedSequence(const EntryState &state);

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
   * Sets the scene's FPS. Readers use it once it is published.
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
   * Publishes the current entries and state as a new version, which readers of published
   * versions read from then on, see TimelineVersion. Sequences played by the entries are
   * published first, the new version keeps their versions. Without changes since the last
   * published version, neither in this sequence nor in the sequences it plays, that version is
   * kept. Call it from the thread that changes the entries, after a consistent set of changes.
   * \param publication The publication, which publishes each sequence once and keeps the
   *        replaced versions. The caller destroys it after this function returns.
   * \return The published version, or nullptr if the publication is publishing the sequences
   *         that this sequence plays, see TimelineVersion::cyclic.
   */
  std::shared_ptr<const TimelineVersion> publish(TimelinePublication &publication);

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
   * Retrieves the replaced properties of a reference to the sequence in a version of it, see
   * setReferenceAnimProperty().
   * \param version The version.
   * \param reference The IDs of the entries from the scene that a device plays down to the entry
   *        that plays this scene.
   * \return The properties, valid while the version is, or nullptr if the reference doesn't have
   *         any.
   */
  static const ReferenceProperties *findReferenceReplacements(const TimelineVersion &version,
                                                              const std::vector<int> &reference);

  /**
   * Retrieves an animated property of a reference to the scene. Readers use the volume of the
   * scene and the volume and panning of its entries.
   * \param replacements The replaced properties of the reference in the version that is read, see
   *        findReferenceReplacements(), or nullptr.
   * \param properties The properties of the reference, see getReferenceProperties(), or nullptr.
   * \param entry The ID of the entry of the property, or -1 for a property of the scene.
   * \param type Which animated property to retrieve.
   * \return A pointer to the animated property, or nullptr if the reference doesn't have it. The
   *         properties of getReferenceProperties() change while the sequence is not locked, the
   *         caller must hold lock() for as long as it uses the pointer and during the lookup, as
   *         readers do for a whole read.
   */
  static AnimateableProperty *getReferenceAnimProperty(const ReferenceProperties *replacements,
                                                       const ReferenceProperties *properties,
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
   * \return A pointer to the animated property, the one that replaced it if it was replaced. Valid
   *         until it is replaced or the properties of references are cleared.
   */
  AnimateableProperty *addReferenceAnimProperty(const std::vector<int> &reference,
                                                int entry,
                                                AnimateablePropertyType type,
                                                float value);

  /**
   * Replaces an animated property of a reference to the scene, see getReferenceAnimProperty().
   * Readers read the new property from the next published version on, versions published before
   * keep reading the replaced one, so that their frames keep the values they were evaluated with.
   * \param reference The IDs of the entries from the scene that a device plays down to the entry
   *        that plays this scene.
   * \param entry The ID of the entry of the property, or -1 for a property of the scene.
   * \param type Which animated property to replace.
   * \param property The new property.
   */
  void setReferenceAnimProperty(const std::vector<int> &reference,
                                int entry,
                                AnimateablePropertyType type,
                                std::shared_ptr<AnimateableProperty> property);

  /**
   * Removes the animated properties of all references to the scene, which read the properties of
   * the scene and its entries again. Replaced properties are removed from the next published
   * version on.
   */
  void clearReferenceAnimProperties();
};

}  // namespace blender::bke::sound

#endif
