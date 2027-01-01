// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "asio_driver.h"

#include "common/error.h"
#include "common/string_util.h"

#include <iterator>

namespace {

// Drivers register themselves here, one key per driver with its class identifier.
constexpr const wchar_t* DRIVERS_KEY = L"SOFTWARE\\ASIO";

std::wstring ReadString(HKEY root, const wchar_t* subkey, const wchar_t* value)
{
  wchar_t buffer[256];
  DWORD size = sizeof(buffer);
  if (RegGetValueW(root, subkey, value, RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS)
    return {};

  return buffer;
}

} // namespace

std::vector<ASIODriverList::Entry> ASIODriverList::Enumerate()
{
  std::vector<Entry> ret;
  HKEY drivers;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, DRIVERS_KEY, 0, KEY_READ, &drivers) != ERROR_SUCCESS)
    return ret;

  wchar_t name[256];
  for (DWORD index = 0;; index++)
  {
    DWORD length = static_cast<DWORD>(std::size(name));
    if (RegEnumKeyExW(drivers, index, name, &length, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
      break;

    if (ReadString(drivers, name, L"CLSID").empty())
      continue;

    const std::wstring description = ReadString(drivers, name, L"Description");
    ret.push_back({StringUtil::WideStringToUTF8String(name),
                   StringUtil::WideStringToUTF8String(description.empty() ? std::wstring(name) : description)});
  }

  RegCloseKey(drivers);
  return ret;
}

IASIO* ASIODriverList::Create(const std::string& name, Error* error)
{
  const std::wstring key = std::wstring(DRIVERS_KEY) + L"\\" + StringUtil::UTF8StringToWideString(name);
  const std::wstring clsid_string = ReadString(HKEY_LOCAL_MACHINE, key.c_str(), L"CLSID");
  CLSID clsid;
  if (clsid_string.empty() || FAILED(CLSIDFromString(clsid_string.c_str(), &clsid)))
  {
    Error::SetStringFmt(error, "ASIO driver '{}' is not registered", name);
    return nullptr;
  }

  // ASIO drivers use their class identifier as the interface identifier.
  void* driver = nullptr;
  const HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, &driver);
  if (FAILED(hr) || !driver)
  {
    Error::SetHResult(error, "Failed to load the ASIO driver: ", hr);
    return nullptr;
  }

  return static_cast<IASIO*>(driver);
}
