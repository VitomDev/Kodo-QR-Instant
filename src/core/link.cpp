#include "core/link.h"

#include "core/payload.h"
#include "core/text.h"

#include <windows.h>

#include <icu.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <optional>
#include <set>
#include <type_traits>
#include <vector>

namespace kodo {

namespace {

bool IsDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool IsSlash(wchar_t c) { return c == L'/' || c == L'\\'; }  // the same to browsers
bool IsAsciiText(std::wstring_view text) {
    return std::all_of(text.begin(), text.end(), [](wchar_t c) { return c < 0x80; });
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

// ICU, the library browsers use for this too (UTS #46), comes with Windows.
// Loaded only for links with international names, and only from System32:
// never a file with that name next to Kodo.
struct Icu {
    decltype(&uidna_openUTS46) open = nullptr;
    decltype(&uidna_nameToASCII) toAscii = nullptr;
    decltype(&uidna_nameToUnicode) toUnicode = nullptr;
    decltype(&u_charType) charType = nullptr;
    decltype(&u_hasBinaryProperty) hasProperty = nullptr;
    decltype(&uscript_getScript) script = nullptr;
    const UIDNA* idna = nullptr;
};

// nullptr when Windows doesn't have it, or not all of it.
const Icu* LoadedIcu() {
    static const Icu icu = [] {
        Icu loaded;
        const HMODULE module = LoadLibraryExW(L"icuuc.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return loaded;
        const auto find = [module](auto& function, const char* name) {
            function = reinterpret_cast<std::remove_reference_t<decltype(function)>>(reinterpret_cast<void*>(GetProcAddress(module, name)));
            return function != nullptr;
        };
        if (find(loaded.open, "uidna_openUTS46") && find(loaded.toAscii, "uidna_nameToASCII") && find(loaded.toUnicode, "uidna_nameToUnicode") &&
            find(loaded.charType, "u_charType") && find(loaded.hasProperty, "u_hasBinaryProperty") && find(loaded.script, "uscript_getScript")) {
            UErrorCode error = U_ZERO_ERROR;
            loaded.idna = loaded.open(
                UIDNA_CHECK_BIDI | UIDNA_CHECK_CONTEXTJ | UIDNA_NONTRANSITIONAL_TO_ASCII | UIDNA_NONTRANSITIONAL_TO_UNICODE, &error);
            if (U_FAILURE(error)) loaded.idna = nullptr;
        }
        return loaded;
    }();
    return icu.idna ? &icu : nullptr;
}

// "MÜNCHEN.de" to "xn--mnchen-3ya.de", or back with toUnicode: full-width
// letters and dots become plain ones, upper case lower, and invisible
// characters go. Nothing for a name browsers refuse, or without ICU.
std::optional<std::wstring> ConvertHost(const std::wstring& host, decltype(Icu::toAscii) Icu::*direction) {
    // Browsers let these be.
    constexpr uint32_t kAccepted = UIDNA_ERROR_EMPTY_LABEL | UIDNA_ERROR_LABEL_TOO_LONG | UIDNA_ERROR_DOMAIN_NAME_TOO_LONG |
                                   UIDNA_ERROR_LEADING_HYPHEN | UIDNA_ERROR_TRAILING_HYPHEN | UIDNA_ERROR_HYPHEN_3_4;
    const Icu* icu = LoadedIcu();
    if (!icu || host.size() > 4000) return std::nullopt;
    std::wstring result(host.size() * 8 + 64, L'\0');
    UIDNAInfo info = UIDNA_INFO_INITIALIZER;
    UErrorCode error = U_ZERO_ERROR;
    const int32_t size = (icu->*direction)(icu->idna, reinterpret_cast<const UChar*>(host.data()), static_cast<int32_t>(host.size()),
                                                reinterpret_cast<UChar*>(result.data()), static_cast<int32_t>(result.size()), &info, &error);
    if (U_FAILURE(error) || size < 0 || size > static_cast<int32_t>(result.size()) || (info.errors & ~kAccepted) != 0) return std::nullopt;
    result.resize(static_cast<size_t>(size));
    return result;
}

// Letters whose reading changed in Unicode 15.1 and 16: browsers follow it and
// the ICU of a Windows not that new refuses them.
std::wstring UpdateReading(const std::wstring& host) {
    std::wstring result;
    for (size_t i = 0; i < host.size(); ++i) {
        wchar_t c = host[i];
        if (c >= 0x10A0 && c <= 0x10C5) c += 0x1C60;  // Georgian capitals
        if (c == 0x04C0) c = 0x04CF;                  // Ӏ, in Chechen and other languages of the Caucasus
        if (c == 0x2132) c = 0x214E;
        if (c == 0x2183) c = 0x2184;
        // Now left out: they are invisible.
        if (c == 0x115F || c == 0x1160 || c == 0x17B4 || c == 0x17B5 || c == 0x180E || (c >= 0x2061 && c <= 0x2063) ||
            (c >= 0x206A && c <= 0x206F) || c == 0x3164 || c == 0xFFA0) {
            continue;
        }
        if (c == 0xD834 && i + 1 < host.size() && host[i + 1] >= 0xDD73 && host[i + 1] <= 0xDD7A) {
            ++i;  // U+1D173 to U+1D17A
            continue;
        }
        result += c;
    }
    return result;
}

// The host as far as it can be read, with \uFFFD for each letter ICU doesn't
// know. Nothing when it has none and is refused for something else.
std::optional<std::wstring> ReadInPart(const std::wstring& host) {
    const Icu* icu = LoadedIcu();
    if (!icu || host.size() > 4000) return std::nullopt;
    std::ptrdiff_t unknown = 0;
    for (size_t i = 0; i < host.size(); ++i) {
        uint32_t c = host[i];
        if (IS_HIGH_SURROGATE(host[i]) && i + 1 < host.size() && IS_LOW_SURROGATE(host[i + 1])) {
            ++i;
            c = 0x10000 + ((c - 0xD800) << 10) + (host[i] - 0xDC00);
        }
        const bool neverLetter = (c & 0xFFFE) == 0xFFFE || (c >= 0xFDD0 && c <= 0xFDEF);
        // Not defined when this ICU was made, or refused by it and not by newer ones.
        const bool refused = c == 0x1806 || c == 0x2F868 || c == 0x2F874 || c == 0x2F91F || c == 0x2F95F || c == 0x2F9BF;
        if (refused || (icu->charType(static_cast<UChar32>(c)) == U_UNASSIGNED && !neverLetter)) ++unknown;
    }
    if (unknown == 0) return std::nullopt;
    std::wstring result(host.size() * 8 + 64, L'\0');
    UIDNAInfo info = UIDNA_INFO_INITIALIZER;
    UErrorCode error = U_ZERO_ERROR;
    const int32_t size = icu->toUnicode(icu->idna, reinterpret_cast<const UChar*>(host.data()), static_cast<int32_t>(host.size()),
                                        reinterpret_cast<UChar*>(result.data()), static_cast<int32_t>(result.size()), &info, &error);
    if (U_FAILURE(error) || size < 0 || size > static_cast<int32_t>(result.size())) return std::nullopt;
    result.resize(static_cast<size_t>(size));
    if (std::count(result.begin(), result.end(), L'\uFFFD') != unknown) return std::nullopt;
    return result;
}

// Whether a label written as "xn--..." stands for a proper name. Browsers
// differ on those that don't.
bool IsProperCode(const std::wstring& label) {
    const auto name = ConvertHost(label, &Icu::toUnicode);
    if (!name || name->empty() || IsAsciiText(*name)) return false;
    return ConvertHost(*name, &Icu::toAscii) == label;
}

bool IsForbidden(wchar_t c) { return c <= 0x20 || c == 0x7F || (c < 0x80 && wcschr(L"#/:<>?@[\\]^|%", c) != nullptr); }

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

// Whether a word is a name worth imitating with an accent ("pаypál"). In other
// names accents are just how the name is written.
bool ImitatesKnownName(const std::wstring& word) {
    if (IsAsciiText(word)) return false;
    static constexpr const wchar_t* kKnown[] = {
        L"adobe", L"airbnb", L"aliexpress", L"amazon", L"apple", L"bbva", L"binance", L"booking", L"caixabank", L"coinbase",
        L"correos", L"discord", L"dhl", L"dropbox", L"ebay", L"facebook", L"fedex", L"github", L"gmail", L"google", L"icloud",
        L"instagram", L"linkedin", L"mastercard", L"microsoft", L"netflix", L"office", L"outlook", L"paypal", L"revolut",
        L"roblox", L"santander", L"spotify", L"steam", L"telegram", L"tiktok", L"twitch", L"twitter", L"visa", L"whatsapp",
        L"yahoo", L"youtube"};
    std::wstring plain;
    for (const wchar_t c : Normalize(NormalizationKD, word)) {
        if (c >= 0x0300 && c <= 0x036F) continue;
        switch (c) {
            case 0x0131: plain += L'i'; break;  // ı
            case 0x0142: plain += L'l'; break;  // ł
            case 0x00F8: plain += L'o'; break;  // ø
            case 0x0111: plain += L'd'; break;  // đ
            case 0x0127: plain += L'h'; break;  // ħ
            case 0x0167: plain += L't'; break;  // ŧ
            case 0x0138: plain += L'k'; break;  // ĸ
            case 0x0253: plain += L'b'; break;  // ɓ
            case 0x0254: plain += L'o'; break;  // ɔ
            case 0x0256: case 0x0257: plain += L'd'; break;  // ɖ, ɗ
            case 0x025B: plain += L'e'; break;  // ɛ
            case 0x0269: plain += L'i'; break;  // ɩ
            default: plain += c;
        }
    }
    return std::any_of(std::begin(kKnown), std::end(kKnown), [&](const wchar_t* name) { return plain == name; });
}

// The accent has to be in the known name itself: "visa-españa" is ordinary.
bool HasImitation(const std::wstring& label) {
    for (size_t start = 0; start < label.size();) {
        const size_t end = std::min(label.find(L'-', start), label.size());
        if (ImitatesKnownName(label.substr(start, end - start))) return true;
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

// Latin ones, with accents too.
bool IsLetterOrDigit(wchar_t c) {
    return c < 0x80 ? std::iswalnum(c) != 0 : (c >= 0x00C0 && c <= 0x024F && c != 0x00D7 && c != 0x00F7) || (c >= 0x1E00 && c <= 0x1EFF);
}

// "com": the end of a name wherever people see it, unlike "net" or "tv", which
// start many Japanese names.
bool LooksLikeCom(const std::wstring& word) {
    static constexpr const wchar_t* kEnds[] = {L"com", L"org", L"gov", L"edu", L"gob"};
    return std::any_of(std::begin(kEnds), std::end(kEnds), [&](const wchar_t* end) { return word == end; });
}

// "com" or "es": the end of a name people know.
bool LooksLikeTld(const std::wstring& word) {
    static constexpr const wchar_t* kTlds[] = {
        L"com", L"net", L"org", L"info", L"biz", L"gov", L"edu", L"gob", L"app", L"dev", L"shop", L"online", L"site", L"store",
        L"ai", L"ar", L"at", L"au", L"be", L"bo", L"br", L"ca", L"cat", L"cc", L"ch", L"cl", L"cn", L"co", L"cz", L"de", L"dk",
        L"ec", L"es", L"eu", L"fi", L"fr", L"gg", L"gl", L"gr", L"hk", L"hu", L"ie", L"in", L"io", L"it", L"jp", L"kr", L"me",
        L"mx", L"nl", L"no", L"nz", L"pe", L"ph", L"pl", L"pt", L"ro", L"ru", L"se", L"sg", L"th", L"tr", L"tv", L"tw", L"ua",
        L"uk", L"us", L"uy", L"ve", L"vn", L"za"};
    return std::any_of(std::begin(kTlds), std::end(kTlds), [&](const wchar_t* tld) { return word == tld; });
}

// "tv" or "it": ends of names that start Japanese ones as well.
bool StartsJapaneseNames(const std::wstring& word) {
    static constexpr const wchar_t* kStarts[] = {L"ai", L"app", L"biz", L"cc", L"co", L"dev", L"in", L"info", L"io", L"it", L"jp",
                                                 L"me", L"net", L"no", L"online", L"shop", L"site", L"store", L"tv"};
    return std::any_of(std::begin(kStarts), std::end(kStarts), [&](const wchar_t* start) { return word == start; });
}

// Japanese and Chinese letters that look like a slash or a dot, where they
// make a name seem to end: "google.comノlogin.evil.example". Among their own,
// as in "eノート" or "itソリューション", they are ordinary.
bool HasFalseEnd(const std::wstring& label, bool first) {
    static constexpr wchar_t kSlashes[] = L"\u30CE\u30F3\u30BD\u30BE\u3033\u4E36\u4E3F\u4E00\u30FC";
    for (size_t i = 1; i + 1 < label.size(); ++i) {
        const bool dot = label[i] == 0x30FB;
        if (!dot && !wcschr(kSlashes, label[i])) continue;
        size_t before = i, after = i + 1;
        while (before > 0 && IsLetterOrDigit(label[before - 1])) --before;
        while (after < label.size() && IsLetterOrDigit(label[after])) ++after;
        if (dot) {
            if (before < i && LooksLikeTld(label.substr(i + 1, after - i - 1))) return true;
            continue;
        }
        if (before < i && after > i + 1) return true;
        // A dash may follow: "bbva.es丶-acceso". Japanese words do that too
        // ("tvノ-pc"), but not with letters that are hardly more than a stroke.
        const size_t next = label.find_first_not_of(L'-', i + 1);
        if (before < i && next != std::wstring::npos && IsLetterOrDigit(label[next])) {
            const std::wstring word = label.substr(before, i - before);
            const bool stroke = label[i] == 0x3033 || label[i] == 0x4E36 || label[i] == 0x4E3F;
            if (stroke || (!first && before == 0 && LooksLikeTld(word) && !StartsJapaneseNames(word))) return true;
        }
        if (!first) {
            // Also with dashes: "paypal.com-一-x".
            const size_t end = label.find_last_not_of(L'-', i - 1);
            if (end != std::wstring::npos && LooksLikeCom(label.substr(0, end + 1))) return true;
        }
    }
    return false;
}

// Letters made for writing sounds, which look like others ("ɡ", "ɑ"), but not
// those some languages use: "ə" in Azerbaijani, "ɛ" and "ɔ" in West Africa.
bool IsPhonetic(uint32_t c) {
    if (c >= 0x0250 && c <= 0x02AF) return !wcschr(L"\u0253\u0254\u0256\u0257\u0259\u025B\u0263\u0269\u028B", static_cast<wchar_t>(c));
    return (c >= 0x1D00 && c <= 0x1DBF) || (c >= 0x2C60 && c <= 0x2C7F) || (c >= 0xA720 && c <= 0xA7FF) || (c >= 0xAB30 && c <= 0xAB6F);
}

// The punctuation that names do have.
bool IsUsualMark(const std::wstring& label, size_t i) {
    const wchar_t c = label[i];
    if (c == 0x00B7) return i > 0 && i + 1 < label.size() && label[i - 1] == L'l' && label[i + 1] == L'l';  // Catalan
    return c == 0x200C || c == 0x200D ||                    // joiners, which ICU only lets where they show
           (c >= 0x02BB && c <= 0x02BC) ||                  // ʻokina
           c == 0x05F3 || c == 0x05F4 || c == 0x0F0B ||     // Hebrew and Tibetan
           c == 0x30FB || c == 0x30FC || (c >= 0x3005 && c <= 0x3007) || (c >= 0x3031 && c <= 0x3035);  // Japanese
}

// ☕ or 👍, but not those that look like a letter or a dash.
bool IsPicture(const Icu& icu, uint32_t c) {
    return c >= 0x2600 && c != 0x3030 && c != 0x303D && (c < 0x2795 || c > 0x2797) && (c < 0x1F100 || c > 0x1F1E5) &&
           (icu.hasProperty(static_cast<UChar32>(c), UCHAR_EMOJI) || icu.hasProperty(static_cast<UChar32>(c), UCHAR_EMOJI_MODIFIER));
}

// Whether a label (in its own letters) could be taken for another one. A name
// in one alphabet is ordinary; Japanese, Chinese and Korean mix with Latin.
bool IsMisleading(const std::wstring& label, bool first, bool internationalTld) {
    if (IsAsciiText(label)) return false;
    if (HasFalseEnd(label, first)) return true;
    const Icu* icu = LoadedIcu();
    if (!icu) return true;
    bool latin = false, eastAsian = false;
    std::set<UScriptCode> others;
    for (size_t i = 0; i < label.size(); ++i) {
        const size_t at = i;
        uint32_t c = label[i];
        if (IS_HIGH_SURROGATE(label[i]) && i + 1 < label.size() && IS_LOW_SURROGATE(label[i + 1])) {
            ++i;
            c = 0x10000 + ((c - 0xD800) << 10) + (label[i] - 0xDC00);
        }
        if (IsPhonetic(c)) return true;
        if (c >= 0x0300 && c <= 0x036F) return true;  // marks that make no letter of their own
        if (c >= 0x80 && !IsUsualMark(label, at) && !IsPicture(*icu, c)) {
            // Symbols, some of which look like a slash or a dot, and marks
            // that aren't letters.
            constexpr uint32_t kLetters = U_GC_LU_MASK | U_GC_LL_MASK | U_GC_LT_MASK | U_GC_LO_MASK | U_GC_LM_MASK | U_GC_M_MASK | U_GC_ND_MASK;
            if (!(U_MASK(icu->charType(static_cast<UChar32>(c))) & kLetters) || (c >= 0x02B0 && c <= 0x02FF)) return true;
        }
        UErrorCode error = U_ZERO_ERROR;
        switch (const UScriptCode script = icu->script(static_cast<UChar32>(c), &error)) {
            case USCRIPT_COMMON: case USCRIPT_INHERITED: break;
            case USCRIPT_LATIN: latin = true; break;
            case USCRIPT_HAN: case USCRIPT_HIRAGANA: case USCRIPT_KATAKANA: case USCRIPT_HANGUL: case USCRIPT_BOPOMOFO: eastAsian = true; break;
            default: others.insert(script);
        }
    }
    if (others.size() > 1 || (others.size() == 1 && (latin || eastAsian))) return true;
    if (others.size() == 1) return !internationalTld && AllLookLatin(label);
    return !eastAsian && HasImitation(label);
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
    bool uncertain = false;   // letters Kodo can't tell how browsers read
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
        if (host.size() < 4 || host.back() != L']' || host.find_first_not_of(L"0123456789abcdefABCDEF:.", 1) != host.size() - 1) return target;
        for (auto& c : host) c = static_cast<wchar_t>(std::towlower(c));
        target.host = host;
        target.ip = true;
        return target;
    }

    if (host.find(L'%') != std::wstring::npos) {
        target.disguised = true;
        host = PercentDecode(host);
    }
    const auto foreign = [](const std::wstring& name) {
        return std::count_if(name.begin(), name.end(), [](wchar_t c) { return c >= 0x80 && c != 0xFE0F; });  // ❤ may come with one of these
    };
    const auto written = foreign(Normalize(NormalizationC, host));
    if (IsAsciiText(host)) {
        for (auto& c : host) c = static_cast<wchar_t>(std::towlower(c));
        for (const auto& label : SplitLabels(host)) {
            if (label.starts_with(L"xn--") && !IsProperCode(label)) target.misleading = true;
        }
    } else if (!LoadedIcu()) {
        // As it is written: there is no telling what browsers make of it.
        if (std::any_of(host.begin(), host.end(), IsForbidden)) return target;
        target.uncertain = true;
        target.host = host;
        return target;
    } else {
        host = UpdateReading(host);
        auto name = ConvertHost(host, &Icu::toAscii);
        if (!name) {
            const auto part = ReadInPart(host);
            if (!part || std::any_of(part->begin(), part->end(), IsForbidden)) return target;
            target.uncertain = true;
            target.host = *part;
            return target;
        }
        host = std::move(*name);
    }
    if (host.ends_with(L'.')) host.pop_back();
    if (host.empty() || std::any_of(host.begin(), host.end(), IsForbidden)) return target;

    std::wstring readable = host;
    if (host.find(L"xn--") != std::wstring::npos && !target.misleading) {
        auto name = ConvertHost(host, &Icu::toUnicode);
        if (!name) return target;
        readable = std::move(*name);
    }
    // Full-width letters, odd dots or invisible characters.
    if (foreign(readable) < written) target.disguised = true;

    if (EndsInNumber(host)) {
        const auto address = ParseIpv4(host);
        if (!address) return target;
        target.ip = true;
        if (*address != host) target.disguised = true;
        target.host = *address;
        return target;
    }

    const std::vector<std::wstring> labels = SplitLabels(readable);
    const bool internationalTld = !IsAsciiText(labels.back());
    for (size_t i = 0; i < labels.size(); ++i) {
        const bool first = i == 0 || (i == 1 && labels[0] == L"www");
        if (IsMisleading(labels[i], first, internationalTld)) target.misleading = true;
    }
    target.host = target.misleading ? host : readable;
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
    if (target.uncertain) {
        return L"The address has letters this version of Windows doesn't know, so Kodo can't tell for sure which site it opens. It reads " + host + L".";
    }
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
