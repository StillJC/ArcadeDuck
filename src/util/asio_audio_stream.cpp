// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "audio_stream.h"

#include "asio_audio_format.h"
#include "asio_driver.h"

#include "common/error.h"
#include "common/log.h"

#include <atomic>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

Log_SetChannel(ASIOAudioStream);

// The sample conversion does not include the SDK, so its copy of the type values is checked here.
static_assert(ASIOFormat::INT16_LSB == static_cast<ASIOSampleType>(ASIOSTInt16LSB));
static_assert(ASIOFormat::INT24_LSB == static_cast<ASIOSampleType>(ASIOSTInt24LSB));
static_assert(ASIOFormat::INT32_LSB == static_cast<ASIOSampleType>(ASIOSTInt32LSB));
static_assert(ASIOFormat::FLOAT32_LSB == static_cast<ASIOSampleType>(ASIOSTFloat32LSB));
static_assert(ASIOFormat::INT32_LSB16 == static_cast<ASIOSampleType>(ASIOSTInt32LSB16));
static_assert(ASIOFormat::INT32_LSB18 == static_cast<ASIOSampleType>(ASIOSTInt32LSB18));
static_assert(ASIOFormat::INT32_LSB20 == static_cast<ASIOSampleType>(ASIOSTInt32LSB20));
static_assert(ASIOFormat::INT32_LSB24 == static_cast<ASIOSampleType>(ASIOSTInt32LSB24));

namespace {

// One thread owns the driver: it has the COM apartment the driver was created in, and every call on the driver is
// made there. The driver's own thread only asks for audio and reports changes.
class ASIOAudioStream final : public AudioStream
{
public:
  ASIOAudioStream(u32 sample_rate, const AudioStreamParameters& parameters);
  ~ASIOAudioStream() override;

  void SetPaused(bool paused) override;

  bool OpenDevice(const char* device_name, Error* error);

  void OnBufferSwitch(ASIOInt32 index);
  void OnSampleRateChanged(ASIOSampleRate rate);
  void RequestReopen();

private:
  static constexpr u32 NUM_CHANNELS = 2;

  // The driver asks for audio every few milliseconds, paused or not. Going this long without a request twice in a
  // row means the device is gone.
  static constexpr DWORD STALL_TIMEOUT_MS = 1000;

  bool OpenDriver(Error* error);
  void CloseDriver();
  void ReopenDriver(const char* reason);
  void HostThread(Error* error, std::promise<bool> opened);
  bool WaitAndPumpMessages(DWORD timeout);

  std::string m_device_name;
  std::thread m_thread;
  std::atomic_bool m_stop_thread{false};
  std::atomic_bool m_reopen_requested{false};
  std::atomic<u32> m_callback_count{0};
  HANDLE m_wake_event = nullptr;
  HWND m_window = nullptr;

  // Host thread only.
  IASIO* m_driver = nullptr;
  ASIOCallbacks m_callbacks = {};
  bool m_buffers_created = false;
  bool m_started = false;
  bool m_initialized = false;

  // Shared with the driver's thread under the mutex.
  std::mutex m_mutex;
  ASIOBufferInfo m_buffers[NUM_CHANNELS] = {};
  std::vector<SampleType> m_read_buffer;
  ASIOInt32 m_buffer_frames = 0;
  ASIOSampleType m_sample_type = 0;
  bool m_running = false;
  bool m_stream_paused = false;
  bool m_output_ready = false;
};

// ASIO callbacks carry no context, so one stream is open at a time.
std::atomic<ASIOAudioStream*> s_stream{nullptr};

void BufferSwitchCallback(ASIOInt32 index, ASIOBool)
{
  if (ASIOAudioStream* stream = s_stream.load(std::memory_order_acquire))
    stream->OnBufferSwitch(index);
}

ASIOTime* BufferSwitchTimeInfoCallback(ASIOTime* time, ASIOInt32 index, ASIOBool)
{
  BufferSwitchCallback(index, ASIOTrue);
  return time;
}

void SampleRateDidChangeCallback(ASIOSampleRate rate)
{
  if (ASIOAudioStream* stream = s_stream.load(std::memory_order_acquire))
    stream->OnSampleRateChanged(rate);
}

ASIOInt32 AsioMessageCallback(ASIOInt32 selector, ASIOInt32 value, void*, double*)
{
  switch (selector)
  {
    case kAsioSelectorSupported:
      return (value == kAsioEngineVersion || value == kAsioResetRequest) ? 1 : 0;

    case kAsioEngineVersion:
      return 2;

    case kAsioResetRequest:
      if (ASIOAudioStream* stream = s_stream.load(std::memory_order_acquire))
        stream->RequestReopen();
      return 1;

    // Resync and latency changes are not handled. A driver that needs one acted on can still request a reset.
    default:
      return 0;
  }
}

} // namespace

ASIOAudioStream::ASIOAudioStream(u32 sample_rate, const AudioStreamParameters& parameters)
  : AudioStream(sample_rate, parameters)
{
}

ASIOAudioStream::~ASIOAudioStream()
{
  if (m_thread.joinable())
  {
    m_stop_thread.store(true, std::memory_order_release);
    SetEvent(m_wake_event);
    m_thread.join();
  }

  if (m_wake_event)
    CloseHandle(m_wake_event);
}

bool ASIOAudioStream::OpenDevice(const char* device_name, Error* error)
{
  if (m_parameters.expansion_mode != AudioExpansionMode::Disabled)
  {
    Error::SetStringView(error, "ASIO output supports stereo only. Disable audio expansion.");
    return false;
  }

  m_wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!m_wake_event)
  {
    Error::SetStringView(error, "CreateEvent() failed.");
    return false;
  }

  if (device_name)
    m_device_name = device_name;

  std::promise<bool> opened;
  std::future<bool> result = opened.get_future();
  m_thread = std::thread(&ASIOAudioStream::HostThread, this, error, std::move(opened));
  if (result.get())
    return true;

  m_thread.join();
  return false;
}

bool ASIOAudioStream::OpenDriver(Error* error)
{
  const std::vector<ASIODriverList::Entry> drivers = ASIODriverList::Enumerate();
  if (drivers.empty())
  {
    Error::SetStringView(error, "no ASIO driver is installed");
    return false;
  }

  std::string name = drivers.front().name;
  if (!m_device_name.empty())
  {
    bool found = false;
    for (const ASIODriverList::Entry& entry : drivers)
      found = found || (entry.name == m_device_name);
    if (found)
      name = m_device_name;
    else
      WARNING_LOG("ASIO driver '{}' was not found; using '{}'.", m_device_name, name);
  }

  m_driver = ASIODriverList::Create(name, error);
  if (!m_driver)
    return false;

  const auto fail = [&](const char* what) {
    char message[256] = {};
    m_driver->getErrorMessage(message);
    Error::SetStringFmt(error, "ASIO driver '{}' {}{}{}", name, what, message[0] ? ": " : "", message);
    CloseDriver();
    return false;
  };

  if (m_driver->init(m_window) != ASIOTrue)
    return fail("could not be initialized (is the device connected and free?)");

  ASIOInt32 inputs = 0, outputs = 0;
  if (m_driver->getChannels(&inputs, &outputs) != ASE_OK || outputs < static_cast<ASIOInt32>(NUM_CHANNELS))
    return fail("has no stereo output");

  const ASIOSampleRate wanted_rate = static_cast<ASIOSampleRate>(m_sample_rate);
  ASIOSampleRate rate = 0.0;
  if (m_driver->canSampleRate(wanted_rate) != ASE_OK)
    return fail("does not support the sample rate of the emulated sound");
  if ((m_driver->getSampleRate(&rate) != ASE_OK || rate != wanted_rate) &&
      m_driver->setSampleRate(wanted_rate) != ASE_OK)
  {
    return fail("refused the sample rate of the emulated sound");
  }

  ASIOInt32 minimum = 0, maximum = 0, preferred = 0, granularity = 0;
  if (m_driver->getBufferSize(&minimum, &maximum, &preferred, &granularity) != ASE_OK || preferred <= 0)
    return fail("did not report a buffer size");
  const ASIOInt32 frames = ASIOFormat::SelectBufferFrames(static_cast<ASIOInt32>(m_parameters.asio_buffer_frames),
                                                          minimum, maximum, preferred, granularity);

  for (u32 i = 0; i < NUM_CHANNELS; i++)
  {
    m_buffers[i] = {};
    m_buffers[i].isInput = ASIOFalse;
    m_buffers[i].channelNum = static_cast<ASIOInt32>(i);
  }
  m_callbacks.bufferSwitch = &BufferSwitchCallback;
  m_callbacks.sampleRateDidChange = &SampleRateDidChangeCallback;
  m_callbacks.asioMessage = &AsioMessageCallback;
  m_callbacks.bufferSwitchTimeInfo = &BufferSwitchTimeInfoCallback;
  if (m_driver->createBuffers(m_buffers, NUM_CHANNELS, frames, &m_callbacks) != ASE_OK)
    return fail("could not create its buffers");
  m_buffers_created = true;

  ASIOSampleType type = 0;
  for (u32 i = 0; i < NUM_CHANNELS; i++)
  {
    ASIOChannelInfo info = {};
    info.channel = static_cast<ASIOInt32>(i);
    info.isInput = ASIOFalse;
    if (m_driver->getChannelInfo(&info) != ASE_OK || ASIOFormat::BytesPerSample(info.type) == 0 ||
        (i > 0 && info.type != type))
    {
      return fail("uses a sample format that is not supported");
    }
    type = info.type;
  }

  SetBackendPeriodFrames(static_cast<u32>(frames));
  if (!m_initialized)
  {
    BaseInitialize(&StereoSampleReaderImpl);
    m_initialized = true;
  }

  const bool output_ready = (m_driver->outputReady() == ASE_OK);
  for (u32 i = 0; i < NUM_CHANNELS; i++)
  {
    for (u32 half = 0; half < 2; half++)
      std::memset(m_buffers[i].buffers[half], 0, static_cast<size_t>(frames) * ASIOFormat::BytesPerSample(type));
  }

  {
    std::lock_guard lock(m_mutex);
    m_buffer_frames = frames;
    m_sample_type = type;
    m_output_ready = output_ready;
    m_read_buffer.resize(static_cast<size_t>(frames) * NUM_CHANNELS);
    m_running = true;
  }

  if (m_driver->start() != ASE_OK)
    return fail("did not start");
  m_started = true;

  ASIOInt32 input_latency = 0, output_latency = 0;
  m_driver->getLatencies(&input_latency, &output_latency);
  INFO_LOG("ASIO driver '{}': buffer {} frames (driver offers {}-{}, prefers {}), output latency {} frames "
           "({:.2f} ms), sample type {}",
           name, frames, minimum, maximum, preferred, output_latency,
           static_cast<double>(output_latency) * 1000.0 / static_cast<double>(m_sample_rate), type);
  return true;
}

void ASIOAudioStream::CloseDriver()
{
  if (!m_driver)
    return;

  // Callbacks stop touching the buffers before the driver is stopped. The mutex is not held across the stop, which
  // may wait for the callback in progress.
  {
    std::lock_guard lock(m_mutex);
    m_running = false;
  }

  if (m_started)
  {
    m_driver->stop();
    m_started = false;
  }
  if (m_buffers_created)
  {
    m_driver->disposeBuffers();
    m_buffers_created = false;
  }

  m_driver->Release();
  m_driver = nullptr;
}

// Reset requests, rate changes and lost devices all close the driver and open it again, as ASIO asks for a reset.
void ASIOAudioStream::ReopenDriver(const char* reason)
{
  WARNING_LOG("ASIO output is being reopened: {}.", reason);
  CloseDriver();

  std::string last_error;
  while (!m_stop_thread.load(std::memory_order_acquire))
  {
    m_reopen_requested.store(false, std::memory_order_release);
    Error error;
    if (OpenDriver(&error))
    {
      INFO_LOG("ASIO output opened again.");
      return;
    }

    if (error.GetDescription() != last_error)
    {
      last_error = error.GetDescription();
      WARNING_LOG("ASIO output cannot open yet: {}", last_error);
    }

    WaitAndPumpMessages(STALL_TIMEOUT_MS);
  }
}

// Returns false when the whole timeout passed without a wake-up or a message.
bool ASIOAudioStream::WaitAndPumpMessages(DWORD timeout)
{
  const DWORD result = MsgWaitForMultipleObjects(1, &m_wake_event, FALSE, timeout, QS_ALLINPUT);
  MSG msg;
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
  {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  return (result != WAIT_TIMEOUT);
}

void ASIOAudioStream::HostThread(Error* error, std::promise<bool> opened)
{
  const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(com_hr))
  {
    Error::SetHResult(error, "CoInitializeEx() failed: ", com_hr);
    opened.set_value(false);
    return;
  }

  // Drivers want a window of the thread that uses them, as the parent of any dialog they raise.
  m_window = CreateWindowExW(0, L"STATIC", L"ArcadeDuck ASIO", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                             GetModuleHandleW(nullptr), nullptr);

  ASIOAudioStream* expected = nullptr;
  bool is_open = false;
  if (!s_stream.compare_exchange_strong(expected, this))
    Error::SetStringView(error, "another ASIO stream is already open");
  else
    is_open = OpenDriver(error);
  opened.set_value(is_open);

  if (is_open)
  {
    u32 last_count = m_callback_count.load(std::memory_order_relaxed);
    u64 last_progress = GetTickCount64();
    while (!m_stop_thread.load(std::memory_order_acquire))
    {
      WaitAndPumpMessages(STALL_TIMEOUT_MS / 4);
      if (m_stop_thread.load(std::memory_order_acquire))
        break;

      const u32 count = m_callback_count.load(std::memory_order_relaxed);
      const u64 now = GetTickCount64();
      if (count != last_count)
      {
        last_count = count;
        last_progress = now;
      }

      const bool requested = m_reopen_requested.load(std::memory_order_acquire);
      if (requested || (now - last_progress) >= (2 * STALL_TIMEOUT_MS))
      {
        ReopenDriver(requested ? "the driver asked for a reset or changed its sample rate" :
                                 "the driver stopped asking for audio");
        last_count = m_callback_count.load(std::memory_order_relaxed);
        last_progress = GetTickCount64();
      }
    }
  }

  CloseDriver();
  expected = this;
  s_stream.compare_exchange_strong(expected, nullptr);
  if (m_window)
    DestroyWindow(m_window);
  CoUninitialize();
}

void ASIOAudioStream::OnBufferSwitch(ASIOInt32 index)
{
  std::lock_guard lock(m_mutex);
  if (!m_running || index < 0 || index > 1)
    return;

  m_callback_count.fetch_add(1, std::memory_order_relaxed);
  const u32 frames = static_cast<u32>(m_buffer_frames);
  if (m_stream_paused)
  {
    // The sample buffer is not read while paused, when it may be resized.
    for (u32 i = 0; i < NUM_CHANNELS; i++)
      std::memset(m_buffers[i].buffers[index], 0, frames * ASIOFormat::BytesPerSample(m_sample_type));
  }
  else
  {
    ReadFrames(m_read_buffer.data(), frames);
    for (u32 i = 0; i < NUM_CHANNELS; i++)
      ASIOFormat::WriteChannel(m_buffers[i].buffers[index], m_sample_type, m_read_buffer.data(), i, frames);
  }

  if (m_output_ready)
    m_driver->outputReady();
}

void ASIOAudioStream::OnSampleRateChanged(ASIOSampleRate rate)
{
  // Some drivers report the rate they were just given; zero means the external clock is gone.
  if (rate != static_cast<ASIOSampleRate>(m_sample_rate))
  {
    WARNING_LOG("ASIO sample rate changed to {} Hz.", rate);
    RequestReopen();
  }
}

void ASIOAudioStream::RequestReopen()
{
  m_reopen_requested.store(true, std::memory_order_release);
  SetEvent(m_wake_event);
}

// The driver keeps running while paused and is sent silence, so pausing needs no driver call from this thread.
void ASIOAudioStream::SetPaused(bool paused)
{
  std::lock_guard lock(m_mutex);
  m_stream_paused = paused;
  m_paused = paused;
}

std::vector<AudioStream::DeviceInfo> AudioStream::GetASIOOutputDevices()
{
  std::vector<DeviceInfo> ret;
  for (const ASIODriverList::Entry& entry : ASIODriverList::Enumerate())
    ret.emplace_back(entry.name, entry.description, 0u);
  return ret;
}

std::unique_ptr<AudioStream> AudioStream::CreateASIOAudioStream(u32 sample_rate,
                                                                const AudioStreamParameters& parameters,
                                                                const char* device_name, Error* error)
{
  std::unique_ptr<ASIOAudioStream> stream = std::make_unique<ASIOAudioStream>(sample_rate, parameters);
  if (!stream->OpenDevice(device_name, error))
    stream.reset();

  return stream;
}
