/*******************************************************************************
 * Copyright 2009-2026 Jörg Müller
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 ******************************************************************************/

#pragma once

#ifdef AVFOUNDATION_PLUGIN
  #define AUD_BUILD_PLUGIN
#endif

/**
  * @file AVFoundationDevice.h
  * @ingroup plugin
  * The AVFoundationDevice class.
  */

#include <memory>

#include <AudioToolbox/AudioToolbox.h>

#include "devices/MixingThreadDevice.h"

#ifdef __OBJC__
@class AVAudioEngine;
@class AVAudioSourceNode;
#else
typedef struct objc_object AVAudioEngine;
typedef struct objc_object AVAudioSourceNode;
#endif

AUD_NAMESPACE_BEGIN

class AVFoundationBridge;

/**
 * This device plays back through AVFoundation, the Apple high-level audio API.
 */
class AUD_PLUGIN_API AVFoundationDevice : public MixingThreadDevice
{
private:
  std::unique_ptr<AVFoundationBridge> m_bridge;
	uint32_t m_buffersize;

	/**
	 * Whether there is currently playback.
	 */
	bool m_playback;

	/**
	 * The AVAudioEngine instance driving playback.
	 */
	AVAudioEngine* m_engine;

	/**
	 * The source node whose render block pulls mixed audio from this device.
	 */
	AVAudioSourceNode* m_source_node;

	bool m_active{false};

	/**
	 * Running count of frames rendered while the synchronizer was playing.
	 * Backs the synchronizer position, since CoreAudioClock is unavailable on iOS.
	 */
	int64_t m_played_samples{0};

  friend class AVFoundationBridge;

	/**
	 * Mixes the next bytes into the buffer.
	 * \param data The AVFoundation device.
	 * \param is_silence Set to false when audio data is written.
	 * \param timestamp Unused time stamp.
	 * \param number_frames Number of frames requested.
	 * \param buffer_list The list of buffers to be filled.
	 */
	AUD_LOCAL static OSStatus AVFoundation_mix(void* data, const AudioTimeStamp* timestamp, uint32_t number_frames, AudioBufferList* buffer_list);

	// delete copy constructor and operator=
	AVFoundationDevice(const AVFoundationDevice&) = delete;
	AVFoundationDevice& operator=(const AVFoundationDevice&) = delete;

	AUD_LOCAL void preMixingWork(bool playing) override;
	void playing(bool playing) override;

public:
	/**
	 * Opens the AVFoundation audio device for playback.
	 * \param specs The wanted audio specification.
	 * \param buffersize The size of the internal buffer.
	 * \note The specification really used for opening the device may differ.
	 * \exception Exception Thrown if the audio device cannot be opened.
	 */
	AVFoundationDevice(DeviceSpecs specs, int buffersize = AUD_DEFAULT_BUFFER_SIZE);

	/**
	 * Closes the AVFoundation audio device.
	 */
	virtual ~AVFoundationDevice();

	virtual void seekSynchronizer(double time);
	virtual double getSynchronizerPosition();
	virtual void playSynchronizer();
	virtual void stopSynchronizer();

	/**
	 * Registers this plugin.
	 */
	static void registerPlugin();
};

class AVFoundationBridge {
public:
  AVFoundationBridge(AVFoundationDevice* device);
  ~AVFoundationBridge();

  void initialize(const DeviceSpecs &specs, int bufferSize);

  void start();
  void pause();
  void stop();

  bool isRunning() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_impl;
  AVFoundationBridge* m_bridge;
};

AUD_NAMESPACE_END
