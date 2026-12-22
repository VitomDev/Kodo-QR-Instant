#pragma once

#include "core/image.h"

#include <windows.h>

#include <optional>
#include <string>
#include <string_view>

namespace kodo {

// Puts Unicode text on the clipboard. Another application may hold the
// clipboard open for a moment, so opening is retried briefly. `secret` keeps
// it out of the clipboard history (Win+V) and its copy on other devices.
bool SetClipboardText(HWND owner, std::wstring_view text, bool secret = false);

std::optional<std::wstring> GetClipboardText(HWND owner);

// Puts an image on the clipboard both as a bitmap (CF_DIB) and as PNG, which
// keeps it sharp in apps that understand it (browsers, Office, chat apps).
bool SetClipboardImage(HWND owner, const BgraImage& image, bool secret = false);

// The text in a CF_UNICODETEXT block of `bytes` bytes, which another program
// may have left without its final zero.
std::wstring_view ClipboardBlockText(const void* block, size_t bytes);

}  // namespace kodo
