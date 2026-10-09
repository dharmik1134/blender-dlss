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

#include "AVFoundationDevice.h"
#include "devices/DeviceManager.h"
#include "devices/IDeviceFactory.h"
#include "Exception.h"
#include "IReader.h"

AUD_NAMESPACE_BEGIN

OSStatus AVFoundationDevice::AVFoundation_mix(void* data, const AudioTimeStamp* timestamp, uint32_t number_frames, AudioBufferList* buffer_list)
{
    AVFoundationDevice* device = static_cast<AVFoundationDevice*>(data);

    size_t sample_size = AUD_DEVICE_SAMPLE_SIZE(device->m_specs);

    for(int i = 0; i < buffer_list->mNumberBuffers; i++)
    {
        auto& buffer = buffer_list->mBuffers[i];

        size_t readsamples = device->getRingBuffer().getReadSize();

        size_t num_bytes = size_t(buffer.mDataByteSize);

        readsamples = std::min(readsamples, num_bytes) / sample_size;

        device->getRingBuffer().read(static_cast<data_t*>(buffer.mData), readsamples * sample_size);

        if(readsamples * sample_size < num_bytes)
            std::memset(static_cast<data_t*>(buffer.mData) + readsamples * sample_size, 0, num_bytes - readsamples * sample_size);

        device->notifyMixingThread();
    }

    if(device->isSynchronizerPlaying())
        device->m_played_samples += number_frames;

    return noErr;
}

void AVFoundationDevice::preMixingWork(bool playing)
{
    if(!playing)
    {
        if(getRingBuffer().getReadSize() == 0 && m_active)
        {
            m_bridge->pause();
            m_active = false;
        }
    }
}

void AVFoundationDevice::playing(bool playing)
{
    MixingThreadDevice::playing(playing);

    if(m_playback != playing)
    {
        if(playing)
        {
            m_bridge->start();
            m_active = true;
        }
    }

    m_playback = playing;
}

AVFoundationDevice::AVFoundationDevice(DeviceSpecs specs, int buffersize): m_buffersize(uint32_t(buffersize)), m_playback(false), m_played_samples(0)
{
    if(specs.channels == CHANNELS_INVALID)
        specs.channels = CHANNELS_STEREO;

    if(specs.format == FORMAT_INVALID)
        specs.format = FORMAT_FLOAT32;

    if(specs.rate == static_cast<SampleRate>(RATE_INVALID))
        specs.rate = RATE_48000;

    m_specs = specs;

    m_bridge = std::make_unique<AVFoundationBridge>(this);

    m_bridge->initialize(m_specs, buffersize);

    create();

    startMixingThread(buffersize * 2 * AUD_DEVICE_SAMPLE_SIZE(m_specs));
}

AVFoundationDevice::~AVFoundationDevice()
{
    stopMixingThread();

    destroy();

    m_bridge.reset();
}

void AVFoundationDevice::seekSynchronizer(double time)
{
    m_played_samples = int64_t(time * m_specs.rate);

    SoftwareDevice::seekSynchronizer(time);
}

double AVFoundationDevice::getSynchronizerPosition()
{
    return double(m_played_samples) / double(m_specs.rate);
}

void AVFoundationDevice::playSynchronizer()
{
    if(isSynchronizerPlaying())
        return;

    SoftwareDevice::playSynchronizer();
}

void AVFoundationDevice::stopSynchronizer()
{
    if(!isSynchronizerPlaying())
        return;

    SoftwareDevice::stopSynchronizer();
}

class AVFoundationDeviceFactory : public IDeviceFactory
{
private:
    DeviceSpecs m_specs;
    int m_buffersize;

public:
    AVFoundationDeviceFactory()
        : m_buffersize(AUD_DEFAULT_BUFFER_SIZE)
    {
        m_specs.format = FORMAT_FLOAT32;
        m_specs.channels = CHANNELS_STEREO;
        m_specs.rate = RATE_48000;
    }

    std::shared_ptr<IDevice> openDevice() override
    {
        return std::make_shared<AVFoundationDevice>(m_specs, m_buffersize);
    }

    int getPriority() override
    {
        return 1 << 15;
    }

    void setSpecs(DeviceSpecs specs) override
    {
        m_specs = specs;
    }

    void setBufferSize(int buffersize) override
    {
        m_buffersize = buffersize;
    }

    void setName(const std::string& /*name*/) override
    {
    }
};

void AVFoundationDevice::registerPlugin()
{
    DeviceManager::registerDevice("AVFoundation", std::make_shared<AVFoundationDeviceFactory>());
}

#ifdef AVFOUNDATION_PLUGIN

extern "C" AUD_PLUGIN_API void registerPlugin()
{
    AVFoundationDevice::registerPlugin();
}

extern "C" AUD_PLUGIN_API const char* getName()
{
    return "AVFoundation";
}

#endif

AUD_NAMESPACE_END
