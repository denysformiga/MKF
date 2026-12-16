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
#import <CoreAudio/CoreAudio.h>
#import <CoreMedia/CoreMedia.h>

#include <algorithm>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

// this file is compiled with ARC (see CMakeLists.txt)

//! Receives the audio of an AVCaptureSession as 48 kHz mono 16-bit samples.
@interface MkfMicrophoneDelegate : NSObject <AVCaptureAudioDataOutputSampleBufferDelegate> {
@public
  std::function<void(const int16_t *samples, std::size_t count)> deliver;
}
@end

@implementation MkfMicrophoneDelegate
- (void)captureOutput:(AVCaptureOutput *)output
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
           fromConnection:(AVCaptureConnection *)connection
{
  CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sampleBuffer);
  if (block == nullptr || !deliver)
    return;
  const std::size_t count = CMBlockBufferGetDataLength(block) / sizeof(int16_t);
  if (count == 0)
    return;
  std::vector<int16_t> samples(count);
  if (CMBlockBufferCopyDataBytes(block, 0, count * sizeof(int16_t), samples.data()) == kCMBlockBufferNoErr)
    deliver(samples.data(), count);
}
@end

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

//! An input device, as Core Audio describes it.
struct InputDevice
{
  AudioObjectID id = kAudioObjectUnknown;
  QString uid;
  QString name;
  UInt32 transport = 0;
  bool muted = false; //!< muted, or its input volume is 0

  bool isBluetooth() const
  {
    return transport == kAudioDeviceTransportTypeBluetooth || transport == kAudioDeviceTransportTypeBluetoothLE;
  }
};

template <typename T>
bool readProperty(
    AudioObjectID object, AudioObjectPropertySelector selector, AudioObjectPropertyScope scope,
    AudioObjectPropertyElement element, T &value
)
{
  const AudioObjectPropertyAddress address = {selector, scope, element};
  UInt32 size = sizeof(T);
  return AudioObjectHasProperty(object, &address) &&
         AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value) == noErr;
}

QString readString(AudioObjectID object, AudioObjectPropertySelector selector)
{
  CFStringRef text = nullptr;
  if (!readProperty(object, selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain, text) ||
      text == nullptr)
    return QString();
  const QString result = QString::fromCFString(text);
  CFRelease(text);
  return result;
}

InputDevice describeDevice(AudioObjectID id)
{
  InputDevice device;
  device.id = id;
  device.uid = readString(id, kAudioDevicePropertyDeviceUID);
  device.name = readString(id, kAudioObjectPropertyName);
  readProperty(
      id, kAudioDevicePropertyTransportType, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain,
      device.transport
  );
  UInt32 mute = 0;
  if (readProperty(id, kAudioDevicePropertyMute, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain, mute))
    device.muted = mute != 0;
  Float32 volume = 1;
  if (readProperty(
          id, kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain, volume
      ) &&
      volume <= 0)
    device.muted = true;
  return device;
}

InputDevice defaultInput()
{
  AudioObjectID id = kAudioObjectUnknown;
  readProperty(
      kAudioObjectSystemObject, kAudioHardwarePropertyDefaultInputDevice, kAudioObjectPropertyScopeGlobal,
      kAudioObjectPropertyElementMain, id
  );
  return id == kAudioObjectUnknown ? InputDevice() : describeDevice(id);
}

//! The microphone of the MacBook itself (id kAudioObjectUnknown if there is none).
InputDevice builtInInput()
{
  const AudioObjectPropertyAddress address = {
      kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
  };
  UInt32 size = 0;
  if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, nullptr, &size) != noErr)
    return InputDevice();
  std::vector<AudioObjectID> ids(size / sizeof(AudioObjectID));
  if (ids.empty() || AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, ids.data()) != noErr)
    return InputDevice();
  ids.resize(size / sizeof(AudioObjectID));
  for (const AudioObjectID id : ids) {
    const AudioObjectPropertyAddress streams = {
        kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain
    };
    UInt32 streamsSize = 0;
    if (AudioObjectGetPropertyDataSize(id, &streams, 0, nullptr, &streamsSize) != noErr || streamsSize == 0)
      continue; // no input
    const InputDevice device = describeDevice(id);
    if (device.transport == kAudioDeviceTransportTypeBuiltIn)
      return device;
  }
  return InputDevice();
}

//! Where the captured audio goes. Shared with the audio threads; once it is
//! closed no audio is delivered anymore, even if a buffer is still on its way.
class Output
{
public:
  explicit Output(Capture::Callback callback) : m_callback(std::move(callback))
  {
  }

  void deliver(const int16_t *samples, std::size_t count)
  {
    int peak = 0;
    for (std::size_t i = 0; i < count; ++i)
      peak = std::max(peak, std::abs(static_cast<int>(samples[i])));
    std::scoped_lock lock(m_mutex);
    m_frames += static_cast<long long>(count);
    m_peak = std::max(m_peak, peak);
    if (m_callback)
      m_callback(samples, count);
  }

  void close()
  {
    std::scoped_lock lock(m_mutex);
    m_callback = nullptr;
  }

  //! What arrived since the last call.
  void take(long long &frames, int &peak)
  {
    std::scoped_lock lock(m_mutex);
    frames = std::exchange(m_frames, 0);
    peak = std::exchange(m_peak, 0);
  }

private:
  std::mutex m_mutex;
  Capture::Callback m_callback;
  long long m_frames = 0;
  int m_peak = 0;
};

//! Captures the microphone and checks that real audio arrives. A microphone
//! always has some noise, so samples that are all exactly 0 mean that this way
//! of capturing does not work right now: the next one is tried.
//!
//! Everything runs on one serial queue, so starting, restarting and stopping
//! never overlap (and never block the main thread, which moves the mouse).
class MicCapture : public Capture
{
public:
  MicCapture(Callback callback, Report report)
      : m_output(std::make_shared<Output>(std::move(callback))),
        m_report(std::move(report)),
        m_queue(dispatch_queue_create("mkf.microphone", DISPATCH_QUEUE_SERIAL))
  {
  }

  ~MicCapture() override
  {
    m_output->close();
    dispatch_sync(m_queue, ^{
      *m_alive = false;
      stopAll();
    });
  }

  bool begin(QString &error)
  {
    __block bool started = false;
    QString *errorOut = &error;
    dispatch_sync(m_queue, ^{
      // a Mac where voice processing failed or gave only silence before
      // starts without it right away (no seconds lost at every start)
      started = startFrom(plainPreferred() ? Method::Engine : Method::EngineVoice, *errorOut);
    });
    return started;
  }

private:
  //! The ways to capture, in the order they are tried.
  enum class Method
  {
    EngineVoice,    //!< AVAudioEngine with noise and echo reduction
    Engine,         //!< AVAudioEngine
    Session,        //!< AVCaptureSession on the current input device
    SessionBuiltIn, //!< AVCaptureSession on the MacBook's own microphone
    None
  };

  static const char *methodName(Method method)
  {
    switch (method) {
    case Method::EngineVoice:
      return "engine with voice processing";
    case Method::Engine:
      return "engine";
    case Method::Session:
      return "capture session";
    case Method::SessionBuiltIn:
      return "capture session on the built-in microphone";
    default:
      return "none";
    }
  }

  static Method nextMethod(Method method)
  {
    return method == Method::None ? method : static_cast<Method>(static_cast<int>(method) + 1);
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

  //! Starts with \p method or, if it does not start, with the ones after it.
  bool startFrom(Method method, QString &error)
  {
    for (; method != Method::None; method = nextMethod(method)) {
      const int attempts = method == Method::Engine ? 2 : 1;
      for (int attempt = 0; attempt < attempts; ++attempt) {
        stopAll();
        if (attempt > 0)
          [NSThread sleepForTimeInterval:0.3]; // the device may still be held by the previous engine
        if (startMethod(method, error)) {
          m_method = method;
          scheduleCheck();
          return true;
        }
        m_report(
            QStringLiteral("could not start (%1): %2").arg(QString::fromLatin1(methodName(method)), error), QString()
        );
      }
      if (method == Method::EngineVoice)
        setPlainPreferred();
    }
    stopAll();
    return false;
  }

  bool startMethod(Method method, QString &error)
  {
    const InputDevice current = defaultInput();
    m_device = current;
    if (method == Method::SessionBuiltIn) {
      m_device = builtInInput();
      if (m_device.id == current.id) {
        error = QStringLiteral("o microfone interno já é o microfone em uso");
        return false;
      }
    }
    if (m_device.id == kAudioObjectUnknown) {
      error = QStringLiteral("nenhum microfone disponível no Mac");
      return false;
    }

    long long frames = 0;
    int peak = 0;
    m_output->take(frames, peak); // count only what this start delivers
    @autoreleasepool {
      // AVFoundation reports some problems (e.g. a format that just changed) as exceptions
      @try {
        if (method == Method::EngineVoice || method == Method::Engine)
          return startEngine(method == Method::EngineVoice, error);
        return startSession(error);
      } @catch (NSException *exception) {
        error = QString::fromNSString(exception.reason ?: exception.name);
        return false;
      }
    }
  }

  bool startEngine(bool voiceProcessing, QString &error)
  {
    m_engine = [[AVAudioEngine alloc] init];
    AVAudioInputNode *input = m_engine.inputNode;

    NSError *nsError = nil;
    if (voiceProcessing) {
      if (![input setVoiceProcessingEnabled:YES error:&nsError]) {
        error = QString::fromNSString(nsError.localizedDescription);
        return false;
      }
      if (@available(macOS 14.0, *)) {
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

    if (voiceProcessing) {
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

    std::shared_ptr<Output> output = m_output;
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
                       if (converted.frameLength > 0)
                         output->deliver(converted.int16ChannelData[0], converted.frameLength);
                     }];
    m_tapped = true;

    [m_engine prepare];
    if (![m_engine startAndReturnError:&nsError]) {
      error = QString::fromNSString(nsError.localizedDescription);
      return false;
    }
    watchDeviceChanges();
    return true;
  }

  bool startSession(QString &error)
  {
    AVCaptureDevice *device = [AVCaptureDevice deviceWithUniqueID:m_device.uid.toNSString()];
    if (device == nil) {
      error = QStringLiteral("microfone não encontrado");
      return false;
    }
    NSError *nsError = nil;
    AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:device error:&nsError];
    if (input == nil) {
      error = QString::fromNSString(nsError.localizedDescription);
      return false;
    }

    m_session = [[AVCaptureSession alloc] init];
    AVCaptureAudioDataOutput *audio = [[AVCaptureAudioDataOutput alloc] init];
    audio.audioSettings = @{
      AVFormatIDKey : @(kAudioFormatLinearPCM),
      AVSampleRateKey : @(kSampleRate),
      AVNumberOfChannelsKey : @(kChannels),
      AVLinearPCMBitDepthKey : @16,
      AVLinearPCMIsFloatKey : @NO,
      AVLinearPCMIsBigEndianKey : @NO,
      AVLinearPCMIsNonInterleaved : @NO
    };
    m_delegate = [[MkfMicrophoneDelegate alloc] init];
    std::shared_ptr<Output> output = m_output;
    m_delegate->deliver = [output](const int16_t *samples, std::size_t count) { output->deliver(samples, count); };
    [audio setSampleBufferDelegate:m_delegate queue:dispatch_queue_create("mkf.microphone.audio", DISPATCH_QUEUE_SERIAL)];

    if (![m_session canAddInput:input] || ![m_session canAddOutput:audio]) {
      error = QStringLiteral("o microfone não aceita este modo de captura");
      return false;
    }
    [m_session addInput:input];
    [m_session addOutput:audio];
    [m_session startRunning];
    if (!m_session.running) {
      error = QStringLiteral("a captura não começou");
      return false;
    }
    return true;
  }

  void stopAll()
  {
    ++m_generation; // checks and device changes of the previous start no longer count
    @autoreleasepool {
      if (m_observer != nil) {
        [[NSNotificationCenter defaultCenter] removeObserver:m_observer];
        m_observer = nil;
      }
      if (m_engine != nil) {
        if (m_tapped)
          [m_engine.inputNode removeTapOnBus:0];
        [m_engine stop];
        m_engine = nil;
      }
      m_tapped = false;
      if (m_session != nil) {
        [m_session stopRunning];
        m_session = nil;
      }
      m_delegate = nil;
    }
  }

  //! The input device changed (e.g. a headset was plugged in): start again on it.
  void watchDeviceChanges()
  {
    std::shared_ptr<bool> alive = m_alive;
    dispatch_queue_t queue = m_queue;
    const int generation = m_generation;
    m_observer = [[NSNotificationCenter defaultCenter]
        addObserverForName:AVAudioEngineConfigurationChangeNotification
                    object:m_engine
                     queue:nil
                usingBlock:^(NSNotification *) {
                  dispatch_async(queue, ^{
                    if (!*alive || generation != m_generation)
                      return;
                    m_report(QStringLiteral("the input device changed, starting again"), QString());
                    restart(m_method);
                  });
                }];
  }

  //! Shortly after a start: is there real audio?
  void scheduleCheck()
  {
    std::shared_ptr<bool> alive = m_alive;
    const int generation = m_generation;
    // Bluetooth headsets send silence while they switch to their microphone
    const int64_t wait = m_device.isBluetooth() ? 3000 : 1200;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, wait * static_cast<int64_t>(NSEC_PER_MSEC)), m_queue, ^{
      if (*alive && generation == m_generation)
        checkAudio();
    });
  }

  void checkAudio()
  {
    long long frames = 0;
    int peak = 0;
    m_output->take(frames, peak);
    m_device = describeDevice(m_device.id); // it may have been muted meanwhile
    const QString what = QStringLiteral("%1, \"%2\", %3 frames, peak %4")
                             .arg(QString::fromLatin1(methodName(m_method)), m_device.name)
                             .arg(frames)
                             .arg(peak);
    if (peak > 0) {
      m_report(QStringLiteral("audio flowing (%1)").arg(what), QString());
      return;
    }
    if (m_device.muted) {
      // on purpose, probably: keep capturing, it works once it is unmuted
      m_report(
          QStringLiteral("the microphone is muted (%1)").arg(what),
          QStringLiteral("O microfone \"%1\" está no mudo ou com o volume de entrada em zero. Ajuste no Mac em "
                         "Ajustes do Sistema → Som → Entrada.")
              .arg(m_device.name)
      );
      return;
    }

    m_report(QStringLiteral("only silence (%1), trying another way").arg(what), QString());
    if (m_method == Method::EngineVoice)
      setPlainPreferred();
    const QString name = m_device.name;
    if (!restart(nextMethod(m_method))) {
      // nothing else to try: keep the simplest one running, in case the microphone comes back
      m_report(
          QStringLiteral("every way to capture gave only silence"),
          QStringLiteral("O microfone \"%1\" só está entregando silêncio. No Mac, confira em Ajustes do Sistema → "
                         "Som → Entrada se o nível se mexe quando você fala. Com a tampa fechada, o microfone do "
                         "MacBook fica desligado.")
              .arg(name)
      );
      QString error;
      stopAll();
      if (startMethod(Method::Engine, error))
        m_method = Method::Engine;
    }
  }

  bool restart(Method method)
  {
    QString error;
    return startFrom(method, error);
  }

  std::shared_ptr<Output> m_output;
  Report m_report;
  dispatch_queue_t m_queue;

  // only used on m_queue
  std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
  Method m_method = Method::None;
  InputDevice m_device;
  int m_generation = 0;
  bool m_tapped = false;
  AVAudioEngine *m_engine = nil;
  AVCaptureSession *m_session = nil;
  MkfMicrophoneDelegate *m_delegate = nil;
  id m_observer = nil;
};

} // namespace

std::unique_ptr<Capture> Capture::start(Callback callback, Report report, QString &error)
{
  if (!microphoneAllowed()) {
    error = QStringLiteral("o MKF não tem permissão para usar o microfone (Ajustes do Sistema → Privacidade e "
                           "Segurança → Microfone)");
    return nullptr;
  }
  auto capture = std::make_unique<MicCapture>(std::move(callback), std::move(report));
  if (!capture->begin(error))
    return nullptr;
  return capture;
}

} // namespace deskflow::fileshare::audio
