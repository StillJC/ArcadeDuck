// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "common/types.h"

#include <cstring>

// Buffer size choice and sample conversion for ASIO output. Kept free of the driver interface.
namespace ASIOFormat {

// The values of ASIOSampleType for the little-endian formats written here.
enum : s32
{
  INT16_LSB = 16,
  INT24_LSB = 17,
  INT32_LSB = 18,
  FLOAT32_LSB = 19,
  INT32_LSB16 = 24,
  INT32_LSB18 = 25,
  INT32_LSB20 = 26,
  INT32_LSB24 = 27,
};

// Picks a buffer size the driver accepts. `requested` is in frames, zero for the driver's preferred size.
// A granularity of -1 means powers of two, a positive one steps from the minimum.
inline s32 SelectBufferFrames(s32 requested, s32 minimum, s32 maximum, s32 preferred, s32 granularity)
{
  if (requested <= 0 || minimum <= 0 || maximum < minimum)
    return preferred;

  s32 frames = (requested < minimum) ? minimum : ((requested > maximum) ? maximum : requested);
  if (granularity == -1)
  {
    s32 size = 1;
    while (size < frames)
      size *= 2;
    frames = (size > maximum) ? (size / 2) : size;
  }
  else if (granularity > 0)
  {
    frames = minimum + ((frames - minimum + granularity - 1) / granularity) * granularity;
    if (frames > maximum)
      frames -= granularity;
  }
  else if (frames != minimum && frames != maximum)
  {
    // No step is given, so only the sizes the driver named are known to work.
    return preferred;
  }

  return frames;
}

// Zero for a format that is not written here.
inline u32 BytesPerSample(s32 type)
{
  switch (type)
  {
    case INT16_LSB:
      return 2;
    case INT24_LSB:
      return 3;
    case INT32_LSB:
    case FLOAT32_LSB:
    case INT32_LSB16:
    case INT32_LSB18:
    case INT32_LSB20:
    case INT32_LSB24:
      return 4;
    default:
      return 0;
  }
}

// Writes one channel of interleaved stereo 16-bit frames in the driver's format.
inline void WriteChannel(void* dest, s32 type, const s16* stereo, u32 channel, u32 frames)
{
  const s16* src = stereo + channel;
  u8* out = static_cast<u8*>(dest);
  const u32 size = BytesPerSample(type);
  for (u32 i = 0; i < frames; i++, src += 2, out += size)
  {
    const s32 sample = *src;
    if (type == FLOAT32_LSB)
    {
      const float value = static_cast<float>(sample) / 32768.0f;
      std::memcpy(out, &value, sizeof(value));
      continue;
    }

    // The number of bits the value occupies, counted from the low end of the word.
    const u32 bits = (type == INT16_LSB) ? 16 :
                     (type == INT24_LSB) ? 24 :
                     (type == INT32_LSB) ? 32 :
                     (type == INT32_LSB16) ? 16 :
                     (type == INT32_LSB18) ? 18 :
                     (type == INT32_LSB20) ? 20 :
                                             24;
    const u32 value = static_cast<u32>(sample) << (bits - 16);
    std::memcpy(out, &value, size);
  }
}

} // namespace ASIOFormat
