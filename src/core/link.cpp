#include "core/link.h"

#include "core/payload.h"
#include "core/text.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <optional>
#include <vector>

namespace kodo {

namespace {

bool IsDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool IsSlash(wchar_t c) { return c == L'/' || c == L'\\'; }  // the same to browsers
bool IsAsciiText(std::wstring_view text) {
    return std::all_of(text.begin(), text.end(), [](wchar_t c) { return c < 0x80; });
}

// --- Punycode (RFC 3492) ---------------------------------------------------------

constexpr uint32_t kBase = 36, kTMin = 1, kTMax = 26, kSkew = 38, kDamp = 700, kInitialBias = 72, kInitialN = 128;

uint32_t Adapt(uint32_t delta, uint32_t count, bool first) {
    delta = first ? delta / kDamp : delta / 2;
    delta += delta / count;
    uint32_t k = 0;
    for (; delta > (kBase - kTMin) * kTMax / 2; k += kBase) delta /= kBase - kTMin;
    return k + (kBase - kTMin + 1) * delta / (delta + kSkew);
}

uint32_t Threshold(uint32_t k, uint32_t bias) { return k <= bias ? kTMin : k >= bias + kTMax ? kTMax : k - bias; }

std::u32string ToCodePoints(std::wstring_view text) {
    std::u32string result;
    for (size_t i = 0; i < text.size(); ++i) {
        if (IS_HIGH_SURROGATE(text[i]) && i + 1 < text.size() && IS_LOW_SURROGATE(text[i + 1])) {
            result += static_cast<char32_t>(0x10000 + ((text[i] - 0xD800) << 10) + (text[i + 1] - 0xDC00));
            ++i;
        } else {
            result += static_cast<char32_t>(text[i]);
        }
    }
    return result;
}

std::wstring FromCodePoints(const std::u32string& text) {
    std::wstring result;
    for (const char32_t c : text) {
        if (c >= 0x10000) {
            result += static_cast<wchar_t>(0xD800 + ((c - 0x10000) >> 10));
            result += static_cast<wchar_t>(0xDC00 + ((c - 0x10000) & 0x3FF));
        } else {
            result += static_cast<wchar_t>(c);
        }
    }
    return result;
}

// "münchen" to "xn--mnchen-3ya". A label is at most 63 characters, so nothing
// overflows for one that can exist; longer ones are cut by the caller.
std::wstring EncodeLabel(std::wstring_view label) {
    if (IsAsciiText(label)) return std::wstring(label);
    const std::u32string input = ToCodePoints(label);
    std::wstring output = L"xn--";
    for (const char32_t c : input) {
        if (c < 0x80) output += static_cast<wchar_t>(c);
    }
    const uint32_t basic = static_cast<uint32_t>(output.size() - 4);
    if (basic > 0) output += L'-';
    uint32_t n = kInitialN, delta = 0, bias = kInitialBias;
    for (uint32_t handled = basic; handled < input.size();) {
        uint32_t next = UINT32_MAX;
        for (const char32_t c : input) {
            if (c >= n) next = std::min(next, static_cast<uint32_t>(c));
        }
        delta += (next - n) * (handled + 1);
        n = next;
        for (const char32_t c : input) {
            if (c < n) ++delta;
            if (c != n) continue;
            uint32_t q = delta;
            for (uint32_t k = kBase;; k += kBase) {
                const uint32_t t = Threshold(k, bias);
                const uint32_t digit = q < t ? q : t + (q - t) % (kBase - t);
                output += static_cast<wchar_t>(digit < 26 ? L'a' + digit : L'0' + digit - 26);
                if (q < t) break;
                q = (q - t) / (kBase - t);
            }
            bias = Adapt(delta, handled + 1, handled == basic);
            delta = 0;
            ++handled;
        }
        ++delta;
        ++n;
    }
    return output;
}

// The part after "xn--"; nothing when it isn't Punycode.
std::optional<std::wstring> DecodeLabel(std::wstring_view encoded) {
    std::u32string output;
    if (const size_t dash = encoded.rfind(L'-'); dash != std::wstring_view::npos) {
        for (const wchar_t c : encoded.substr(0, dash)) output += static_cast<char32_t>(c);
        encoded.remove_prefix(dash + 1);
    }
    uint32_t n = kInitialN, bias = kInitialBias;
    uint64_t i = 0;
    for (size_t at = 0; at < encoded.size();) {
        const uint64_t before = i;
        uint64_t weight = 1;
        for (uint32_t k = kBase;; k += kBase) {
            if (at == encoded.size()) return std::nullopt;
            const wchar_t c = encoded[at++];
            const uint32_t digit = c >= L'a' && c <= L'z' ? c - L'a' : IsDigit(c) ? c - L'0' + 26 : kBase;
            if (digit == kBase) return std::nullopt;
            i += digit * weight;
            const uint32_t t = Threshold(k, bias);
            if (digit < t) break;
            weight *= kBase - t;
            if (i > UINT32_MAX || weight > UINT32_MAX) return std::nullopt;
        }
        const uint32_t count = static_cast<uint32_t>(output.size()) + 1;
        if (i - before > UINT32_MAX) return std::nullopt;
        bias = Adapt(static_cast<uint32_t>(i - before), count, before == 0);
        if (i / count > 0x10FFFF - n) return std::nullopt;
        n += static_cast<uint32_t>(i / count);
        i %= count;
        if (n >= 0xD800 && n <= 0xDFFF) return std::nullopt;
        output.insert(output.begin() + static_cast<std::ptrdiff_t>(i), static_cast<char32_t>(n));
        ++i;
    }
    return FromCodePoints(output);
}

// --- International names -------------------------------------------------------------

std::wstring Normalize(NORM_FORM form, const std::wstring& text) {
    if (text.empty()) return {};
    int size = NormalizeString(form, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring result(static_cast<size_t>(size), L'\0');
    size = NormalizeString(form, text.data(), static_cast<int>(text.size()), result.data(), size);
    if (size <= 0) return {};
    result.resize(static_cast<size_t>(size));
    return result;
}

// Characters browsers drop from a host: soft hyphens, zero-width spaces,
// variation selectors.
bool IsIgnored(wchar_t c) {
    return c == 0x00AD || c == 0x034F || c == 0x200B || c == 0x2060 || c == 0xFEFF || (c >= 0x180B && c <= 0x180D) ||
           (c >= 0xFE00 && c <= 0xFE0F);
}

// Full-width letters and dots to plain ones, upper case to lower. Empty for
// text that isn't valid Unicode.
std::wstring MapHost(std::wstring host) {
    std::erase_if(host, IsIgnored);
    for (auto& c : host) {
        if (c == 0x3002) c = L'.';  // 。, which stays itself in NFKC
    }
    host = Normalize(NormalizationKC, host);
    if (host.empty()) return {};
    std::wstring lower(host.size(), L'\0');
    LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, host.data(), static_cast<int>(host.size()), lower.data(),
                  static_cast<int>(lower.size()), nullptr, nullptr, 0);
    lower = Normalize(NormalizationKC, lower);
    for (auto& c : lower) {
        if (c == 0x3002) c = L'.';  // from ｡
    }
    return lower;
}

bool IsForbidden(wchar_t c) {
    if (c <= 0x20 || c == 0x7F) return true;
    if (c < 0x80) return wcschr(L"#/:<>?@[\\]^|%", c) != nullptr;
    // Unpaired or broken text, invisible marks and those that turn it around.
    return c <= 0x9F || c == 0xFFFD || (c >= 0x200E && c <= 0x200F) || (c >= 0x2028 && c <= 0x202E) || (c >= 0x2061 && c <= 0x206F) ||
           (c >= 0xE000 && c <= 0xF8FF);
}

std::vector<std::wstring> SplitLabels(const std::wstring& host) {
    std::vector<std::wstring> labels;
    size_t start = 0;
    for (;;) {
        const size_t dot = host.find(L'.', start);
        labels.push_back(host.substr(start, dot == std::wstring::npos ? dot : dot - start));
        if (dot == std::wstring::npos) return labels;
        start = dot + 1;
    }
}

// Names worth imitating with an accent ("pаypál"). In other names accents are
// just how the name is written.
bool ImitatesKnownName(const std::wstring& label) {
    static constexpr const wchar_t* kKnown[] = {
        L"adobe", L"airbnb", L"aliexpress", L"amazon", L"apple", L"bbva", L"binance", L"booking", L"caixabank", L"coinbase",
        L"correos", L"discord", L"dhl", L"dropbox", L"ebay", L"facebook", L"fedex", L"github", L"gmail", L"google", L"icloud",
        L"instagram", L"linkedin", L"mastercard", L"microsoft", L"netflix", L"office", L"outlook", L"paypal", L"revolut",
        L"roblox", L"santander", L"spotify", L"steam", L"telegram", L"tiktok", L"twitch", L"twitter", L"visa", L"whatsapp",
        L"yahoo", L"youtube"};
    std::wstring plain;
    for (const wchar_t c : Normalize(NormalizationKD, label)) {
        if (c >= 0x0300 && c <= 0x036F) continue;
        switch (c) {
            case 0x0131: plain += L'i'; break;  // ı
            case 0x0142: plain += L'l'; break;  // ł
            case 0x00F8: plain += L'o'; break;  // ø
            case 0x0111: plain += L'd'; break;  // đ
            case 0x0127: plain += L'h'; break;  // ħ
            case 0x0167: plain += L't'; break;  // ŧ
            case 0x0138: plain += L'k'; break;  // ĸ
            default: plain += c;
        }
    }
    size_t start = 0;
    while (start <= plain.size()) {
        const size_t end = std::min(plain.find(L'-', start), plain.size());
        const std::wstring_view word = std::wstring_view(plain).substr(start, end - start);
        if (std::any_of(std::begin(kKnown), std::end(kKnown), [&](const wchar_t* name) { return word == name; })) return true;
        start = end + 1;
    }
    return false;
}

// Whether every letter of a word in another alphabet looks like a Latin one,
// as in "раураӏ" (Cyrillic).
bool AllLookLatin(const std::wstring& label) {
    static constexpr wchar_t kLookalikes[] =
        L"\u0430\u0441\u0501\u0435\u04BB\u0456\u0458\u04CF\u043E\u0440\u051B\u0455\u051D\u0445\u0443\u044A\u044C\u04BD\u043F\u0433\u0475\u0461"  // Cyrillic
        L"\u03B1\u03B9\u03BA\u03BD\u03C1\u03C5\u03C9\u03B7\u03BF\u03C4\u03C7\u03B3\u03B5"                                                      // Greek
        L"\u0561\u0563\u0566\u0567\u056C\u0570\u0575\u0578\u057D\u0582\u0585\u0584";                                                            // Armenian
    return std::all_of(label.begin(), label.end(), [](wchar_t c) { return c < 0x80 || wcschr(kLookalikes, c) != nullptr; });
}

// Whether a label (in its own letters) could be taken for another one. A name
// in one alphabet is ordinary; Japanese, Chinese and Korean mix with Latin.
bool IsMisleading(const std::wstring& label, bool internationalTld) {
    if (IsAsciiText(label)) return false;
    for (size_t i = 0; i < label.size(); ++i) {
        const wchar_t c = label[i];
        // Letters of phonetic alphabets ("ɡ", "ɑ"), but not the "ə" of Azerbaijani.
        if ((c >= 0x0250 && c <= 0x02AF && c != 0x0259) || (c >= 0x1D00 && c <= 0x1DBF) || (c >= 0x2C60 && c <= 0x2C7F) ||
            (c >= 0xA720 && c <= 0xA7FF) || (c >= 0xAB30 && c <= 0xAB6F)) {
            return true;
        }
        if (c >= 0x0300 && c <= 0x036F) return true;  // marks that make no letter of their own
        // Symbols, some of which look like a slash or a dot. Letters have
        // their alphabet; what follows is the punctuation names do use.
        WORD type = 0;
        GetStringTypeW(CT_CTYPE1, &c, 1, &type);
        const bool letter = (type & (C1_ALPHA | C1_DIGIT)) != 0;
        const bool catalan = c == 0x00B7 && i > 0 && i + 1 < label.size() && label[i - 1] == L'l' && label[i + 1] == L'l';
        const bool japanese = c == 0x30FB || c == 0x30FC || (c >= 0x3005 && c <= 0x3007);
        if (c >= 0x80 && !letter && !catalan && !japanese && (c & 0xF800) != 0xD800) {
            WORD kind = 0;
            GetStringTypeW(CT_CTYPE3, &c, 1, &kind);
            if (!(kind & (C3_NONSPACING | C3_DIACRITIC | C3_VOWELMARK))) return true;
        }
    }
    wchar_t scripts[256]{};
    if (GetStringScripts(0, label.data(), static_cast<int>(label.size()), scripts, static_cast<int>(std::size(scripts))) <= 0) return true;
    bool latin = false, eastAsian = false;
    int others = 0;
    std::wstring_view list = scripts;
    while (!list.empty()) {
        const std::wstring_view script = list.substr(0, list.find(L';'));
        list.remove_prefix(std::min(list.size(), script.size() + 1));
        if (script == L"Latn") {
            latin = true;
        } else if (script == L"Hani" || script == L"Hira" || script == L"Kana" || script == L"Hang" || script == L"Bopo") {
            eastAsian = true;
        } else if (!script.empty()) {
            ++others;
        }
    }
    if (others > 1 || (others == 1 && (latin || eastAsian))) return true;
    if (others == 0 && !latin && !eastAsian) return true;  // symbols only
    if (others == 1) return !internationalTld && AllLookLatin(label);
    return !eastAsian && ImitatesKnownName(label);
}

// --- Numeric addresses ----------------------------------------------------------------

std::optional<uint64_t> ParseNumber(std::wstring_view text) {
    if (text.empty()) return std::nullopt;
    uint32_t base = 10;
    if (text.size() >= 2 && text[0] == L'0' && text[1] == L'x') {
        base = 16;
        text.remove_prefix(2);
    } else if (text.size() >= 2 && text[0] == L'0') {
        base = 8;
        text.remove_prefix(1);
    }
    uint64_t value = 0;
    for (const wchar_t c : text) {
        const uint32_t digit = IsDigit(c) ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : 99;
        if (digit >= base) return std::nullopt;
        value = std::min<uint64_t>(value * base + digit, 1ULL << 40);  // too large anyway
    }
    return value;
}

// A host ending in a number is an address, never a name.
bool EndsInNumber(const std::wstring& host) {
    const std::wstring last = host.substr(host.rfind(L'.') + 1);
    if (last.empty()) return false;
    return std::all_of(last.begin(), last.end(), IsDigit) || (last.starts_with(L"0x") && ParseNumber(last));
}

// "0x7f.1", "2130706433" or "127.0.0.1" to "127.0.0.1".
std::optional<std::wstring> ParseIpv4(const std::wstring& host) {
    const std::vector<std::wstring> parts = SplitLabels(host);
    if (parts.size() > 4) return std::nullopt;
    uint64_t address = 0;
    for (size_t i = 0; i < parts.size(); ++i) {
        const auto number = ParseNumber(parts[i]);
        if (!number) return std::nullopt;
        if (i + 1 < parts.size()) {
            if (*number > 255) return std::nullopt;
            address |= *number << (8 * (3 - i));
        } else {
            if (*number >= 1ULL << (8 * (5 - parts.size()))) return std::nullopt;
            address |= *number;
        }
    }
    std::wstring text;
    for (int shift = 24; shift >= 0; shift -= 8) text += (text.empty() ? L"" : L".") + std::to_wstring((address >> shift) & 255);
    return text;
}

// --- Links -----------------------------------------------------------------------------

struct Target {
    std::wstring host;        // empty: browsers refuse it
    bool ip = false;
    bool userInfo = false;    // something before an @
    bool disguised = false;   // written so that people read another place
    bool misleading = false;  // look-alike letters
};

Target ParseTarget(std::wstring_view link) {
    Target target;
    const std::wstring text = Trim(link);
    size_t start = text.find(L':');
    if (start == std::wstring::npos) return target;
    ++start;
    // Any number of slashes, of either kind, comes before the host.
    size_t slashes = start;
    while (slashes < text.size() && IsSlash(text[slashes])) ++slashes;
    target.disguised = text.substr(start, slashes - start) != L"//";
    start = slashes;
    const size_t end = std::min(text.find_first_of(L"/\\?#", start), text.size());
    if (end < text.size() && text[end] == L'\\') target.disguised = true;

    std::wstring host = text.substr(start, end - start);
    if (const size_t at = host.rfind(L'@'); at != std::wstring::npos) {
        target.userInfo = true;
        host.erase(0, at + 1);
    }
    const bool ipv6 = !host.empty() && host.front() == L'[';
    const size_t bracket = ipv6 ? host.find(L']') : 0;
    if (bracket == std::wstring::npos) return target;
    if (const size_t colon = host.find(L':', bracket); colon != std::wstring::npos) {
        const std::wstring_view port = std::wstring_view(host).substr(colon + 1);
        uint32_t number = 0;
        for (const wchar_t c : port) {
            if (!IsDigit(c)) return target;
            number = std::min<uint32_t>(number * 10 + (c - L'0'), 100'000);
        }
        if (number > 65535) return target;
        host.resize(colon);
    }
    if (ipv6) {
        if (host.back() != L']' || host.find_first_not_of(L"0123456789abcdefABCDEF:.", 1) != host.size() - 1) return target;
        for (auto& c : host) c = static_cast<wchar_t>(std::towlower(c));
        target.host = host;
        target.ip = true;
        return target;
    }

    if (host.find(L'%') != std::wstring::npos) {
        target.disguised = true;
        host = PercentDecode(host);
    }
    const auto foreign = [](const std::wstring& name) { return std::count_if(name.begin(), name.end(), [](wchar_t c) { return c >= 0x80; }); };
    const auto written = foreign(host);
    host = MapHost(host);
    // Full-width letters, odd dots or invisible characters.
    if (foreign(host) < written) target.disguised = true;
    if (host.ends_with(L'.')) host.pop_back();
    if (host.empty() || std::any_of(host.begin(), host.end(), IsForbidden)) return target;

    if (EndsInNumber(host)) {
        const auto address = ParseIpv4(host);
        if (!address) return target;
        target.ip = true;
        if (*address != host) target.disguised = true;
        target.host = *address;
        return target;
    }

    std::vector<std::wstring> labels = SplitLabels(host);
    std::wstring readable, encoded;
    for (auto& label : labels) {
        if (label.starts_with(L"xn--")) {
            auto decoded = DecodeLabel(std::wstring_view(label).substr(4));
            // A code that doesn't stand for a proper name: browsers differ on
            // it, so it stays as it is.
            if (!decoded || decoded->empty() || IsAsciiText(*decoded) || MapHost(*decoded) != *decoded ||
                std::any_of(decoded->begin(), decoded->end(), IsForbidden)) {
                target.misleading = true;
                continue;
            }
            label = std::move(*decoded);
        }
    }
    const bool internationalTld = !IsAsciiText(labels.back());
    for (const auto& label : labels) {
        const std::wstring code = EncodeLabel(label.substr(0, 1000));
        if (IsMisleading(label, internationalTld)) target.misleading = true;
        readable += (readable.empty() ? L"" : L".") + label;
        encoded += (encoded.empty() ? L"" : L".") + code;
    }
    target.host = target.misleading ? encoded : readable;
    return target;
}

}  // namespace

bool IsWebLink(std::wstring_view text) {
    const std::wstring trimmed = Trim(text);
    const bool scheme = StartsWithNoCase(trimmed, L"http://") || StartsWithNoCase(trimmed, L"https://");
    if (!scheme || trimmed.size() <= 8) return false;
    for (wchar_t c : trimmed) {
        if (std::iswspace(c) || std::iswcntrl(c)) return false;
    }
    return true;
}

std::wstring LinkHost(std::wstring_view link) { return ParseTarget(link).host; }

std::wstring LinkWarning(std::wstring_view link) {
    static constexpr const wchar_t* kShorteners[] = {L"bit.ly", L"tinyurl.com", L"t.co", L"goo.gl", L"ow.ly", L"is.gd",
                                                     L"buff.ly", L"rebrand.ly", L"cutt.ly", L"shorturl.at", L"rb.gy",
                                                     L"tiny.cc", L"t.ly", L"s.id", L"v.gd", L"qrco.de", L"bl.ink"};
    const Target target = ParseTarget(link);
    const std::wstring& host = target.host;
    if (host.empty()) return L"The address is not a valid one: it may be damaged, or made to look like another site.";
    if (target.userInfo) return L"The address hides its real destination after an @: it goes to " + host + L".";
    if (target.disguised) return L"The address is written in a way that hides its real destination: it goes to " + host + L".";
    if (target.misleading) {
        return L"The address uses look-alike letters that can imitate another site: its real name is " + host + L".";
    }
    if (target.ip) return L"The link goes to a bare IP address (" + host + L") instead of a website name.";
    for (const wchar_t* shortener : kShorteners) {
        if (host == shortener || (host.size() > wcslen(shortener) && host.ends_with(std::wstring(L".") + shortener))) {
            return L"This is a short link: you can't see where it really goes until you open it.";
        }
    }
    if (StartsWithNoCase(Trim(link), L"http://")) return L"The connection is not encrypted (http, not https).";
    return {};
}

}  // namespace kodo
