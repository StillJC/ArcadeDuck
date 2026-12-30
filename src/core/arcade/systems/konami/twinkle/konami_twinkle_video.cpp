// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "core/arcade/systems/konami/twinkle/konami_twinkle_video.h"

#include "core/arcade/devices/video/dvd_image.h"
#include "core/arcade/devices/video/dvd_title_set.h"
#include "core/arcade/devices/video/dvd_video_stream.h"
#include "core/arcade/devices/video/mpeg1_video_decoder.h"
#include "core/arcade/devices/video/mpeg2_video_decoder.h"
#include "core/arcade/devices/video/vcd_track_reader.h"
#include "core/system.h"

#include "util/cd_image.h"
#include "util/state_wrapper.h"

#include "common/error.h"
#include "common/log.h"

#include <algorithm>
#include <array>
#include <limits>
#include <memory>
#include <vector>

Log_SetChannel(KonamiTwinkleVideo);

namespace KonamiTwinkleVideo {
namespace {

// The Video CDs play at 29.97 Hz. A DVD's rate comes from the frame period of its MPEG-2 stream, 29.97 Hz until known.
constexpr u64 VCD_FRAME_RATE_NUMERATOR = 30000;
constexpr u64 VCD_FRAME_RATE_DENOMINATOR = 1001;
constexpr u64 MPEG2_CLOCK_HZ = 27000000;

// Where the pictures of a chapter come from. 1st to 5th Style play a Video CD, 6th Style onward a DVD.
class ChapterSource
{
public:
  virtual ~ChapterSource() = default;

  // Starts decoding at the beginning of a chapter. Returns false if it cannot be played.
  virtual bool OpenChapter(u32 chapter) = 0;
  virtual void CloseChapter() = 0;

  // Decodes the next picture in display order. Returns false at the end of the chapter.
  virtual bool DecodeFrame() = 0;

  virtual u32 GetWidth() const = 0;
  virtual u32 GetHeight() const = 0;
  virtual void GetFrameRate(u64* numerator, u64* denominator) const = 0;
  virtual u32 GetSeekDigits() const = 0;
  virtual void ConvertToRGBA(u32* dest) const = 0;
};

class VcdSource final : public ChapterSource
{
public:
  explicit VcdSource(std::unique_ptr<CDImage> image) : m_image(std::move(image)), m_reader(m_image.get()) {}

  bool OpenChapter(u32 chapter) override
  {
    // Chapter N is the Video CD's Nth MPEG track, and track 1 is the disc's data track.
    return m_reader.OpenTrack(chapter + 1) && m_decoder.Open([this](u8* buffer, size_t) -> size_t {
      return m_reader.ReadPayload(buffer) ? Vcd::TrackReader::PAYLOAD_SIZE : 0;
    });
  }

  void CloseChapter() override { m_decoder.Close(); }
  bool DecodeFrame() override { return m_decoder.DecodeFrame(); }
  u32 GetWidth() const override { return m_decoder.GetWidth(); }
  u32 GetHeight() const override { return m_decoder.GetHeight(); }
  void ConvertToRGBA(u32* dest) const override { m_decoder.ConvertToRGBA(dest); }

  void GetFrameRate(u64* numerator, u64* denominator) const override
  {
    *numerator = VCD_FRAME_RATE_NUMERATOR;
    *denominator = VCD_FRAME_RATE_DENOMINATOR;
  }

  u32 GetSeekDigits() const override { return 2; }

private:
  std::unique_ptr<CDImage> m_image;
  Vcd::TrackReader m_reader;
  Mpeg1::VideoDecoder m_decoder;
};

class DvdSource final : public ChapterSource
{
public:
  // is_hard_disk tells a disc that is not a DVD at all, which may be a Video CD, from a DVD that cannot be read.
  bool Open(const char* path, Error* error, bool* is_hard_disk)
  {
    return m_image.Open(path, error, is_hard_disk) && m_titles.Open(&m_image, error);
  }

  bool OpenChapter(u32 chapter) override
  {
    return m_stream.OpenChapter(chapter) && m_decoder.Open([this](u8* buffer, size_t size) -> size_t {
      return m_stream.Read(buffer, size);
    });
  }

  void CloseChapter() override { m_decoder.Close(); }
  bool DecodeFrame() override { return m_decoder.DecodeFrame(); }
  u32 GetWidth() const override { return m_decoder.GetWidth(); }
  u32 GetHeight() const override { return m_decoder.GetHeight(); }
  void ConvertToRGBA(u32* dest) const override { m_decoder.ConvertToRGBA(dest); }

  void GetFrameRate(u64* numerator, u64* denominator) const override
  {
    const u32 period = m_decoder.GetFramePeriod();
    *numerator = period != 0 ? MPEG2_CLOCK_HZ : VCD_FRAME_RATE_NUMERATOR;
    *denominator = period != 0 ? period : VCD_FRAME_RATE_DENOMINATOR;
  }

  u32 GetSeekDigits() const override { return 3; }
  u32 GetChapterCount() const { return m_titles.GetChapterCount(); }

private:
  Dvd::Image m_image;
  Dvd::TitleSet m_titles;
  Dvd::VideoStreamReader m_stream{&m_titles};
  Mpeg2::VideoDecoder m_decoder;
};

std::unique_ptr<ChapterSource> s_source;
std::vector<u32> s_pixels;
u32 s_serial = 0; // Only counts up, so the GPU never mistakes a picture after a reset for one it already has

u32 s_chapter = 0;
bool s_playing = false;
bool s_open_pending = false; // The decoder has to be (re)opened at the start of the chapter
bool s_stream_ended = false;
u32 s_frames_decoded = 0;
u64 s_position_ticks = 0;    // Playback position when the player last started or stopped playing
u64 s_play_start_ticks = 0;

// The position only accumulates time that has passed, so it never exceeds the current tick count. A state is restored
// before the event timeline, so a start time ahead of now or a position beyond it cannot be rejected at load; both are
// limited here instead.
u64 GetPositionTicks()
{
  const u64 now = static_cast<u64>(System::GetGlobalTickCounter());
  const u64 elapsed = (s_playing && now > s_play_start_ticks) ? (now - s_play_start_ticks) : 0;
  return (s_position_ticks > now - elapsed) ? now : (s_position_ticks + elapsed);
}

// Frame k is shown from k / frame rate seconds on. The tick count stays integer, so there is no drift.
// The whole seconds and the remainder are scaled separately so the products stay within 64 bits.
u32 GetFrameIndex(u64 position_ticks)
{
  u64 numerator, denominator;
  s_source->GetFrameRate(&numerator, &denominator);
  // The tick rate follows the CPU clock setting and may be below the 27 MHz MPEG-2 clock, so the whole seconds are
  // limited before scaling: past this many seconds the index is beyond any frame count anyway.
  static constexpr u64 MAX_FRAME_INDEX = std::numeric_limits<u32>::max() - 1;
  const u64 ticks_per_second = static_cast<u64>(System::GetTicksPerSecond());
  const u64 seconds = position_ticks / ticks_per_second;
  if (seconds > (MAX_FRAME_INDEX * denominator) / numerator)
    return static_cast<u32>(MAX_FRAME_INDEX);

  const u64 seconds_frames = seconds * numerator;
  const u64 frames =
    (seconds_frames / denominator) +
    ((((seconds_frames % denominator) * ticks_per_second) + ((position_ticks % ticks_per_second) * numerator)) /
     (denominator * ticks_per_second));

  // The caller counts one more frame than the index.
  return static_cast<u32>(std::min<u64>(frames, MAX_FRAME_INDEX));
}

void ReopenChapter()
{
  s_open_pending = false;
  s_stream_ended = false;
  s_frames_decoded = 0;
  s_source->CloseChapter();

  if (!s_source->OpenChapter(s_chapter))
  {
    WARNING_LOG("Chapter {} of the external player's disc cannot be played", s_chapter);
    s_stream_ended = true;
    return;
  }

  // The chapter starts from black, not the last picture of the previous one.
  s_pixels.assign(static_cast<size_t>(s_source->GetWidth()) * s_source->GetHeight(), 0xFF000000u);
}

} // namespace

bool Initialize(const char* video_disc_path, Error* error)
{
  Shutdown();

  // A DVD is a hard-disk image in its CHD, which a Video CD's CHD never is.
  bool is_hard_disk = false;
  auto dvd = std::make_unique<DvdSource>();
  if (dvd->Open(video_disc_path, error, &is_hard_disk))
  {
    INFO_LOG("External player disc is a DVD with {} chapters", dvd->GetChapterCount());
    s_source = std::move(dvd);
    Reset();
    return true;
  }

  if (is_hard_disk)
  {
    // The disc is a DVD image, but not one that can be played.
    ERROR_LOG("External player DVD cannot be used: {}", error ? error->GetDescription() : std::string());
    return false;
  }

  Error::Clear(error);
  std::unique_ptr<CDImage> image = CDImage::Open(video_disc_path, false, error);
  if (!image)
    return false;

  s_source = std::make_unique<VcdSource>(std::move(image));
  Reset();
  return true;
}

u32 GetSeekDigits()
{
  return s_source ? s_source->GetSeekDigits() : 2;
}

void Reset()
{
  if (s_source)
    s_source->CloseChapter();
  s_pixels.clear();
  s_chapter = 0;
  s_playing = false;
  s_open_pending = false;
  s_stream_ended = false;
  s_frames_decoded = 0;
  s_position_ticks = 0;
  s_play_start_ticks = 0;
}

void Shutdown()
{
  Reset();
  s_source.reset();
}

void SetPlayerState(const DiscPlayer::State& state, bool chapter_selected)
{
  const u64 now = static_cast<u64>(System::GetGlobalTickCounter());
  s_position_ticks = GetPositionTicks();

  // A selected chapter starts at its beginning. Stopping also returns to the beginning of the chapter.
  if (chapter_selected || state.chapter != s_chapter)
  {
    s_chapter = state.chapter;
    s_position_ticks = 0;
    s_open_pending = (s_chapter != 0);
  }
  if (state.transport == DiscPlayer::Transport::Stopped)
  {
    s_position_ticks = 0;
    s_open_pending = (s_chapter != 0);
  }

  s_playing = (state.transport == DiscPlayer::Transport::Playing);
  s_play_start_ticks = now;
}

bool UpdateFrame(Frame* frame)
{
  if (!s_source || s_chapter == 0)
    return false;

  if (s_open_pending)
    ReopenChapter();

  // Decode up to the picture for the current playback position. Pictures that were skipped are decoded but never shown.
  // At the end of the chapter the last picture stays.
  const u32 target_frames = GetFrameIndex(GetPositionTicks()) + 1;
  bool decoded = false;
  while (!s_stream_ended && s_frames_decoded < target_frames)
  {
    if (s_source->DecodeFrame())
    {
      s_frames_decoded++;
      decoded = true;
    }
    else
    {
      s_stream_ended = true;
    }
  }

  if (decoded)
  {
    s_source->ConvertToRGBA(s_pixels.data());
    s_serial++;
  }

  if (s_frames_decoded == 0)
    return false;

  frame->pixels = s_pixels.data();
  frame->width = s_source->GetWidth();
  frame->height = s_source->GetHeight();
  frame->serial = s_serial;
  return true;
}

bool DoState(StateWrapper& sw)
{
  sw.Do(&s_chapter);
  sw.Do(&s_playing);
  sw.Do(&s_position_ticks);
  sw.Do(&s_play_start_ticks);
  if (sw.IsReading())
  {
    if (sw.HasError())
      return false;

    // The next picture request decodes from the start of the chapter up to the restored position.
    if (s_source)
      s_source->CloseChapter();
    s_pixels.clear();
    s_open_pending = (s_chapter != 0);
    s_stream_ended = false;
    s_frames_decoded = 0;
  }
  return !sw.HasError();
}

} // namespace KonamiTwinkleVideo
