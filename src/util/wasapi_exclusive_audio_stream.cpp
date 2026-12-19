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
#include <mutex>
#include <string>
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

  // A running stream asks for a buffer every few milliseconds. Going this long without a request twice in a row
  // means the device has stopped serving it.
  static constexpr DWORD BUFFER_EVENT_TIMEOUT_MS = 1000;

  bool InitializeClient(IMMDevice* device, const WAVEFORMATEXTENSIBLE& format, REFERENCE_TIME duration, Error* error);
  bool OpenEndpoint(Error* error);
  void CloseEndpoint();
  void ReopenEndpoint();
  void RenderThread(Error* error, std::promise<bool> opened);

  // The clients belong to the render thread. The mutex covers them against SetPaused().
  std::mutex m_client_mutex;
  ComPtr<IAudioClient> m_client;
  ComPtr<IAudioRenderClient> m_render_client;
  HANDLE m_buffer_event = nullptr;
  u32 m_buffer_frames = 0;
  std::string m_device_name;
  std::thread m_thread;
  std::atomic_bool m_stop_thread{false};
  bool m_stream_paused = false;
  bool m_initialized = false;
  // The selected device was missing at the last open; reopen retries report it once.
  bool m_selected_device_missing = false;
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
    const HRESULT size_hr = m_client->GetBufferSize(&aligned_frames);
    if (FAILED(size_hr) || aligned_frames == 0)
    {
      if (FAILED(size_hr))
        Error::SetHResult(error, "IAudioClient::GetBufferSize() failed: ", size_hr);
      else
        Error::SetStringView(error, "IAudioClient::GetBufferSize() returned zero frames.");
      return false;
    }

    const REFERENCE_TIME aligned_duration = static_cast<REFERENCE_TIME>(
      (10000000.0 * static_cast<double>(aligned_frames) / static_cast<double>(m_sample_rate)) + 0.5);
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                          reinterpret_cast<void**>(m_client.ReleaseAndGetAddressOf()));
    if (FAILED(hr))
    {
      Error::SetHResult(error, "IMMDevice::Activate() failed for the aligned buffer: ", hr);
      return false;
    }

    hr = m_client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, aligned_duration,
                              aligned_duration, &format.Format, nullptr);
  }

  if (hr == AUDCLNT_E_DEVICE_IN_USE)
  {
    Error::SetStringView(error, "another program is using the audio device");
    return false;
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

  if (device_name)
    m_device_name = device_name;

  // The render thread owns COM and the device for the life of the stream.
  std::promise<bool> opened;
  std::future<bool> result = opened.get_future();
  m_thread = std::thread(&WASAPIExclusiveAudioStream::RenderThread, this, error, std::move(opened));
  if (result.get())
    return true;

  m_thread.join();
  return false;
}

// Runs on the render thread, with m_client_mutex held.
bool WASAPIExclusiveAudioStream::OpenEndpoint(Error* error)
{
  ComPtr<IMMDeviceEnumerator> enumerator;
  HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
  ComPtr<IMMDevice> device;
  if (SUCCEEDED(hr))
  {
    // Output device identifiers are endpoint IDs. Anything else selects the default endpoint.
    if (!m_device_name.empty())
    {
      const HRESULT device_hr =
        enumerator->GetDevice(StringUtil::UTF8StringToWideString(m_device_name).c_str(), &device);
      if (FAILED(device_hr) && !m_selected_device_missing)
      {
        WARNING_LOG("Audio device '{}' was not found ({:08X}); using the default device.", m_device_name,
                    static_cast<u32>(device_hr));
      }
      m_selected_device_missing = FAILED(device_hr);
    }
    if (!device)
      hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
  }

  if (FAILED(hr) || !device)
  {
    Error::SetHResult(error, "Failed to open the audio endpoint: ", hr);
    return false;
  }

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
  hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(probe.GetAddressOf()));
  if (FAILED(hr))
  {
    Error::SetHResult(error, "IMMDevice::Activate() failed: ", hr);
    return false;
  }
  hr = probe->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &format.Format, nullptr);
  if (hr == AUDCLNT_E_DEVICE_IN_USE)
  {
    Error::SetStringView(error, "another program is using the audio device");
    return false;
  }
  if (hr != S_OK)
  {
    Error::SetStringFmt(error, "the audio device does not accept {} Hz 16-bit stereo in exclusive mode ({:08X})",
                        m_sample_rate, static_cast<u32>(hr));
    return false;
  }
  if (FAILED(hr = probe->GetDevicePeriod(&default_period, &minimum_period)))
  {
    Error::SetHResult(error, "IAudioClient::GetDevicePeriod() failed: ", hr);
    return false;
  }

  probe.Reset();
  const REFERENCE_TIME duration = std::max(minimum_period, MINIMUM_BUFFER_DURATION);
  if (!InitializeClient(device.Get(), format, duration, error))
  {
    CloseEndpoint();
    return false;
  }

  if (FAILED(hr = m_client->SetEventHandle(m_buffer_event)) || FAILED(hr = m_client->GetBufferSize(&m_buffer_frames)) ||
      FAILED(hr = m_client->GetService(IID_PPV_ARGS(&m_render_client))))
  {
    Error::SetHResult(error, "Failed to set up the exclusive stream: ", hr);
    CloseEndpoint();
    return false;
  }

  DEV_LOG("Exclusive stream: buffer {} frames ({:.2f} ms), device period default {:.2f} ms minimum {:.2f} ms",
          m_buffer_frames, static_cast<double>(m_buffer_frames) * 1000.0 / static_cast<double>(m_sample_rate),
          static_cast<double>(default_period) / 10000.0, static_cast<double>(minimum_period) / 10000.0);

  SetBackendPeriodFrames(m_buffer_frames);
  if (!m_initialized)
  {
    BaseInitialize(&StereoSampleReaderImpl);
    m_initialized = true;
  }

  // The first buffer has to be queued before the stream starts.
  BYTE* buffer;
  hr = m_render_client->GetBuffer(m_buffer_frames, &buffer);
  if (SUCCEEDED(hr))
    hr = m_render_client->ReleaseBuffer(m_buffer_frames, AUDCLNT_BUFFERFLAGS_SILENT);
  if (FAILED(hr))
  {
    Error::SetHResult(error, "Failed to prime the exclusive audio buffer: ", hr);
    CloseEndpoint();
    return false;
  }

  if (!m_stream_paused && FAILED(hr = m_client->Start()))
  {
    Error::SetHResult(error, "Failed to start the exclusive stream: ", hr);
    CloseEndpoint();
    return false;
  }

  return true;
}

void WASAPIExclusiveAudioStream::CloseEndpoint()
{
  if (m_client)
    m_client->Stop();
  m_render_client.Reset();
  m_client.Reset();
}

// The device was removed, changed format or was taken away. Keeps trying until it or the default device opens again.
void WASAPIExclusiveAudioStream::ReopenEndpoint()
{
  {
    std::lock_guard lock(m_client_mutex);
    CloseEndpoint();
  }

  WARNING_LOG("The exclusive audio device stopped. Waiting to open it again.");
  std::string last_error;
  while (!m_stop_thread.load(std::memory_order_acquire))
  {
    {
      std::lock_guard lock(m_client_mutex);
      Error error;
      if (OpenEndpoint(&error))
      {
        INFO_LOG("Exclusive audio output opened again.");
        return;
      }

      // Retries happen every second; report each new reason once.
      if (error.GetDescription() != last_error)
      {
        last_error = error.GetDescription();
        WARNING_LOG("Exclusive audio output cannot open yet: {}", last_error);
      }
    }

    WaitForSingleObject(m_buffer_event, BUFFER_EVENT_TIMEOUT_MS);
  }
}

void WASAPIExclusiveAudioStream::RenderThread(Error* error, std::promise<bool> opened)
{
  const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(com_hr))
  {
    Error::SetHResult(error, "CoInitializeEx() failed: ", com_hr);
    opened.set_value(false);
    return;
  }

  bool is_open;
  {
    std::lock_guard lock(m_client_mutex);
    is_open = OpenEndpoint(error);
  }
  opened.set_value(is_open);
  if (!is_open)
  {
    CoUninitialize();
    return;
  }

  DWORD task_index = 0;
  const HANDLE task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task_index);
  if (!task)
    WARNING_LOG("AvSetMmThreadCharacteristics() failed: {}", GetLastError());

  u32 timeouts = 0;
  while (!m_stop_thread.load(std::memory_order_acquire))
  {
    const DWORD wait_result = WaitForSingleObject(m_buffer_event, BUFFER_EVENT_TIMEOUT_MS);
    if (m_stop_thread.load(std::memory_order_acquire))
      break;

    bool lost = false;
    {
      std::lock_guard lock(m_client_mutex);
      if (wait_result != WAIT_OBJECT_0)
      {
        timeouts = m_stream_paused ? 0 : (timeouts + 1);
        lost = (timeouts >= 2);
      }
      else
      {
        timeouts = 0;

        // In exclusive event mode the whole buffer is free on every wake-up. A paused stream whose client did not
        // stop plays silence, so the sample buffer is not read while it may be resized.
        BYTE* buffer;
        const HRESULT hr = m_render_client->GetBuffer(m_buffer_frames, &buffer);
        if (SUCCEEDED(hr))
        {
          if (!m_stream_paused)
            ReadFrames(reinterpret_cast<SampleType*>(buffer), m_buffer_frames);
          const HRESULT release_hr =
            m_render_client->ReleaseBuffer(m_buffer_frames, m_stream_paused ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
          if (FAILED(release_hr))
          {
            ERROR_LOG("IAudioRenderClient::ReleaseBuffer() failed: {:08X}", static_cast<u32>(release_hr));
            lost = true;
          }
        }
        else
        {
          ERROR_LOG("IAudioRenderClient::GetBuffer() failed: {:08X}", static_cast<u32>(hr));
          lost = true;
        }
      }
    }

    if (lost)
    {
      timeouts = 0;
      ReopenEndpoint();
    }
  }

  if (task)
    AvRevertMmThreadCharacteristics(task);

  {
    std::lock_guard lock(m_client_mutex);
    CloseEndpoint();
  }
  CoUninitialize();
}

void WASAPIExclusiveAudioStream::SetPaused(bool paused)
{
  std::lock_guard lock(m_client_mutex);
  if (m_stream_paused == paused)
    return;

  // The state is recorded even when the client call fails. A paused stream is not read by the render thread, and an
  // unpaused stream that did not start stops raising buffer events, so the render thread reopens it.
  m_stream_paused = paused;
  m_paused = paused;
  if (m_client)
  {
    const HRESULT hr = paused ? m_client->Stop() : m_client->Start();
    if (FAILED(hr) && hr != AUDCLNT_E_NOT_STOPPED)
      ERROR_LOG("IAudioClient::{}() failed: {:08X}", paused ? "Stop" : "Start", static_cast<u32>(hr));
  }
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
