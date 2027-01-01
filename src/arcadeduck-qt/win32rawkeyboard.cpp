// SPDX-FileCopyrightText: 2026 StillJC
// SPDX-License-Identifier: GPL-3.0-only

#include "win32rawkeyboard.h"

#include <QtCore/qchar.h>
#include <QtCore/qnamespace.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <vector>

namespace Win32RawKeyboard {
namespace {

constexpr const wchar_t* WINDOW_CLASS_NAME = L"ArcadeDuckRawKeyboard";

struct PhysicalKey
{
  HANDLE device;
  std::uint32_t scan; // Make code with the E0 and E1 prefixes.
  UINT virtual_key;
  std::uint32_t code; // Zero while the key is down but was not reported.
};

std::atomic_bool s_running{false};
std::atomic<HWND> s_focus_window{nullptr};
std::mutex s_shortcuts_mutex;
std::vector<std::uint32_t> s_shortcuts;

// Owning thread only.
HWND s_window = nullptr;
Callback s_callback = nullptr;
std::vector<PhysicalKey> s_keys;
// Keys that were already down when reading started or the focus returned. Their repeats are not presses; each is
// forgotten when it is released. Virtual keys, with left and right modifiers apart.
std::vector<UINT> s_ignored_keys;

constexpr UINT TO_UNICODE_KEEP_STATE = 4; // Leaves the keyboard's dead key state alone.

struct KeyTable
{
  HKL layout;
  UINT virtual_key;
  std::uint16_t entries[8]; // Indexed by Shift (1), Ctrl (2) and Alt (4).
};

std::vector<KeyTable> s_key_tables; // Owning thread only.

int TypeKey(UINT virtual_key, UINT scan_code, HKL layout, bool shift, bool control, bool alt, UINT flags,
            WCHAR (&chars)[8])
{
  BYTE state[256] = {};
  if (shift)
    state[VK_SHIFT] = state[VK_LSHIFT] = 0x80;
  if (control)
    state[VK_CONTROL] = state[VK_LCONTROL] = 0x80;
  if (alt)
    state[VK_MENU] = state[VK_RMENU] = 0x80;

  return ToUnicodeEx(virtual_key, scan_code, state, chars, static_cast<int>(std::size(chars)), flags, layout);
}

void ClearDeadKeyState(HKL layout)
{
  WCHAR chars[8] = {};
  TypeKey(VK_SPACE, 0x39, layout, false, false, false, 0, chars);
  TypeKey(VK_SPACE, 0x39, layout, false, false, false, 0, chars);
}

// What Qt's Windows key mapper records for a key with each modifier combination: the character it types, without Ctrl
// when that types nothing. It asks in this order with the dead key state carried along, so a dead key changes the
// entries after it, and bindings made through Qt carry the result.
std::uint32_t GetTableEntry(UINT virtual_key, UINT scan_code, HKL layout, bool shift, bool control, bool alt)
{
  const size_t index = (shift ? 1u : 0u) | (control ? 2u : 0u) | (alt ? 4u : 0u);
  for (const KeyTable& table : s_key_tables)
  {
    if (table.layout == layout && table.virtual_key == virtual_key)
      return table.entries[index];
  }

  // Qt builds the table after Windows has translated the key's first press, so a dead key is already pending then.
  KeyTable table = {layout, virtual_key, {}};
  ClearDeadKeyState(layout);
  WCHAR first[8] = {};
  TypeKey(virtual_key, scan_code, layout, shift, control, alt, 0, first);
  for (size_t i = 0; i < std::size(table.entries); i++)
  {
    const bool with_shift = (i & 1u) != 0;
    const bool with_control = (i & 2u) != 0;
    const bool with_alt = (i & 4u) != 0;

    WCHAR chars[8] = {};
    int length = TypeKey(virtual_key, scan_code, layout, with_shift, with_control, with_alt, 0, chars);
    if (length == 0 && with_control)
      length = TypeKey(virtual_key, scan_code, layout, with_shift, false, with_alt, 0, chars);

    const char16_t ch = (length != 0) ? QChar(static_cast<char16_t>(chars[0])).toUpper().unicode() : 0;
    table.entries[i] = (ch < 0x20 || ch == 0x7F) ? 0 : ch;
  }
  ClearDeadKeyState(layout);

  s_key_tables.push_back(table);
  return table.entries[index];
}

bool IsCodeHeld(std::uint32_t code)
{
  return std::any_of(s_keys.begin(), s_keys.end(), [code](const PhysicalKey& key) { return key.code == code; });
}

// Reports the release once no other physical key holds the same code. The key list is already updated when this is
// called, so a callback may safely change it.
void Release(std::uint32_t code, bool cancelled)
{
  if (code != 0 && s_callback && !IsCodeHeld(code))
    s_callback(code, false, cancelled);
}

void Forget(size_t index, bool cancelled)
{
  const std::uint32_t code = s_keys[index].code;
  s_keys.erase(s_keys.begin() + index);
  Release(code, cancelled);
}

bool IsShortcut(std::uint32_t code, bool shift, bool control, bool alt)
{
  const std::uint32_t key = code & ~static_cast<std::uint32_t>(Qt::KeyboardModifierMask);
  // Shift that was needed to type a symbol does not stop the shortcut for that symbol.
  const bool symbol = (key < 0x80 && !IsCharAlphaNumericW(static_cast<WCHAR>(key)));

  const std::lock_guard lock(s_shortcuts_mutex);
  return std::any_of(s_shortcuts.begin(), s_shortcuts.end(), [=](std::uint32_t shortcut) {
    const bool wants_shift = (shortcut & Qt::ShiftModifier) != 0;
    return (shortcut & ~static_cast<std::uint32_t>(Qt::KeyboardModifierMask)) == key &&
           ((shortcut & Qt::ControlModifier) != 0) == control && ((shortcut & Qt::AltModifier) != 0) == alt &&
           (wants_shift == shift || (!wants_shift && symbol));
  });
}

bool IsDown(UINT virtual_key)
{
  return std::any_of(s_keys.begin(), s_keys.end(),
                     [virtual_key](const PhysicalKey& key) { return key.virtual_key == virtual_key; }) ||
         (GetAsyncKeyState(static_cast<int>(virtual_key)) & 0x8000) != 0;
}

// The virtual key GetAsyncKeyState() knows a physical key by.
UINT SidedKey(const RAWKEYBOARD& data)
{
  const bool extended = (data.Flags & RI_KEY_E0) != 0;
  switch (data.VKey)
  {
    case VK_SHIFT:
      return MapVirtualKeyW(data.MakeCode, MAPVK_VSC_TO_VK_EX);
    case VK_CONTROL:
      return extended ? VK_RCONTROL : VK_LCONTROL;
    case VK_MENU:
      return extended ? VK_RMENU : VK_LMENU;
    default:
      return data.VKey;
  }
}

void IgnoreHeldKeys()
{
  s_ignored_keys.erase(std::remove_if(s_ignored_keys.begin(), s_ignored_keys.end(),
                                      [](UINT key) { return (GetAsyncKeyState(static_cast<int>(key)) & 0x8000) == 0; }),
                       s_ignored_keys.end());

  // From VK_BACK: the codes below it are mouse buttons. The unsided modifiers are covered by their sided ones.
  for (UINT key = VK_BACK; key < 0xFF; key++)
  {
    if (key != VK_SHIFT && key != VK_CONTROL && key != VK_MENU &&
        (GetAsyncKeyState(static_cast<int>(key)) & 0x8000) != 0 &&
        std::find(s_ignored_keys.begin(), s_ignored_keys.end(), key) == s_ignored_keys.end())
    {
      s_ignored_keys.push_back(key);
    }
  }
}

void ProcessKey(HANDLE device, const RAWKEYBOARD& data)
{
  // 0xFF marks the fake shift and prefix events the keyboard driver generates.
  if (data.MakeCode == KEYBOARD_OVERRUN_MAKE_CODE || data.VKey >= 0xFF)
    return;

  const bool extended = (data.Flags & RI_KEY_E0) != 0;
  const std::uint32_t scan =
    data.MakeCode | (extended ? 0x100u : 0u) | ((data.Flags & RI_KEY_E1) != 0 ? 0x200u : 0u);
  const auto it = std::find_if(s_keys.begin(), s_keys.end(), [device, scan](const PhysicalKey& key) {
    return key.device == device && key.scan == scan;
  });

  const auto ignored = std::find(s_ignored_keys.begin(), s_ignored_keys.end(), SidedKey(data));
  if ((data.Flags & RI_KEY_BREAK) != 0)
  {
    if (ignored != s_ignored_keys.end())
      s_ignored_keys.erase(ignored);
    if (it != s_keys.end())
      Forget(static_cast<size_t>(it - s_keys.begin()), false);
    return;
  }

  // Already down: the keyboard is repeating.
  if (it != s_keys.end() || ignored != s_ignored_keys.end())
    return;

  const HWND focus = s_focus_window.load(std::memory_order_acquire);
  std::uint32_t code = 0;
  if (focus && GetForegroundWindow() == focus)
  {
    const bool shift = IsDown(VK_SHIFT);
    const bool control = IsDown(VK_CONTROL);
    const bool alt = IsDown(VK_MENU);
    code = Translate(data.VKey, data.MakeCode, extended, shift, control, alt,
                     GetKeyboardLayout(GetWindowThreadProcessId(focus, nullptr)));
    if (code != 0 && IsShortcut(code, shift, control, alt))
      code = 0;
  }

  const bool already_held = (code != 0 && IsCodeHeld(code));
  s_keys.push_back({device, scan, data.VKey, code});
  if (code != 0 && !already_held)
    s_callback(code, true, false);
}

void RemoveDevice(HANDLE device)
{
  for (size_t i = 0; i < s_keys.size();)
  {
    if (s_keys[i].device == device)
      Forget(i, true);
    else
      i++;
  }
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
  if (message == WM_INPUT && s_callback)
  {
    RAWINPUT input;
    UINT size = sizeof(input);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &input, &size, sizeof(RAWINPUTHEADER)) !=
          static_cast<UINT>(-1) &&
        input.header.dwType == RIM_TYPEKEYBOARD)
    {
      ProcessKey(input.header.hDevice, input.data.keyboard);
    }
  }
  else if (message == WM_INPUT_DEVICE_CHANGE && wparam == GIDC_REMOVAL && s_callback)
  {
    RemoveDevice(reinterpret_cast<HANDLE>(lparam));
    return 0;
  }

  // WM_INPUT is passed on so that the system can clean up after it.
  return DefWindowProcW(window, message, wparam, lparam);
}

bool Register(HWND target, DWORD flags)
{
  RAWINPUTDEVICE device = {};
  device.usUsagePage = 0x01; // Generic desktop.
  device.usUsage = 0x06;     // Keyboard.
  device.dwFlags = flags;
  device.hwndTarget = target;
  return RegisterRawInputDevices(&device, 1, sizeof(device)) != FALSE;
}

} // namespace
} // namespace Win32RawKeyboard

bool Win32RawKeyboard::Start(Callback callback)
{
  if (s_window)
    return true;

  WNDCLASSW wc = {};
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpfnWndProc = WindowProc;
  wc.lpszClassName = WINDOW_CLASS_NAME;
  RegisterClassW(&wc); // Fails harmlessly when already registered.

  s_window = CreateWindowExW(0, WINDOW_CLASS_NAME, WINDOW_CLASS_NAME, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                             wc.hInstance, nullptr);
  if (!s_window)
    return false;

  s_callback = callback;

  // Without RIDEV_INPUTSINK, nothing is delivered while another program is in the foreground.
  if (!Register(s_window, RIDEV_DEVNOTIFY))
  {
    DestroyWindow(s_window);
    s_window = nullptr;
    s_callback = nullptr;
    return false;
  }

  IgnoreHeldKeys();
  s_running.store(true, std::memory_order_release);
  return true;
}

void Win32RawKeyboard::Stop()
{
  if (!s_window)
    return;

  s_running.store(false, std::memory_order_release);
  ReleaseAll();
  s_keys.clear();
  s_ignored_keys.clear();
  Register(nullptr, RIDEV_REMOVE);
  DestroyWindow(s_window);
  s_window = nullptr;
  s_callback = nullptr;
}

bool Win32RawKeyboard::IsRunning()
{
  return s_running.load(std::memory_order_acquire);
}

void Win32RawKeyboard::SetFocusWindow(HWND window)
{
  s_focus_window.store(window, std::memory_order_release);
}

void Win32RawKeyboard::SetShortcuts(std::vector<std::uint32_t> shortcuts)
{
  const std::lock_guard lock(s_shortcuts_mutex);
  s_shortcuts = std::move(shortcuts);
}

void Win32RawKeyboard::ReleaseAll()
{
  for (size_t i = 0; i < s_keys.size(); i++)
  {
    const std::uint32_t code = s_keys[i].code;
    s_keys[i].code = 0;
    Release(code, true);
  }
}

void Win32RawKeyboard::Resync()
{
  if (!s_window)
    return;

  // Input already waiting arrived with the focus: take it as ordinary presses before looking at what is held.
  MSG message;
  while (PeekMessageW(&message, s_window, WM_INPUT, WM_INPUT, PM_REMOVE))
    DispatchMessageW(&message);

  for (size_t i = 0; i < s_keys.size();)
  {
    // A key held through the focus change stays known, so that its repeats do not press it again.
    if ((GetAsyncKeyState(static_cast<int>(s_keys[i].virtual_key)) & 0x8000) != 0)
    {
      i++;
      continue;
    }

    Forget(i, true);
  }

  IgnoreHeldKeys();
}

std::uint32_t Win32RawKeyboard::Translate(UINT virtual_key, UINT scan_code, bool extended, bool shift, bool control,
                                          bool alt, HKL layout)
{
  const std::uint32_t keypad = static_cast<std::uint32_t>(Qt::KeypadModifier);

  // The navigation block shares virtual keys with the keypad; only the block's own keys are extended.
  const bool on_keypad = !extended && scan_code >= 0x47 && scan_code <= 0x53;
  const auto navigation = [on_keypad](int key) {
    return static_cast<std::uint32_t>(key) | (on_keypad ? static_cast<std::uint32_t>(Qt::KeypadModifier) : 0u);
  };

  // Windows keeps these combinations for itself (switching and closing windows, system and context menus), and Qt
  // never delivers them.
  const bool system_key = alt && !control;
  if (system_key && (virtual_key == VK_TAB || virtual_key == VK_ESCAPE || virtual_key == VK_SPACE ||
                     (virtual_key == VK_F4 && !shift)))
  {
    return 0;
  }
  if (shift && !control && !alt && virtual_key == VK_F10)
    return 0;

  switch (virtual_key)
  {
    case VK_INSERT:
      return navigation(Qt::Key_Insert);
    case VK_DELETE:
      return navigation(Qt::Key_Delete);
    case VK_HOME:
      return navigation(Qt::Key_Home);
    case VK_END:
      return navigation(Qt::Key_End);
    case VK_PRIOR:
      return navigation(Qt::Key_PageUp);
    case VK_NEXT:
      return navigation(Qt::Key_PageDown);
    case VK_LEFT:
      return navigation(Qt::Key_Left);
    case VK_UP:
      return navigation(Qt::Key_Up);
    case VK_RIGHT:
      return navigation(Qt::Key_Right);
    case VK_DOWN:
      return navigation(Qt::Key_Down);
    case VK_CLEAR:
      return navigation(Qt::Key_Clear);
    case VK_RETURN:
      return extended ? (static_cast<std::uint32_t>(Qt::Key_Enter) | keypad) : Qt::Key_Return;
    case VK_MULTIPLY:
      return Qt::Key_Asterisk | keypad;
    case VK_ADD:
      return Qt::Key_Plus | keypad;
    case VK_SEPARATOR:
      return Qt::Key_Comma | keypad;
    case VK_SUBTRACT:
      return Qt::Key_Minus | keypad;
    case VK_DIVIDE:
      return Qt::Key_Slash | keypad;
    case VK_BACK:
      return Qt::Key_Backspace;
    case VK_TAB:
      return shift ? Qt::Key_Backtab : Qt::Key_Tab;
    case VK_SHIFT:
      return Qt::Key_Shift;
    case VK_CONTROL:
      return Qt::Key_Control;
    case VK_MENU:
      // Both Alt keys, AltGr included.
      return Qt::Key_Alt;
    case VK_PAUSE:
      return Qt::Key_Pause;
    case VK_CANCEL:
      return Qt::Key_Cancel;
    case VK_CAPITAL:
      return Qt::Key_CapsLock;
    case VK_ESCAPE:
      return Qt::Key_Escape;
    case VK_SPACE:
      return Qt::Key_Space;
    case VK_SELECT:
      return Qt::Key_Select;
    case VK_PRINT:
      return Qt::Key_Printer;
    case VK_EXECUTE:
      return Qt::Key_Execute;
    case VK_SNAPSHOT:
      return Qt::Key_Print;
    case VK_HELP:
      return Qt::Key_Help;
    case VK_LWIN:
    case VK_RWIN:
      return Qt::Key_Meta;
    case VK_APPS:
      return Qt::Key_Menu;
    case VK_SLEEP:
      return Qt::Key_Sleep;
    case VK_ZOOM:
      return Qt::Key_Zoom;
    case VK_NUMLOCK:
      return Qt::Key_NumLock;
    case VK_SCROLL:
      return Qt::Key_ScrollLock;
    case VK_BROWSER_BACK:
      return Qt::Key_Back;
    case VK_BROWSER_FORWARD:
      return Qt::Key_Forward;
    case VK_BROWSER_REFRESH:
      return Qt::Key_Refresh;
    case VK_BROWSER_STOP:
      return Qt::Key_Stop;
    case VK_BROWSER_SEARCH:
      return Qt::Key_Search;
    case VK_BROWSER_FAVORITES:
      return Qt::Key_Favorites;
    case VK_BROWSER_HOME:
      return Qt::Key_HomePage;
    case VK_VOLUME_MUTE:
      return Qt::Key_VolumeMute;
    case VK_VOLUME_DOWN:
      return Qt::Key_VolumeDown;
    case VK_VOLUME_UP:
      return Qt::Key_VolumeUp;
    case VK_MEDIA_NEXT_TRACK:
      return Qt::Key_MediaNext;
    case VK_MEDIA_PREV_TRACK:
      return Qt::Key_MediaPrevious;
    case VK_MEDIA_STOP:
      return Qt::Key_MediaStop;
    case VK_MEDIA_PLAY_PAUSE:
      return Qt::Key_MediaTogglePlayPause;
    case VK_LAUNCH_MAIL:
      return Qt::Key_LaunchMail;
    case VK_LAUNCH_MEDIA_SELECT:
      return Qt::Key_LaunchMedia;
    case VK_LAUNCH_APP1:
      return Qt::Key_Launch0;
    case VK_LAUNCH_APP2:
      return Qt::Key_Launch1;
    default:
      break;
  }

  if (virtual_key >= VK_NUMPAD0 && virtual_key <= VK_NUMPAD9)
    return (Qt::Key_0 + (virtual_key - VK_NUMPAD0)) | keypad;
  if (virtual_key >= VK_F1 && virtual_key <= VK_F24)
    return Qt::Key_F1 + (virtual_key - VK_F1);

  // Everything else depends on the layout. A press that only starts a dead key sequence is not a key press to Qt,
  // except with Alt alone, which Windows sends as a system key.
  // The table is looked up first: like Qt's, it is built at the key's first press, dead or not.
  std::uint32_t ch = GetTableEntry(virtual_key, scan_code, layout, shift, control, alt);
  WCHAR message_chars[8] = {};
  const int message_length =
    TypeKey(virtual_key, scan_code, layout, shift, control, alt, TO_UNICODE_KEEP_STATE, message_chars);
  if (message_length < 0 && !system_key)
    return 0;

  if (ch == 0)
  {
    // No table entry: Qt takes the character the key message carries, or else the key's unmodified one.
    if (message_length > 0)
    {
      ch = message_chars[0];
    }
    else
    {
      const UINT mapped = MapVirtualKeyExW(virtual_key, MAPVK_VK_TO_CHAR, layout);
      if ((mapped & 0x80000000u) == 0) // Not a dead key.
        ch = mapped;
    }

    // Latin-1 only, with Ctrl turning control characters (and nothing at all) into the symbols from @ on.
    if (ch > 0xFF)
      ch = 0;
    else if (ch >= 'a' && ch <= 'z')
      ch -= 'a' - 'A';
    if (control && ch < 0x20)
      ch += '@';
    return ch;
  }

  // Qt reports an asterisk typed by these punctuation keys (French, Belgian) as a keypad key.
  if (((virtual_key == VK_OEM_1 || virtual_key == VK_OEM_5) && ch == '*') || virtual_key == VK_DECIMAL ||
      virtual_key == 0xC2) // 0xC2: the Brazilian keypad's separator.
    return ch | keypad;

  return ch;
}
