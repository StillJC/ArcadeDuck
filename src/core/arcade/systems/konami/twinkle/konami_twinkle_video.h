// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/arcade/devices/video/disc_player.h"
#include "core/types.h"

class Error;

/// External video-disc playback driven by the player's chapter and transport state.
class StateWrapper;

namespace KonamiTwinkleVideo {

struct Frame
{
  const u32* pixels; // RGBA8
  u32 width;
  u32 height;
  u32 serial; // Changes whenever the picture does
};

/// Opens the external player's disc, a Video CD or a DVD, and fails if it is neither.
bool Initialize(const char* video_disc_path, Error* error);
void Reset();
void Shutdown();

/// The number of digits a chapter number has in the player's seek command with the opened disc: two for a Video CD
/// and three for a DVD.
u32 GetSeekDigits();

/// Called when a command changes the player's state. chapter_selected is set if the command selected a chapter, the
/// current one included.
void SetPlayerState(const DiscPlayer::State& state, bool chapter_selected);

/// Brings the picture up to the current emulated time. Returns false if there is none.
bool UpdateFrame(Frame* frame);

/// Chapter and playback position. The picture is decoded again from the start of the chapter after a load, so no
/// decoder state is saved.
bool DoState(StateWrapper& sw);

} // namespace KonamiTwinkleVideo
