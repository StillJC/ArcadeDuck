// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

// What a disc player on a serial link is doing, whatever protocol its commands arrive in. The picture follows this state.
namespace DiscPlayer {

enum class Transport : u8
{
  Stopped,
  Playing,
  Paused,
};

struct State
{
  bool powered = false;
  u32 chapter = 0; // 0 until a chapter has been selected
  Transport transport = Transport::Stopped;

  // Accepted chapter selections. Selecting the current chapter restarts it without changing anything else, so compare
  // this across a command. Not saved.
  u32 chapter_selections = 0;
};

// Whether a command changed anything the picture follows.
inline bool HasChanged(const State& before, const State& after)
{
  return (before.powered != after.powered || before.chapter != after.chapter || before.transport != after.transport ||
          before.chapter_selections != after.chapter_selections);
}

// Shared by the player devices' save states. Returns false for a transport value that does not exist.
template<typename Wrapper>
bool DoState(Wrapper& sw, State& state)
{
  u8 transport = static_cast<u8>(state.transport);
  sw.Do(&state.powered);
  sw.Do(&state.chapter);
  sw.Do(&transport);
  if (sw.IsReading())
  {
    if (transport > static_cast<u8>(Transport::Paused))
      return false;
    state.transport = static_cast<Transport>(transport);
  }
  return true;
}

inline void Play(State& state)
{
  // Playing from a stop starts at the first chapter if nothing has been selected.
  if (state.chapter == 0)
    state.chapter = 1;
  state.transport = Transport::Playing;
}

// Chapters are numbered from 1 and the highest is max_chapter. Returns false if the chapter does not exist.
inline bool SeekChapter(State& state, u32 chapter, u32 max_chapter)
{
  if (chapter == 0 || chapter > max_chapter)
    return false;

  // A chapter selected while stopped starts playing. A paused player stays paused.
  state.chapter = chapter;
  state.chapter_selections++;
  if (state.transport == Transport::Stopped)
    state.transport = Transport::Playing;
  return true;
}

} // namespace DiscPlayer
