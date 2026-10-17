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

#include "Exception.h"
#include "Audaspace.h"
#import <AVFoundation/AVFoundation.h>

AUD_NAMESPACE_BEGIN

struct AVFoundationBridge::Impl {
  AVFoundationDevice *device = nullptr;
  AVAudioEngine *engine = nil;
  AVAudioSourceNode *sourceNode = nil;
};

AVFoundationBridge::AVFoundationBridge(AVFoundationDevice *device)
     : m_impl(new Impl())
{
   m_impl->device = device;
}

AVFoundationBridge::~AVFoundationBridge()
{
  if (m_impl->engine)
  {
    [m_impl->engine stop];

    if (m_impl->sourceNode)
       [m_impl->engine detachNode:m_impl->sourceNode];
  }

  [m_impl->sourceNode release];
  [m_impl->engine release];

  [[AVAudioSession sharedInstance] setActive:NO error:nil];
}

void AVFoundationBridge::initialize(const DeviceSpecs &specs, int bufferSize)
{
  NSError *error = nil;

  AVAudioSession *session = [AVAudioSession sharedInstance];

  [session setCategory:AVAudioSessionCategoryPlayback
                  mode:AVAudioSessionModeDefault
               options:0
                 error:&error];

  if (error)
    AUD_THROW(DeviceException, "The audio session category couldn't be set with AVFoundation.");

  [session setActive:YES error:&error];

  if (error)
    AUD_THROW(DeviceException,"The audio device couldn't be activated with AVFoundation.");

  [session setPreferredIOBufferDuration:
    double(bufferSize) / double(specs.rate)
                                  error:&error];

  AudioStreamBasicDescription desc = {};
  desc.mSampleRate = specs.rate;
  desc.mFormatID = kAudioFormatLinearPCM;
  desc.mChannelsPerFrame = specs.channels;
  desc.mFramesPerPacket = 1;

  switch (specs.format)
  {
    case FORMAT_U8:
      desc.mFormatFlags = 0;
      desc.mBitsPerChannel = 8;
      break;

    case FORMAT_S16:
      desc.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger;
      desc.mBitsPerChannel = 16;
      break;

    case FORMAT_S24:
      desc.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger;
      desc.mBitsPerChannel = 24;
      break;

    case FORMAT_S32:
      desc.mFormatFlags = kLinearPCMFormatFlagIsSignedInteger;
      desc.mBitsPerChannel = 32;
      break;

    case FORMAT_FLOAT64:
      desc.mFormatFlags = kLinearPCMFormatFlagIsFloat;
      desc.mBitsPerChannel = 64;
      break;

    default:
      desc.mFormatFlags = kLinearPCMFormatFlagIsFloat;
      desc.mBitsPerChannel = 32;
      break;
  }
 
    desc.mFormatFlags |=
        (AudioFormatFlags)kAudioFormatFlagsNativeEndian |
        (AudioFormatFlags)kLinearPCMFormatFlagIsPacked;
 
   desc.mBytesPerFrame =
       desc.mBytesPerPacket = AUD_DEVICE_SAMPLE_SIZE(specs);
 
   AVAudioFormat *format =
       [[AVAudioFormat alloc] initWithStreamDescription:&desc];
 
   if (!format)
     AUD_THROW(DeviceException, "Couldn't create AVAudioFormat.");
 
   m_impl->engine = [[AVAudioEngine alloc] init];
 
   AVFoundationDevice *device = m_impl->device;
 
   m_impl->sourceNode =
       [[AVAudioSourceNode alloc] initWithFormat:format
                                     renderBlock:^OSStatus(bool *isSilence,
                                                           const AudioTimeStamp *timestamp,
                                                           AVAudioFrameCount frameCount,
                                                           AudioBufferList *bufferList)
   {
      return AVFoundationDevice::AVFoundation_mix(device, timestamp, frameCount, bufferList);
   }];
 
   [m_impl->engine attachNode:m_impl->sourceNode];
 
   [m_impl->engine connect:m_impl->sourceNode
                        to:m_impl->engine.outputNode
                    format:format];

   [format release];

  if (![m_impl->engine startAndReturnError:&error])
    AUD_THROW(DeviceException, "The audio device couldn't be opened with AVFoundation.");

  [m_impl->engine pause];
}

void AVFoundationBridge::start()
{
  NSError *error = nil;

  if (!m_impl->engine.isRunning)
    [m_impl->engine startAndReturnError:&error];
}

void AVFoundationBridge::pause()
{
  [m_impl->engine pause];
}

void AVFoundationBridge::stop()
{
  [m_impl->engine stop];
}

bool AVFoundationBridge::isRunning() const
{
  return m_impl->engine.isRunning;
}

AUD_NAMESPACE_END
