// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "audio_stream.h"

#include "common/assert.h"
#include "common/error.h"
#include "common/log.h"
#include "common/string_util.h"
#include "common/windows_headers.h"

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>

#include <atomic>
#include <future>
#include <thread>

#pragma comment(lib, "avrt.lib")

Log_SetChannel(WASAPIExclusiveAudioStream);

namespace {

using Microsoft::WRL::ComPtr;

// Exclusive mode hands the endpoint buffer straight to the device, without the shared-mode engine and its period of
// mixing delay. The device plays one buffer while the next is filled, so the output delay is about two buffers.
class WASAPIExclusiveAudioStream final : public AudioStream
{
public:
  WASAPIExclusiveAudioStream(u32 sample_rate, const AudioStreamParameters& parameters);
  ~WASAPIExclusiveAudioStream() override;

  void SetPaused(bool paused) override;

  bool OpenDevice(const char* device_name, Error* error);

private:
  // The device period is used as the buffer size, but not below this, so the render thread has time to refill.
  static constexpr REFERENCE_TIME MINIMUM_BUFFER_DURATION = 30000; // 3 ms in 100 ns units

  bool InitializeClient(IMMDevice* device, const WAVEFORMATEXTENSIBLE& format, REFERENCE_TIME duration, Error* error);
  bool OpenDeviceOnRenderThread(const char* device_name, Error* error);
  void RenderThread(const char* device_name, Error* error, std::promise<bool> opened);

  ComPtr<IAudioClient> m_client;
  ComPtr<IAudioRenderClient> m_render_client;
  HANDLE m_buffer_event = nullptr;
  u32 m_buffer_frames = 0;
  std::thread m_thread;
  std::atomic_bool m_stop_thread{false};
};

} // namespace

WASAPIExclusiveAudioStream::WASAPIExclusiveAudioStream(u32 sample_rate, const AudioStreamParameters& parameters)
  : AudioStream(sample_rate, parameters)
{
}

WASAPIExclusiveAudioStream::~WASAPIExclusiveAudioStream()
{
  if (m_thread.joinable())
  {
    m_stop_thread.store(true, std::memory_order_release);
    SetEvent(m_buffer_event);
    m_thread.join();
  }

  if (m_buffer_event)
    CloseHandle(m_buffer_event);
}

bool WASAPIExclusiveAudioStream::InitializeClient(IMMDevice* device, const WAVEFORMATEXTENSIBLE& format,
                                                  REFERENCE_TIME duration, Error* error)
{
  HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(m_client.ReleaseAndGetAddressOf()));
  if (FAILED(hr))
  {
    Error::SetHResult(error, "IMMDevice::Activate() failed: ", hr);
    return false;
  }

  hr = m_client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, duration, duration,
                            &format.Format, nullptr);
  if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED)
  {
    // The device wants a whole number of its own blocks. Ask again with the duration of the size it reports.
    u32 aligned_frames = 0;
    if (FAILED(m_client->GetBufferSize(&aligned_frames)) || aligned_frames == 0)
    {
      Error::SetHResult(error, "IAudioClient::GetBufferSize() failed: ", hr);
      return false;
    }

    const REFERENCE_TIME aligned_duration = static_cast<REFERENCE_TIME>(
      (10000000.0 * static_cast<double>(aligned_frames) / static_cast<double>(m_sample_rate)) + 0.5);
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                          reinterpret_cast<void**>(m_client.ReleaseAndGetAddressOf()));
    if (SUCCEEDED(hr))
    {
      hr = m_client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, aligned_duration,
                                aligned_duration, &format.Format, nullptr);
    }
  }

  if (FAILED(hr))
  {
    Error::SetHResult(error, "IAudioClient::Initialize() failed for exclusive mode: ", hr);
    return false;
  }

  return true;
}

bool WASAPIExclusiveAudioStream::OpenDevice(const char* device_name, Error* error)
{
  if (m_parameters.expansion_mode != AudioExpansionMode::Disabled)
  {
    Error::SetStringView(error, "WASAPI exclusive output supports stereo only. Disable audio expansion.");
    return false;
  }

  m_buffer_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!m_buffer_event)
  {
    Error::SetStringView(error, "CreateEvent() failed.");
    return false;
  }

  // The render thread owns COM and the device for the life of the stream.
  std::promise<bool> opened;
  std::future<bool> result = opened.get_future();
  m_thread = std::thread(&WASAPIExclusiveAudioStream::RenderThread, this, device_name, error, std::move(opened));
  if (result.get())
    return true;

  m_thread.join();
  return false;
}

bool WASAPIExclusiveAudioStream::OpenDeviceOnRenderThread(const char* device_name, Error* error)
{
  ComPtr<IMMDeviceEnumerator> enumerator;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
  ComPtr<IMMDevice> device;
  if (SUCCEEDED(hr))
  {
    // Output device identifiers are endpoint IDs. Anything else selects the default endpoint.
    if (device_name && *device_name)
      enumerator->GetDevice(StringUtil::UTF8StringToWideString(device_name).c_str(), &device);
    if (!device)
      hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
  }

  bool result = false;
  if (FAILED(hr) || !device)
  {
    Error::SetHResult(error, "Failed to open the audio endpoint: ", hr);
  }
  else
  {
    static constexpr u32 NUM_CHANNELS = 2;
    WAVEFORMATEXTENSIBLE format = {};
    format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    format.Format.nChannels = NUM_CHANNELS;
    format.Format.nSamplesPerSec = m_sample_rate;
    format.Format.wBitsPerSample = sizeof(SampleType) * 8;
    format.Format.nBlockAlign = NUM_CHANNELS * sizeof(SampleType);
    format.Format.nAvgBytesPerSec = m_sample_rate * format.Format.nBlockAlign;
    format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    format.Samples.wValidBitsPerSample = format.Format.wBitsPerSample;
    format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    format.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;

    ComPtr<IAudioClient> probe;
    REFERENCE_TIME default_period = 0, minimum_period = 0;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                          reinterpret_cast<void**>(probe.GetAddressOf()));
    if (SUCCEEDED(hr))
      hr = probe->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &format.Format, nullptr);
    if (hr != S_OK)
    {
      Error::SetStringFmt(error, "The audio device does not accept {} Hz 16-bit stereo in exclusive mode ({:08X}).",
                          m_sample_rate, static_cast<u32>(hr));
    }
    else if (FAILED(hr = probe->GetDevicePeriod(&default_period, &minimum_period)))
    {
      Error::SetHResult(error, "IAudioClient::GetDevicePeriod() failed: ", hr);
    }
    else
    {
      probe.Reset();
      const REFERENCE_TIME duration = std::max(minimum_period, MINIMUM_BUFFER_DURATION);
      if (InitializeClient(device.Get(), format, duration, error) &&
          SUCCEEDED(hr = m_client->SetEventHandle(m_buffer_event)) &&
          SUCCEEDED(hr = m_client->GetBufferSize(&m_buffer_frames)) &&
          SUCCEEDED(hr = m_client->GetService(IID_PPV_ARGS(&m_render_client))))
      {
        DEV_LOG("Exclusive stream: buffer {} frames ({:.2f} ms), device period default {:.2f} ms minimum {:.2f} ms",
                m_buffer_frames, static_cast<double>(m_buffer_frames) * 1000.0 / static_cast<double>(m_sample_rate),
                static_cast<double>(default_period) / 10000.0, static_cast<double>(minimum_period) / 10000.0);

        SetBackendPeriodFrames(m_buffer_frames);
        BaseInitialize(&StereoSampleReaderImpl);

        // The first buffer has to be queued before the stream starts.
        BYTE* buffer;
        if (SUCCEEDED(m_render_client->GetBuffer(m_buffer_frames, &buffer)))
          m_render_client->ReleaseBuffer(m_buffer_frames, AUDCLNT_BUFFERFLAGS_SILENT);

        hr = m_client->Start();
        result = SUCCEEDED(hr);
      }

      if (!result && error && !error->IsValid())
        Error::SetHResult(error, "Failed to start the exclusive stream: ", hr);
    }
  }

  return result;
}

void WASAPIExclusiveAudioStream::RenderThread(const char* device_name, Error* error, std::promise<bool> opened)
{
  const bool com_initialized = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
  const bool is_open = OpenDeviceOnRenderThread(device_name, error);
  opened.set_value(is_open);
  if (!is_open)
  {
    m_render_client.Reset();
    m_client.Reset();
    if (com_initialized)
      CoUninitialize();
    return;
  }

  DWORD task_index = 0;
  const HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);

  while (!m_stop_thread.load(std::memory_order_acquire))
  {
    if (WaitForSingleObject(m_buffer_event, 2000) != WAIT_OBJECT_0)
      continue;
    if (m_stop_thread.load(std::memory_order_acquire))
      break;

    // In exclusive event mode the whole buffer is free on every wake-up.
    BYTE* buffer;
    const HRESULT hr = m_render_client->GetBuffer(m_buffer_frames, &buffer);
    if (FAILED(hr))
    {
      // The device was removed or taken away. Output stays silent until the stream is recreated.
      ERROR_LOG("IAudioRenderClient::GetBuffer() failed: {:08X}", static_cast<u32>(hr));
      break;
    }

    ReadFrames(reinterpret_cast<SampleType*>(buffer), m_buffer_frames);
    m_render_client->ReleaseBuffer(m_buffer_frames, 0);
  }

  if (task)
    AvRevertMmThreadCharacteristics(task);

  m_client->Stop();
  m_render_client.Reset();
  m_client.Reset();
  if (com_initialized)
    CoUninitialize();
}

void WASAPIExclusiveAudioStream::SetPaused(bool paused)
{
  if (m_paused == paused)
    return;

  if (paused)
    m_client->Stop();
  else
    m_client->Start();
  m_paused = paused;
}

std::unique_ptr<AudioStream> AudioStream::CreateWASAPIExclusiveAudioStream(u32 sample_rate,
                                                                           const AudioStreamParameters& parameters,
                                                                           const char* device_name, Error* error)
{
  std::unique_ptr<WASAPIExclusiveAudioStream> stream =
    std::make_unique<WASAPIExclusiveAudioStream>(sample_rate, parameters);
  if (!stream->OpenDevice(device_name, error))
    stream.reset();

  return stream;
}
