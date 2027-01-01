// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "common/windows_headers.h"

#include <objbase.h>

#include "iasiodrv.h"

#include <string>
#include <vector>

class Error;

// The installed ASIO drivers. Separate from the stream so that it can be tested with a driver of its own.
namespace ASIODriverList {

struct Entry
{
  std::string name;
  std::string description;
};

std::vector<Entry> Enumerate();

// Creates the named driver on the calling thread, which must have COM in a single-threaded apartment. The caller
// releases it on the same thread.
IASIO* Create(const std::string& name, Error* error);

} // namespace ASIODriverList
