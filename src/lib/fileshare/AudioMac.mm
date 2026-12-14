/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/Audio.h"

#include "base/Log.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>

#import <AVFoundation/AVFoundation.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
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
      stopEngine();
    }
    LOG_INFO("microphone: captured %lld frames, peak %d", static_cast<long long>(m_stats->frames.load()),
             m_stats->peak.load());
  }

  //! Starts on the current input device. With voice processing (noise and
  //! echo reduction) first; if that does not start (some devices refuse it,
  //! Core Audio error -10875) or yields only silence, again without it.
  bool startEngine(bool voiceProcessing, QString &error)
  {
    // a Mac where voice processing failed or gave only silence before starts
    // without it right away (no seconds lost at every start)
    if (voiceProcessing && plainPreferred()) {
      LOG_INFO("microphone: this Mac works without voice processing, starting so");
      voiceProcessing = false;
    }
    if (voiceProcessing) {
      if (tryStart(true, true, error))
        return true;
      LOG_WARN("microphone: could not start with voice processing: %s", qPrintable(error));
      setPlainPreferred();
      @autoreleasepool {
        stopEngine();
      }
    }
    for (int attempt = 1; attempt <= 3; ++attempt) {
      if (tryStart(false, false, error))
        return true;
      LOG_WARN("microphone: could not start (attempt %d): %s", attempt, qPrintable(error));
      @autoreleasepool {
        stopEngine();
      }
      [NSThread sleepForTimeInterval:0.3]; // the device may still be held by the previous engine
    }
    return false;
  }

  //! Whether voice processing failed on this Mac before (kept in the cache folder).
  static QString plainMarker()
  {
    return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/MKF/mic-plain");
  }

  static bool plainPreferred()
  {
    return QFileInfo::exists(plainMarker());
  }

  static void setPlainPreferred()
  {
    QDir().mkpath(QFileInfo(plainMarker()).absolutePath());
    QFile file(plainMarker());
    if (file.open(QIODevice::WriteOnly))
      file.write("voice processing did not work here\n");
  }

  bool tryStart(bool voiceProcessing, bool rendering, QString &error)
  {
    @autoreleasepool {
      m_voiceProcessing = voiceProcessing;
      m_engine = [[AVAudioEngine alloc] init];
      AVAudioInputNode *input = m_engine.inputNode;

      NSError *nsError = nil;
      if (voiceProcessing) {
        if (![input setVoiceProcessingEnabled:YES error:&nsError]) {
          LOG_WARN("microphone: voice processing unavailable: %s", nsError.localizedDescription.UTF8String);
          m_voiceProcessing = false;
        } else if (@available(macOS 14.0, *)) {
          // do not lower the volume of other apps while the microphone is lent
          AVAudioVoiceProcessingOtherAudioDuckingConfiguration ducking;
          ducking.enableAdvancedDucking = NO;
          ducking.duckingLevel = AVAudioVoiceProcessingOtherAudioDuckingLevelMin;
          input.voiceProcessingOtherAudioDuckingConfiguration = ducking;
        }
      }

      AVAudioFormat *inputFormat = [input outputFormatForBus:0];
      if (inputFormat.sampleRate <= 0 || inputFormat.channelCount == 0) {
        error = QStringLiteral("nenhum microfone disponível no Mac");
        return false;
      }
      LOG_INFO("microphone: capturing %u channel(s) at %.0f Hz%s", static_cast<unsigned>(inputFormat.channelCount),
               inputFormat.sampleRate, m_voiceProcessing ? " with voice processing" : "");

      if (rendering) {
        // keep the engine rendering: voice processing only delivers audio
        // while its output side runs. The microphone goes to the mixer at
        // volume 0 (the engine picks the format between them).
        AVAudioMixerNode *mixer = m_engine.mainMixerNode;
        [m_engine connect:input to:mixer format:nil];
        mixer.outputVolume = 0;
      }

      AVAudioFormat *targetFormat = [[AVAudioFormat alloc] initWithCommonFormat:AVAudioPCMFormatInt16
                                                                    sampleRate:kSampleRate
                                                                      channels:kChannels
                                                                   interleaved:YES];
      AVAudioConverter *converter = [[AVAudioConverter alloc] initFromFormat:inputFormat toFormat:targetFormat];
      if (converter == nil) {
        error = QStringLiteral("formato do microfone não suportado");
        return false;
      }
      converter.downmix = YES; // all channels into mono, not just the first one

      Callback callback = m_callback;
      std::shared_ptr<Stats> stats = m_stats;
      [input installTapOnBus:0
                  bufferSize:static_cast<AVAudioFrameCount>(inputFormat.sampleRate / 100) // ~10 ms
                      format:inputFormat
                       block:^(AVAudioPCMBuffer *buffer, AVAudioTime *) {
                         const double ratio = kSampleRate / inputFormat.sampleRate;
                         const AVAudioFrameCount capacity =
                             static_cast<AVAudioFrameCount>(buffer.frameLength * ratio) + 64;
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
                         const AVAudioFrameCount frames = converted.frameLength;
                         if (frames == 0)
                           return;
                         const int16_t *samples = converted.int16ChannelData[0];
                         int peak = 0;
                         for (AVAudioFrameCount i = 0; i < frames; ++i)
                           peak = std::max(peak, std::abs(static_cast<int>(samples[i])));
                         stats->frames += frames;
                         if (peak > stats->peak)
                           stats->peak = peak;
                         callback(samples, frames);
                       }];

      [m_engine prepare];
      if (![m_engine startAndReturnError:&nsError]) {
        error = QString::fromNSString(nsError.localizedDescription);
        return false;
      }
      watchDeviceChanges();
      checkForSilence();
      return true;
    }
  }

  void stopEngine()
  {
    if (m_observer != nil) {
      [[NSNotificationCenter defaultCenter] removeObserver:m_observer];
      m_observer = nil;
    }
    if (m_engine == nil)
      return;
    [m_engine.inputNode removeTapOnBus:0];
    [m_engine stop];
    m_engine = nil;
  }

private:
  struct Stats
  {
    std::atomic<long long> frames{0};
    std::atomic<int> peak{0};
  };

  //! The input device changed (e.g. a headset was plugged in): start again on it.
  void watchDeviceChanges()
  {
    std::shared_ptr<bool> alive = m_alive;
    m_observer = [[NSNotificationCenter defaultCenter]
        addObserverForName:AVAudioEngineConfigurationChangeNotification
                    object:m_engine
                     queue:nil
                usingBlock:^(NSNotification *) {
                  dispatch_async(dispatch_get_main_queue(), ^{
                    if (!*alive)
                      return;
                    LOG_INFO("microphone: input device changed, restarting");
                    restart(m_voiceProcessing);
                  });
                }];
  }

  //! 1.5 s after a start: voice processing that delivers only silence, or a
  //! capture that delivers nothing, starts again without voice processing
  //! (up to 3 times, then it gives up until the next request).
  void checkForSilence()
  {
    std::shared_ptr<bool> alive = m_alive;
    const long long framesBefore = m_stats->frames;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 1500 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
      if (!*alive)
        return;
      const long long frames = m_stats->frames - framesBefore;
      if (m_voiceProcessing && m_stats->peak == 0) {
        LOG_WARN("microphone: only silence with voice processing (%lld frames), capturing without it", frames);
        setPlainPreferred();
      } else if (frames == 0) {
        LOG_WARN("microphone: no audio from the microphone, starting it again");
      } else {
        LOG_INFO("microphone: audio flowing (%lld frames in 1.5 s)", frames);
        m_restarts = 0;
        return;
      }
      if (++m_restarts > 3) {
        LOG_WARN("microphone: giving up until the next request");
        return;
      }
      restart(false);
    });
  }

  void restart(bool voiceProcessing)
  {
    stopEngine();
    QString error;
    if (!startEngine(voiceProcessing, error))
      LOG_WARN("microphone: could not restart: %s", qPrintable(error));
  }

  Callback m_callback;
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  std::shared_ptr<Stats> m_stats = std::make_shared<Stats>();
  bool m_voiceProcessing = true;
  int m_restarts = 0;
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
  if (!capture->startEngine(true, error))
    return nullptr;
  return capture;
}

} // namespace deskflow::fileshare::audio
