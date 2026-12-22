#pragma once

#include <string>
#include <string_view>

namespace kodo {

// Only http and https links are offered to open: other schemes in a QR code
// could start arbitrary programs or files.
bool IsWebLink(std::wstring_view text);

// The site a web link really goes to ("bit.ly"), read as browsers do (the
// WHATWG URL standard) and without user info or port. An international name
// is given with its own letters ("münchen.de"), or as "xn--..." when they
// could be mistaken for others. Empty when browsers would refuse the link.
std::wstring LinkHost(std::wstring_view link);
// Why a link deserves a second look before opening it (short links hide
// their destination, look-alike letters, bare IP addresses...), or empty.
std::wstring LinkWarning(std::wstring_view link);

}  // namespace kodo
