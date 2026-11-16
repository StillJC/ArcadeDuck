// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "core/types.h"

/// Twinkle side of the IIDX Club null-modem link to a System 573 DDR cabinet.
/// DTR/RTS drive the peer's DSR/CTS; an unconnected port leaves the modem inputs low.
namespace KonamiTwinkleLink {

enum class Port : u8
{
  SIO1,
  UART2,
};

/// The DDR side of each Club generation joins the same session.
inline constexpr const char* CLUB_1_SESSION = "iidx-ddr-club-1";
inline constexpr const char* CLUB_2_SESSION = "iidx-ddr-club-2";

/// Attaches the link when System Link is enabled.
void Initialize(Port port);
void Reset();
void Shutdown();

/// Exchanges what both sides sent since the last frame.
void ProcessFrame();

/// True while System Link is enabled for this cabinet. The link's peer cannot be saved or restored, so save states
/// are refused meanwhile.
bool IsActive();

/// UART2 side: what the guest sends, and its modem outputs.
void OnUART2Transmit(u8 data);
void OnUART2ModemOutputs(bool dtr, bool rts);

} // namespace KonamiTwinkleLink
