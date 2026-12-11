/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/Audio.h"

#include "base/Log.h"

#import <AVFoundation/AVFoundation.h>

#include <memory>
#include <vector>

// this file is compiled with ARC (see CMakeLists.txt)

namespace deskflow::fileshare::audio {

bool cableInstalled()
{
  return false;
}

bool micInUse()
{
  return false;
}

bool makeCableDefaultMic()
{
  return false;
}

std::unique_ptr<Player> Player::open(QString &error)
{
  error = QStringLiteral("receber o microfone só é suportado no Windows");
  return nullptr;
}

namespace {

//! Microphone permission: asks the first time (the system shows the prompt
//! for the MKF app) and waits up to a minute for the answer.
bool microphoneAllowed()
{
  const AVAuthorizationStatus status = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
  if (status == AVAuthorizationStatusAuthorized)
    return true;
  if (status != AVAuthorizationStatusNotDetermined)
    return false;
  dispatch_semaphore_t done = dispatch_semaphore_create(0);
  __block BOOL granted = NO;
  [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio
                           completionHandler:^(BOOL allowed) {
                             granted = allowed;
                             dispatch_semaphore_signal(done);
                           }];
  dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC));
  return granted;
}

class EngineCapture : public Capture
{
public:
  explicit EngineCapture(Callback callback) : m_callback(std::move(callback))
  {
  }

  ~EngineCapture() override
  {
    *m_alive = false;
    @autoreleasepool {
      if (m_observer != nil)
        [[NSNotificationCenter defaultCenter] removeObserver:m_observer];
      stopEngine();
    }
  }

  bool startEngine(QString &error)
  {
    @autoreleasepool {
      m_engine = [[AVAudioEngine alloc] init];
      AVAudioInputNode *input = m_engine.inputNode;

      // noise and echo reduction (the same processing FaceTime uses)
      NSError *nsError = nil;
      if (![input setVoiceProcessingEnabled:YES error:&nsError])
        LOG_WARN("microphone: voice processing unavailable: %s", nsError.localizedDescription.UTF8String);
      if (@available(macOS 14.0, *)) {
        // do not lower the volume of other apps while the microphone is lent
        AVAudioVoiceProcessingOtherAudioDuckingConfiguration ducking;
        ducking.enableAdvancedDucking = NO;
        ducking.duckingLevel = AVAudioVoiceProcessingOtherAudioDuckingLevelMin;
        input.voiceProcessingOtherAudioDuckingConfiguration = ducking;
      }

      AVAudioFormat *inputFormat = [input outputFormatForBus:0];
      AVAudioFormat *targetFormat = [[AVAudioFormat alloc] initWithCommonFormat:AVAudioPCMFormatInt16
                                                                    sampleRate:kSampleRate
                                                                      channels:kChannels
                                                                   interleaved:YES];
      AVAudioConverter *converter = [[AVAudioConverter alloc] initFromFormat:inputFormat toFormat:targetFormat];
      if (converter == nil || inputFormat.sampleRate <= 0) {
        error = QStringLiteral("formato do microfone não suportado");
        return false;
      }

      Callback callback = m_callback;
      [input installTapOnBus:0
                  bufferSize:static_cast<AVAudioFrameCount>(inputFormat.sampleRate / 100) // ~10 ms
                      format:inputFormat
                       block:^(AVAudioPCMBuffer *buffer, AVAudioTime *) {
                         const double ratio = kSampleRate / inputFormat.sampleRate;
                         const AVAudioFrameCount capacity =
                             static_cast<AVAudioFrameCount>(buffer.frameLength * ratio) + 32;
                         AVAudioPCMBuffer *converted = [[AVAudioPCMBuffer alloc] initWithPCMFormat:targetFormat
                                                                                     frameCapacity:capacity];
                         __block BOOL consumed = NO;
                         NSError *convertError = nil;
                         [converter convertToBuffer:converted
                                              error:&convertError
                                 withInputFromBlock:^AVAudioBuffer *(AVAudioPacketCount, AVAudioConverterInputStatus *status) {
                                   if (consumed) {
                                     *status = AVAudioConverterInputStatus_NoDataNow;
                                     return nil;
                                   }
                                   consumed = YES;
                                   *status = AVAudioConverterInputStatus_HaveData;
                                   return buffer;
                                 }];
                         if (converted.frameLength > 0)
                           callback(converted.int16ChannelData[0], converted.frameLength);
                       }];

      [m_engine prepare];
      if (![m_engine startAndReturnError:&nsError]) {
        error = QString::fromNSString(nsError.localizedDescription);
        [input removeTapOnBus:0];
        return false;
      }
      return true;
    }
  }

  void stopEngine()
  {
    if (m_engine == nil)
      return;
    [m_engine.inputNode removeTapOnBus:0];
    [m_engine stop];
    m_engine = nil;
  }

  //! The input device changed (e.g. a headset was plugged in): start again on it.
  void watchDeviceChanges()
  {
    m_observer = [[NSNotificationCenter defaultCenter]
        addObserverForName:AVAudioEngineConfigurationChangeNotification
                    object:m_engine
                     queue:nil
                usingBlock:^(NSNotification *) {
                  std::shared_ptr<bool> alive = m_alive;
                  dispatch_async(dispatch_get_main_queue(), ^{
                    if (!*alive)
                      return;
                    QString error;
                    stopEngine();
                    if (!startEngine(error))
                      LOG_WARN("microphone: could not restart: %s", qPrintable(error));
                  });
                }];
  }

private:
  Callback m_callback;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  AVAudioEngine *m_engine = nil;
  id m_observer = nil;
};

} // namespace

std::unique_ptr<Capture> Capture::start(Callback callback, QString &error)
{
  if (!microphoneAllowed()) {
    error = QStringLiteral("o MKF não tem permissão para usar o microfone (Ajustes do Sistema → Privacidade e "
                           "Segurança → Microfone)");
    return nullptr;
  }
  auto capture = std::make_unique<EngineCapture>(std::move(callback));
  if (!capture->startEngine(error))
    return nullptr;
  capture->watchDeviceChanges();
  return capture;
}

} // namespace deskflow::fileshare::audio
