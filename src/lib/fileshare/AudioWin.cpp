/*
 * MKF -- mouse, keyboard and files sharing utility, based on Deskflow
 * SPDX-FileCopyrightText: (C) 2026 MKF
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "fileshare/Audio.h"

#include "base/Log.h"

#include <QByteArray>

#include <algorithm>
#include <cstring>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
// defines PKEY_Device_FriendlyName in this file
#include <initguid.h>
#include <functiondiscoverykeys_devpkey.h>

using Microsoft::WRL::ComPtr;

namespace deskflow::fileshare::audio {

namespace {

// tests can point MKF at other devices
std::wstring deviceName(const char *variable, const wchar_t *fallback)
{
  const QString value = qEnvironmentVariable(variable);
  return value.isEmpty() ? std::wstring(fallback) : value.toStdWString();
}

void ensureCom()
{
  thread_local const bool initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  (void)initialized;
}

//! The first active endpoint whose name contains \p namePart.
ComPtr<IMMDevice> findDevice(EDataFlow flow, const std::wstring &namePart)
{
  ensureCom();
  ComPtr<IMMDeviceEnumerator> enumerator;
  if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))))
    return nullptr;
  ComPtr<IMMDeviceCollection> devices;
  if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &devices)))
    return nullptr;
  UINT count = 0;
  devices->GetCount(&count);
  for (UINT i = 0; i < count; ++i) {
    ComPtr<IMMDevice> device;
    ComPtr<IPropertyStore> properties;
    if (FAILED(devices->Item(i, &device)) || FAILED(device->OpenPropertyStore(STGM_READ, &properties)))
      continue;
    PROPVARIANT name;
    PropVariantInit(&name);
    const bool match = SUCCEEDED(properties->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR &&
                       std::wcsstr(name.pwszVal, namePart.c_str()) != nullptr;
    PropVariantClear(&name);
    if (match)
      return device;
  }
  return nullptr;
}

ComPtr<IMMDevice> cableOutput()
{
  return findDevice(eCapture, deviceName("MKF_CABLE_OUTPUT", L"CABLE Output"));
}

ComPtr<IMMDevice> cableInput()
{
  return findDevice(eRender, deviceName("MKF_CABLE_INPUT", L"CABLE Input"));
}

// Undocumented but stable interface used by Windows' own sound settings to
// change the default device.
MIDL_INTERFACE("f8679f50-850a-41cf-9c72-430f290290c8")
IPolicyConfig : public IUnknown
{
public:
  virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX **) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX **) = 0;
  virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX *, WAVEFORMATEX *) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, struct DeviceShareMode *) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, struct DeviceShareMode *) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY &, PROPVARIANT *) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY &, PROPVARIANT *) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR deviceId, ERole role) = 0;
  virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};
const CLSID kPolicyConfigClient = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};

class WasapiPlayer : public Player
{
public:
  WasapiPlayer(ComPtr<IAudioClient> client, ComPtr<IAudioRenderClient> render, UINT32 bufferFrames)
      : m_client(std::move(client)),
        m_render(std::move(render)),
        m_bufferFrames(bufferFrames)
  {
  }

  ~WasapiPlayer() override
  {
    m_client->Stop();
  }

  void write(const char *data, std::size_t bytes) override
  {
    m_pending.append(data, static_cast<qsizetype>(bytes));
    const UINT32 frames = static_cast<UINT32>(m_pending.size() / 2);
    if (frames == 0)
      return;

    UINT32 padding = 0;
    if (FAILED(m_client->GetCurrentPadding(&padding)))
      return;
    // keep at most ~80 ms queued: when the network delivers a burst, drop
    // audio instead of letting the delay grow
    const UINT32 maxQueued = std::min<UINT32>(m_bufferFrames, kSampleRate * 80 / 1000);
    const UINT32 room = padding < maxQueued ? maxQueued - padding : 0;
    const UINT32 toWrite = std::min(frames, room);

    BYTE *buffer = nullptr;
    if (toWrite > 0 && SUCCEEDED(m_render->GetBuffer(toWrite, &buffer))) {
      std::memcpy(buffer, m_pending.constData(), toWrite * 2);
      m_render->ReleaseBuffer(toWrite, 0);
    }
    m_pending.remove(0, static_cast<qsizetype>(frames) * 2); // written or dropped
  }

private:
  ComPtr<IAudioClient> m_client;
  ComPtr<IAudioRenderClient> m_render;
  UINT32 m_bufferFrames;
  QByteArray m_pending;
};

} // namespace

bool cableInstalled()
{
  return cableOutput() != nullptr && cableInput() != nullptr;
}

bool micInUse()
{
  auto device = cableOutput();
  if (!device)
    return false;
  ComPtr<IAudioSessionManager2> manager;
  if (FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                              reinterpret_cast<void **>(manager.GetAddressOf()))))
    return false;
  ComPtr<IAudioSessionEnumerator> sessions;
  if (FAILED(manager->GetSessionEnumerator(&sessions)))
    return false;
  int count = 0;
  sessions->GetCount(&count);
  for (int i = 0; i < count; ++i) {
    ComPtr<IAudioSessionControl> session;
    AudioSessionState state = AudioSessionStateInactive;
    if (SUCCEEDED(sessions->GetSession(i, &session)) && SUCCEEDED(session->GetState(&state)) &&
        state == AudioSessionStateActive)
      return true;
  }
  return false;
}

bool makeCableDefaultMic()
{
  if (qEnvironmentVariableIsSet("MKF_CABLE_OUTPUT"))
    return false; // tests on other devices never change the default microphone
  auto device = cableOutput();
  if (!device)
    return false;
  LPWSTR id = nullptr;
  if (FAILED(device->GetId(&id)))
    return false;
  ComPtr<IPolicyConfig> policy;
  bool ok = SUCCEEDED(CoCreateInstance(kPolicyConfigClient, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&policy)));
  if (ok) {
    for (ERole role : {eConsole, eMultimedia, eCommunications})
      ok = SUCCEEDED(policy->SetDefaultEndpoint(id, role)) && ok;
  }
  CoTaskMemFree(id);
  return ok;
}

std::unique_ptr<Player> Player::open(QString &error)
{
  auto device = cableInput();
  if (!device) {
    error = QStringLiteral("o VB-Cable não está instalado");
    return nullptr;
  }
  ComPtr<IAudioClient> client;
  if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(client.GetAddressOf())))) {
    error = QStringLiteral("não foi possível abrir o CABLE Input");
    return nullptr;
  }
  WAVEFORMATEX format{};
  format.wFormatTag = WAVE_FORMAT_PCM;
  format.nChannels = kChannels;
  format.nSamplesPerSec = kSampleRate;
  format.wBitsPerSample = 16;
  format.nBlockAlign = static_cast<WORD>(format.nChannels * format.wBitsPerSample / 8);
  format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
  // Windows converts our format to the device's mix format
  const DWORD flags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
  const REFERENCE_TIME duration = 200 * 10000; // 200 ms buffer
  HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, duration, 0, &format, nullptr);
  if (FAILED(hr)) {
    error = QStringLiteral("não foi possível tocar no CABLE Input (0x%1)").arg(static_cast<quint32>(hr), 8, 16, QLatin1Char('0'));
    return nullptr;
  }
  UINT32 bufferFrames = 0;
  client->GetBufferSize(&bufferFrames);
  ComPtr<IAudioRenderClient> render;
  if (FAILED(client->GetService(IID_PPV_ARGS(&render))) || FAILED(client->Start())) {
    error = QStringLiteral("não foi possível iniciar o CABLE Input");
    return nullptr;
  }
  return std::make_unique<WasapiPlayer>(client, render, bufferFrames);
}

std::unique_ptr<Capture> Capture::start(Callback, Report, QString &error)
{
  error = QStringLiteral("capturar o microfone ainda não é suportado no Windows");
  return nullptr;
}

} // namespace deskflow::fileshare::audio
