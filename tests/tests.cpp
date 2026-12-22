// Kodo's automated tests: a minimal runner without dependencies.
//
//   KodoTests.exe <build dir> [--no-devices]
//
// --no-devices leaves out the tests that use the real clipboard, screen,
// shortcuts, Start with Windows key or start Kodo itself, to run them while
// using the PC.
//
// The build dir holds Kodo.exe, used by the lifecycle test. Tests that need
// something unavailable report SKIP instead of passing.

#include "app/screen_capture.h"
#include "core/clipboard.h"
#include "core/geometry.h"
#include "core/history.h"
#include "core/hotkey.h"
#include "core/image.h"
#include "core/link.h"
#include "core/payload.h"
#include "core/png.h"
#include "core/qr.h"
#include "core/settings.h"
#include "core/text.h"

#include <windows.h>
#include <objbase.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace kodo;
namespace fs = std::filesystem;

namespace {

struct TestCase {
    const char* name;
    std::function<void()> run;
};

std::vector<TestCase>& Tests() {
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar {
    Registrar(const char* name, std::function<void()> run) { Tests().push_back({name, std::move(run)}); }
};

struct Failure {
    std::string message;
};
struct Skip {
    std::string reason;
};

#define TEST(name)                                     \
    static void name();                                \
    static Registrar name##_registrar(#name, name);    \
    static void name()

#define CHECK(expression)                                                                                  \
    do {                                                                                                   \
        if (!(expression)) throw Failure{std::string(__FILE__) + ":" + std::to_string(__LINE__) + ": " + #expression}; \
    } while (false)

#define SKIP(reason) throw Skip{reason}

fs::path buildDir;

constexpr const char* kDeviceTests[] = {
    "HotkeyRegistrationAndConflicts", "ClipboardStoresUnicodeText", "ClipboardStoresImagesAsBitmapAndPng",
    "ReadsACodeShownOnTheRealScreen", "AutostartCanBeEnabledDisabledAndReenabled", "AutostartRespectsTaskManagerDisable",
    "SingleInstanceAndCleanShutdown"};

constexpr wchar_t kTestSettingsKey[] = L"Software\\Kodo QR Instant Tests";
constexpr wchar_t kTestRunValue[] = L"Kodo QR Instant Test";

fs::path TemporaryFile(const wchar_t* name) {
    wchar_t folder[MAX_PATH];
    GetTempPathW(MAX_PATH, folder);
    return fs::path(folder) / L"KodoTests" / name;
}

// A QR code as it appears on screen: rendered, placed on a background with
// other content around it, optionally inverted (dark themes).
BgraImage RenderOnScreen(const std::wstring& text, int moduleSize, bool inverted = false, int border = 40) {
    const auto matrix = EncodeQrCode(text);
    if (!matrix) return {};
    const BgraImage code = RenderQrCode(*matrix, moduleSize);
    BgraImage screen;
    screen.width = code.width + 2 * border;
    screen.height = code.height + 2 * border;
    screen.pixels.assign(static_cast<size_t>(screen.width) * screen.height * 4, 240);
    for (int y = 0; y < code.height; ++y) {
        std::copy_n(&code.pixels[static_cast<size_t>(y) * code.width * 4], static_cast<size_t>(code.width) * 4,
                    &screen.pixels[(static_cast<size_t>(y + border) * screen.width + border) * 4]);
    }
    for (size_t i = 0; i < screen.pixels.size(); i += 4) {
        if (inverted) {
            for (int c = 0; c < 3; ++c) screen.pixels[i + c] = static_cast<uint8_t>(255 - screen.pixels[i + c]);
        }
        screen.pixels[i + 3] = 255;
    }
    return screen;
}

}  // namespace

// --- Geometry and capture coordinates -----------------------------------------

TEST(SelectionWorksInEveryDragDirection) {
    const RECT bounds{0, 0, 1000, 800};
    const RECT forward = SelectionRect({10, 20}, {110, 70}, bounds);
    const RECT backward = SelectionRect({110, 70}, {10, 20}, bounds);
    CHECK(EqualRect(&forward, &backward));
    CHECK(forward.left == 10 && forward.top == 20);
    // The end pixel is included: 10..110 is 101 pixels wide.
    CHECK(forward.right - forward.left == 101 && forward.bottom - forward.top == 51);
}

TEST(SelectionIsClampedToTheScreen) {
    const RECT bounds{0, 0, 1000, 800};
    const RECT rect = SelectionRect({-50, -50}, {2000, 2000}, bounds);
    CHECK(rect.left == 0 && rect.top == 0 && rect.right == 1000 && rect.bottom == 800);
}

TEST(TinyOrEmptySelectionsAreRejected) {
    const RECT bounds{0, 0, 1000, 800};
    CHECK(!IsUsableSelection(SelectionRect({5, 5}, {5, 5}, bounds)));
    CHECK(!IsUsableSelection(SelectionRect({5, 5}, {300, 6}, bounds)));
    CHECK(IsUsableSelection(SelectionRect({5, 5}, {40, 30}, bounds)));
}

TEST(NegativeVirtualScreenCoordinatesMapToTheSnapshot) {
    // A monitor left of and above the primary one: the virtual screen starts at (-1920, -400).
    const RECT virtualScreen{-1920, -400, 2560, 1440};
    const POINT primary = ScreenToSnapshot({0, 0}, virtualScreen);
    CHECK(primary.x == 1920 && primary.y == 400);
    const RECT onScreen = SnapshotToScreen(RECT{100, 50, 300, 120}, virtualScreen);
    CHECK(onScreen.left == -1820 && onScreen.top == -350 && onScreen.right == -1620 && onScreen.bottom == -280);
}

TEST(CropCopiesTheRightPixelsAndClamps) {
    BgraImage image;
    image.width = 4;
    image.height = 3;
    image.pixels.resize(4 * 3 * 4);
    for (int i = 0; i < 12; ++i) image.pixels[i * 4] = static_cast<uint8_t>(i);
    const BgraImage crop = Crop(image, RECT{1, 1, 3, 3});
    CHECK(crop.width == 2 && crop.height == 2);
    CHECK(crop.pixels[0] == 5 && crop.pixels[4] == 6 && crop.pixels[8] == 9 && crop.pixels[12] == 10);
    const BgraImage clamped = Crop(image, RECT{-5, -5, 50, 50});
    CHECK(clamped.width == 4 && clamped.height == 3);
}

TEST(CameraFramesFollowTheirStride) {
    // 2 x 2 pixels in rows of 12 bytes: 4 of padding.
    std::vector<uint8_t> frame(24, 0);
    frame[0] = 1;
    frame[4] = 2;
    frame[12] = 3;
    frame[16] = 4;
    frame[8] = frame[20] = 99;
    const auto blues = [](const BgraImage& image) {
        std::vector<int> values;
        for (size_t i = 0; i < image.pixels.size(); i += 4) values.push_back(image.pixels[i]);
        return values;
    };
    CHECK(blues(FromFrame(frame.data(), 24, 2, 2, 12)) == (std::vector<int>{1, 2, 3, 4}));
    CHECK(blues(FromFrame(frame.data(), 24, 2, 2, -12)) == (std::vector<int>{3, 4, 1, 2}));
    CHECK(FromFrame(frame.data(), 24, 2, 2, 12).pixels[3] == 255);
    CHECK(!FromFrame(frame.data(), 20, 2, 2, 12).empty());  // the last row without padding
    CHECK(FromFrame(frame.data(), 19, 2, 2, 12).empty());
    CHECK(FromFrame(frame.data(), 24, 2, 2, 4).empty());
    CHECK(FromFrame(frame.data(), 24, 2, 2, 0).empty());
    CHECK(FromFrame(frame.data(), 0, 2, 2, 8).empty());
}

TEST(UpscaleRepeatsPixels) {
    BgraImage image;
    image.width = 2;
    image.height = 1;
    image.pixels = {0, 0, 0, 255, 255, 255, 255, 255};
    const BgraImage large = Upscale(image, 3);
    CHECK(large.width == 6 && large.height == 3);
    CHECK(large.pixels[(2 * 6 + 2) * 4] == 0 && large.pixels[(2 * 6 + 3) * 4] == 255);
}

// --- Shortcuts -------------------------------------------------------------------

TEST(HotkeysRoundTrip) {
    const Hotkey hotkey{MOD_CONTROL | MOD_SHIFT, 'Q'};
    CHECK(Unpack(Pack(hotkey)) == hotkey);
    CHECK(FromHotkeyControl(ToHotkeyControl(hotkey)) == hotkey);
}

TEST(HotkeysNeedAModifier) {
    CHECK((Hotkey{MOD_CONTROL | MOD_SHIFT, 'Q'}.IsValid()));
    CHECK(!(Hotkey{0, 'Q'}.IsValid()));
    CHECK(!(Hotkey{MOD_CONTROL, 0}.IsValid()));
}

TEST(HotkeysHaveReadableNames) {
    CHECK(ToString({MOD_CONTROL | MOD_SHIFT, 'Q'}) == L"Ctrl + Shift + Q");
    CHECK(ToString({MOD_ALT, VK_F2}) == L"Alt + F2");
}

TEST(HotkeyRegistrationAndConflicts) {
    // Registering the same shortcut twice must fail the second time, which is
    // how Kodo detects a shortcut taken by another application.
    const Hotkey hotkey{MOD_CONTROL | MOD_ALT | MOD_SHIFT, VK_F11};
    if (!RegisterHotKey(nullptr, 0x6B1, hotkey.modifiers, hotkey.key)) SKIP("test shortcut already in use");
    bool second = false;
    std::thread other([&] {
        second = RegisterHotKey(nullptr, 0x6B2, hotkey.modifiers, hotkey.key) != FALSE;
        if (second) UnregisterHotKey(nullptr, 0x6B2);
    });
    other.join();
    CHECK(!second);
    CHECK(UnregisterHotKey(nullptr, 0x6B1));
}

// --- QR codes ----------------------------------------------------------------------

TEST(CreatedCodesReadBack) {
    for (const std::wstring text : {L"https://github.com/VitomDev", L"Hello, world!", L"1234567890"}) {
        const auto found = DecodeQrCodes(RenderOnScreen(text, 6));
        CHECK(found.size() == 1 && found[0] == text);
    }
}

TEST(AccentsEmojiAndOtherAlphabetsSurvive) {
    for (const std::wstring text : {L"Espa\u00f1a, ma\u00f1ana, cami\u00f3n", L"\u65e5\u672c\u8a9e\u306e\u30c6\u30ad\u30b9\u30c8",
                                    L"\u041f\u0440\u0438\u0432\u0435\u0442 \U0001F600", L"Line 1\nLine 2"}) {
        const auto found = DecodeQrCodes(RenderOnScreen(text, 5));
        CHECK(found.size() == 1 && found[0] == text);
    }
}

TEST(ShortTextsWithAccentsSurvive) {
    // With so little text readers guess the encoding wrong if the code doesn't
    // say it: "20\u00b0C" would come back as Japanese.
    const auto readBack = [](const std::wstring& text) {
        const auto found = DecodeQrCodes(RenderOnScreen(text, 5));
        if (found.size() != 1 || found[0] != text) throw Failure{ToUtf8(text + L" -> " + (found.empty() ? L"nothing" : found[0]))};
        return ParsePayload(found[0]);
    };
    for (const std::wstring text : {L"\u00a1Hola!", L"20\u00b0C", L"5\u00ba", L"\u00a35", L"\u00c1\u00c9\u00cd\u00d3\u00da", L"\u00f1",
                                    L"caf\u00e9", L"\u20ac5", L"C:\\a~b"}) {
        CHECK(readBack(text).kind == PayloadKind::Text);
        const WifiNetwork network{text, L"clave" + text, L"WPA", false};
        const Payload wifi = readBack(BuildWifi(network));
        CHECK(wifi.kind == PayloadKind::Wifi && wifi.wifi.ssid == text && wifi.wifi.password == network.password);
        Contact person;
        person.name = text;
        person.organization = text;
        person.phone = L"600123123";
        const Payload contact = readBack(BuildContact(person));
        CHECK(contact.kind == PayloadKind::Contact && contact.contact.name == text && contact.contact.organization == text);
    }
}

TEST(ReadsTinyCodesOnScreen) {
    // Two pixels per module, as a QR in a web page at normal zoom can be.
    const std::wstring text = L"https://example.com/a/rather/long/path?with=query&and=more";
    const auto found = DecodeQrCodes(RenderOnScreen(text, 2, false, 12));
    CHECK(found.size() == 1 && found[0] == text);
}

TEST(ReadsLightCodesOnDarkBackgrounds) {
    const auto found = DecodeQrCodes(RenderOnScreen(L"dark theme", 5, true));
    CHECK(found.size() == 1 && found[0] == L"dark theme");
}

TEST(ReadsSeveralCodesLargestFirst) {
    const BgraImage smallCode = RenderOnScreen(L"smallCode", 3, false, 10);
    const BgraImage largeCode = RenderOnScreen(L"largeCode", 8, false, 10);
    BgraImage screen;
    screen.width = smallCode.width + largeCode.width + 20;
    screen.height = std::max(smallCode.height, largeCode.height);
    screen.pixels.assign(static_cast<size_t>(screen.width) * screen.height * 4, 255);
    const auto paste = [&](const BgraImage& image, int left) {
        for (int y = 0; y < image.height; ++y) {
            std::copy_n(&image.pixels[static_cast<size_t>(y) * image.width * 4], static_cast<size_t>(image.width) * 4,
                        &screen.pixels[(static_cast<size_t>(y) * screen.width + left) * 4]);
        }
    };
    paste(smallCode, 0);
    paste(largeCode, smallCode.width + 20);
    const auto found = DecodeQrCodes(screen);
    CHECK(found.size() == 2 && found[0] == L"largeCode" && found[1] == L"smallCode");
}

TEST(ImagesWithoutCodesFindNothing) {
    BgraImage blank;
    blank.width = blank.height = 200;
    blank.pixels.assign(200 * 200 * 4, 255);
    CHECK(DecodeQrCodes(blank).empty());
    CHECK(DecodeQrCodes(BgraImage{}).empty());
}

TEST(TooMuchTextIsRejected) {
    CHECK(!EncodeQrCode(L""));
    CHECK(EncodeQrCode(std::wstring(2000, L'a')));
    CHECK(!EncodeQrCode(std::wstring(5000, L'a')));
}

TEST(RenderedCodesHaveAQuietZone) {
    const auto matrix = EncodeQrCode(L"quiet");
    CHECK(matrix && matrix->size >= 21);
    const BgraImage image = RenderQrCode(*matrix, 3);
    CHECK(image.width == (matrix->size + 8) * 3 && image.height == image.width);
    // The corner is white quiet zone; the first module (finder pattern) is dark.
    CHECK(image.pixels[0] == 255);
    const size_t finder = (static_cast<size_t>(12) * image.width + 12) * 4;
    CHECK(image.pixels[finder] == 0);
    CHECK(ModuleSizeFor(*matrix, 1000) == 1000 / (matrix->size + 8));
}

// --- Payloads ----------------------------------------------------------------------

TEST(RecognizesLinks) {
    CHECK(ParsePayload(L"https://example.com").kind == PayloadKind::Link);
    CHECK(ParsePayload(L"  HTTP://EXAMPLE.COM/x  ").kind == PayloadKind::Link);
    // Other schemes could start programs: shown as text, never opened.
    CHECK(ParsePayload(L"file:///C:/Windows/notepad.exe").kind == PayloadKind::Text);
    CHECK(ParsePayload(L"javascript:alert(1)").kind == PayloadKind::Text);
    CHECK(ParsePayload(L"https://example.com and more words").kind == PayloadKind::Text);
    CHECK(!IsWebLink(L"https://"));
}

TEST(ReadsWifiCodes) {
    const Payload payload = ParsePayload(L"WIFI:S:My\\;Home;T:WPA;P:pa\\:ss\\\\word;H:true;;");
    CHECK(payload.kind == PayloadKind::Wifi);
    CHECK(payload.wifi.ssid == L"My;Home");
    CHECK(payload.wifi.password == L"pa:ss\\word");
    CHECK(payload.wifi.security == L"WPA");
    CHECK(payload.wifi.hidden);
    const Payload open = ParsePayload(L"WIFI:T:nopass;S:Cafe;;");
    CHECK(open.wifi.ssid == L"Cafe" && open.wifi.security.empty() && open.wifi.password.empty());
    CHECK(Describe(payload).find(L"Password: pa:ss\\word") != std::wstring::npos);
}

TEST(WifiCodesRoundTrip) {
    WifiNetwork network{L"Caf\u00e9 \"5G\", 2nd;floor", L"p@ss:w;rd\\", L"WPA", false};
    const std::wstring text = BuildWifi(network);
    CHECK(text.rfind(L"WIFI:T:WPA;S:", 0) == 0 && text.ends_with(L";;"));
    const Payload parsed = ParsePayload(text);
    CHECK(parsed.wifi.ssid == network.ssid && parsed.wifi.password == network.password && parsed.wifi.security == L"WPA");
    CHECK(BuildWifi({L"Open", L"ignored", L"", true}) == L"WIFI:T:nopass;S:Open;H:true;;");
}

TEST(EmailCodesRoundTrip) {
    EmailMessage message{L"hello@example.com", L"Hola & adi\u00f3s", L"Line one\nLine two = 100%"};
    const std::wstring text = BuildEmail(message);
    CHECK(text.rfind(L"mailto:hello@example.com?subject=Hola%20%26%20adi%C3%B3s&body=", 0) == 0);
    CHECK(text.find(L"%0D%0A") != std::wstring::npos);
    const Payload parsed = ParsePayload(text);
    CHECK(parsed.kind == PayloadKind::Email);
    CHECK(parsed.email.to == message.to && parsed.email.subject == message.subject && parsed.email.body == message.body);
    CHECK(BuildEmail({L"a@b.c", L"", L""}) == L"mailto:a@b.c");
    const Payload matmsg = ParsePayload(L"MATMSG:TO:x@y.z;SUB:Hi;BODY:There;;");
    CHECK(matmsg.kind == PayloadKind::Email && matmsg.email.to == L"x@y.z" && matmsg.email.body == L"There");
}

TEST(ContactCodesRoundTrip) {
    Contact contact{L"Ana Garc\u00eda", L"+34 600 000 000", L"ana@example.com", L"Acme, Inc.", L"https://example.com"};
    const std::wstring text = BuildContact(contact);
    CHECK(text.rfind(L"BEGIN:VCARD\nVERSION:3.0\n", 0) == 0 && text.ends_with(L"END:VCARD"));
    CHECK(text.find(L"ORG:Acme\\, Inc.") != std::wstring::npos);
    const Payload parsed = ParsePayload(text);
    CHECK(parsed.kind == PayloadKind::Contact);
    CHECK(parsed.contact.name == contact.name && parsed.contact.phone == contact.phone && parsed.contact.email == contact.email);
    CHECK(parsed.contact.organization == contact.organization && parsed.contact.website == contact.website);
    // Optional fields are left out.
    CHECK(BuildContact({L"Bo", L"", L"", L"", L""}) == L"BEGIN:VCARD\nVERSION:3.0\nN:;Bo;;;\nFN:Bo\nEND:VCARD");
}

TEST(ReadsContactsFromOtherGenerators) {
    const Payload vcard = ParsePayload(L"BEGIN:VCARD\r\nVERSION:4.0\r\nN:Doe;John;;;\r\nitem1.TEL;TYPE=CELL:+1 555\r\n"
                                       L"EMAIL;TYPE=work:john@example.com\r\nORG:Example;Sales\r\nEND:VCARD");
    CHECK(vcard.contact.name == L"John Doe" && vcard.contact.phone == L"+1 555");
    CHECK(vcard.contact.email == L"john@example.com" && vcard.contact.organization == L"Example");
    const Payload mecard = ParsePayload(L"MECARD:N:Doe,Jane;TEL:123;EMAIL:jane@x.y;;");
    CHECK(mecard.kind == PayloadKind::Contact && mecard.contact.name == L"Jane Doe" && mecard.contact.phone == L"123");
}

TEST(ReadsPhoneSmsAndLocation) {
    CHECK(ParsePayload(L"tel:+34600000000").number == L"+34600000000");
    const Payload smsto = ParsePayload(L"SMSTO:+1555:See you at 5");
    CHECK(smsto.kind == PayloadKind::Sms && smsto.number == L"+1555" && smsto.message == L"See you at 5");
    const Payload sms = ParsePayload(L"sms:+1555?body=Hi%20there");
    CHECK(sms.number == L"+1555" && sms.message == L"Hi there");
    const Payload geo = ParsePayload(L"geo:40.4168,-3.7038,650");
    CHECK(geo.kind == PayloadKind::Location && geo.location == L"40.4168, -3.7038");
    CHECK(ParsePayload(L"Just some text").kind == PayloadKind::Text);
}

TEST(DoubtfulLinksAreFlagged) {
    CHECK(LinkWarning(L"https://github.com/VitomDev").empty());
    CHECK(LinkWarning(L"https://www.example.com:8443/path?q=1").empty());
    CHECK(!LinkWarning(L"https://bit.ly/3abcd").empty());
    CHECK(!LinkWarning(L"https://TinyURL.com/xyz").empty());
    CHECK(!LinkWarning(L"http://example.com").empty());
    CHECK(!LinkWarning(L"https://192.168.1.10/login").empty());
    CHECK(!LinkWarning(L"https://xn--pple-43d.com").empty());
    const std::wstring hidden = LinkWarning(L"https://paypal.com@evil.example/login");
    CHECK(hidden.find(L"evil.example") != std::wstring::npos);
    CHECK(LinkHost(L"https://user:pw@Example.COM:8080/x") == L"example.com");
    // A domain that merely ends like a shortener is not one.
    CHECK(LinkWarning(L"https://notbit.ly.example.com").empty());
}

TEST(OrdinaryNamesOfAnyLanguageNeedNoWarning) {
    static constexpr const wchar_t* kNames[] = {
        L"visa-españa.es", L"amazon-españa.com", L"correos-españa.es", L"visa-brésil.com.br", L"paypal-gebühren.de",
        L"apple-reparatur-köln.de", L"steam-schlüssel.de", L"office-möbel.de", L"büro-office-köln.de", L"booking-málaga.es",
        L"visa-für-china.de", L"google-für-ältere.de", L"españa-visa.es", L"ñoño.es", L"pingüino.es", L"cigüeña.com",
        L"niño-y-niña.es", L"camión.mx", L"corazón.com", L"l'été.fr", L"œuvre.fr", L"hôtel-de-ville.paris", L"garçon.fr",
        L"noël.fr", L"col·legi.cat", L"paral·lel.barcelona", L"açúcar.com.br", L"são-paulo.br", L"coração.pt", L"città.it",
        L"perché.it", L"faß.de", L"straße.de", L"müller-lüdenscheidt.de", L"österreich.at", L"zürich.ch", L"smørrebrød.dk",
        L"ærø.dk", L"blåbær.no", L"ørsted.com", L"räksmörgås.se", L"älvsjö.se", L"äänekoski.fi", L"þór.is", L"ísland.is",
        L"føroyar.fo", L"łódź.pl", L"żółw.pl", L"książka.pl", L"čeština.cz", L"příliš-žluťoučký.cz", L"ľubovňa.sk",
        L"háček.sk", L"magyarország-győr.hu", L"árvíztűrő.hu", L"română-știri.ro", L"čevapčići.hr", L"škola.si",
        L"đurđevac.hr", L"šķūnis.lv", L"ąžuolas.lt", L"õhtuleht.ee", L"ışık.com.tr", L"öğrenci.com.tr", L"çiçek.com.tr",
        L"şeker.az", L"gəncə.az", L"malti-għarb.mt", L"ħobż.mt", L"gàidhlig.scot", L"fáilte.ie", L"cymraeg-tŷ.wales",
        L"esperanto-ĉiuj.net", L"việtnam.vn", L"đànẵng.vn", L"phở-hà-nội.vn", L"tiếng-việt.com", L"điện-máy.vn",
        L"nguyễn.vn", L"hawaiʻi.com", L"ʻokina.com", L"māori.nz", L"whānau.nz", L"tĩnh.com", L"eʋegbe.com", L"ɛyɛ.com",
        L"hausa-ƙasa.com", L"ŋ.com", L"почта.com", L"россия.рф", L"мвд.рф", L"президент.рф", L"новости-дня.com",
        L"тест.рус", L"україна.com.ua", L"їжак.укр", L"беларусь.бел", L"ћирилица.срб", L"љубав.com", L"македонија.мкд",
        L"българия.бг", L"қазақстан.қаз", L"монгол.мон", L"ўзбекистон.com", L"ελλάδα.ελ", L"ευρώ.com", L"νερό.com",
        L"αθήνα-νέα.gr", L"հայաստան.հայ", L"საქართველო.გე", L"თბილისი.com", L"ישראל.co.il", L"עברית.ישראל",
        L"דואר-ישראל.com", L"צה״ל.com", L"السعودية.sa", L"موقع.وزارة-الأتصالات.مصر", L"العربية.com", L"أخبار-اليوم.com",
        L"مثال.إختبار", L"ایران.ایران", L"نامه\u200Cای.com", L"می\u200Cخواهم.ir", L"خانه\u200Cها.com", L"پاکستان.پاکستان",
        L"اردو.com", L"भारत.भारत", L"हिन्दी.com", L"समाचार.com", L"उदाहरण.परीक्षा", L"नेपाल.com", L"मराठी.com",
        L"क्षेत्र.com", L"উদাহরণ.বাংলা", L"বাংলাদেশ.com", L"ঢাকা.বাংলা", L"সংবাদ.com", L"কলকাতা.ভারত", L"ਪੰਜਾਬੀ.ਭਾਰਤ",
        L"ਅੰਮ੍ਰਿਤਸਰ.com", L"ગુજરાતી.com", L"અમદાવાદ.ભારત", L"ଓଡ଼ିଶା.com", L"தமிழ்.இந்தியா", L"சென்னை.com", L"తెలుగు.భారత్",
        L"హైదరాబాద్.com", L"ಕನ್ನಡ.com", L"ಬೆಂಗಳೂರು.com", L"മലയാളം.com", L"കേരളം.com", L"തിരുവനന്തപുരം.com", L"සිංහල.ලංකා",
        L"කොළඹ.ලංකා", L"ශ්\u200Dරී.ලංකා", L"ไทย.com", L"ร้านอาหาร.ไทย", L"กรุงเทพ.ไทย", L"ລາວ.ລາວ",
        L"ວຽງຈັນ.com", L"ខ្មែរ.com", L"ភ្នំពេញ.com", L"မြန်မာ.com", L"ရန်ကုန်.com", L"မန္တလေး.com", L"ꦗꦮ.com", L"ꦧꦱꦗꦮ.com",
        L"བོད.com", L"བོད་ཡིག.com", L"ኢትዮጵያ.com", L"አዲስአበባ.com", L"ⴰⵎⴰⵣⵉⵖ.com", L"ᏣᎳᎩ.com", L"中国.中国", L"新浪网.com",
        L"3c数码.com", L"台灣.台灣", L"香港.香港", L"淘宝网.com", L"中文-example.com", L"例え.テスト", L"お名前.com", L"みずほ銀行.jp", L"スターバックス.jp",
        L"東京タワー.jp", L"佐々木.jp", L"eノート.jp", L"www.eノート.jp", L"pcノート.jp", L"パソコン.jp", L"ソニー.jp", L"ノート-pc.jp", L"丸ノ内.jp",
        L"三ノ宮.jp", L"一ノ瀬.jp", L"ジョン・スミス.jp", L"tシャツ.jp", L"www.lineノート.jp", L"www.itソリューション.jp", L"tvショッピング.jp", L"shop.tvショッピング.jp",
        L"net-ソリューション.jp", L"blog.net-ソリューション.jp", L"shop.tvノ-pc.jp", L"nttコミュニケーションズ.jp", L"www.comソフト.jp", L"shop.tvソフト.jp",
        L"shop.netソリューション.jp", L"www.co-ノート.jp", L"shop.ai-ノート.jp", L"一-一.jp", L"www.第一-ホテル.jp", L"no-一番.jp", L"コーヒーshop.jp", L"네이버.한국", L"삼성전자.com",
        L"한국-visa.kr", L"k팝.com", L"👍.ws", L"i❤\uFE0F.ws", L"café☕.com", L"🍕.ws",
    };
    for (const wchar_t* name : kNames) {
        // Also with accents and syllables in pieces, as some phones write them.
        std::wstring pieces(4 * wcslen(name) + 16, L'\0');
        pieces.resize(static_cast<size_t>(NormalizeString(NormalizationD, name, -1, pieces.data(), static_cast<int>(pieces.size()))) - 1);
        for (const std::wstring& host : {std::wstring(name), pieces}) {
            const std::wstring link = L"https://" + host + L"/";
            // An emoji's variation selector is not part of the name.
            std::wstring expected = name;
            std::erase(expected, L'\uFE0F');
            if (LinkHost(link) != expected || !LinkWarning(link).empty()) {
                throw Failure{ToUtf8(link + L" -> " + LinkHost(link) + L" | " + LinkWarning(link))};
            }
        }
    }
}

TEST(LinksAreReadAsBrowsersDo) {
    // The host browsers go to (checked against the WHATWG URL parser), and a
    // part of the warning; "" for links that need none, nullptr for any.
    struct Case {
        const wchar_t* link;
        const wchar_t* host;
        const wchar_t* warning;
    };
    static constexpr Case kCases[] = {
        {L"https://github.com/VitomDev", L"github.com", L""},
        {L"https://GitHub.com.", L"github.com", L""},
        {L"https://example.com:8443/a?b#c", L"example.com", L""},
        {L"https://example.com?@paypal.com", L"example.com", L""},
        {L"https://example.com#@paypal.com", L"example.com", L""},
        {L"https://medium.com/@someone/post", L"medium.com", L""},
        {L"https://example.com/a\\b", L"example.com", L""},
        {L"https://1password.com", L"1password.com", L""},
        {L"https://4chan.org", L"4chan.org", L""},
        {L"https://example.com:/", L"example.com", L""},
        {L"https://bit.ly./x", L"bit.ly", L"short link"},
        // A backslash ends the host, like a slash.
        {L"https://evil.example\\@paypal.com/", L"evil.example", L"goes to evil.example."},
        {L"https://evil.example\\.paypal.com/", L"evil.example", L"goes to evil.example."},
        {L"https://\\evil.example/paypal.com", L"evil.example", L"goes to evil.example."},
        {L"https:///evil.example/", L"evil.example", L"goes to evil.example."},
        {L"https:////\\/evil.example/", L"evil.example", L"goes to evil.example."},
        {L"https://paypal.com@evil.example/", L"evil.example", L"after an @: it goes to evil.example."},
        {L"https://paypal.com:443@evil.example/", L"evil.example", L"goes to evil.example."},
        {L"https://a@b@evil.example/", L"evil.example", L"goes to evil.example."},
        {L"https://paypal.com%2Flogin@evil.example/", L"evil.example", L"goes to evil.example."},
        {L"https://@evil.example/", L"evil.example", L"goes to evil.example."},
        // Escapes, full-width letters and dots, invisible characters.
        {L"https://%65vil.example/", L"evil.example", L"goes to evil.example."},
        {L"https://evil%2Eexample/", L"evil.example", L"goes to evil.example."},
        {L"https://evil\uFF0Eexample/", L"evil.example", L"goes to evil.example."},
        {L"https://evil\u3002example/", L"evil.example", L"goes to evil.example."},
        {L"https://evil\uFF61example/", L"evil.example", L"goes to evil.example."},
        {L"https://\uFF45vil.example/", L"evil.example", L"goes to evil.example."},
        {L"https://ev\u00ADil.example/", L"evil.example", L"goes to evil.example."},
        {L"https://ev\u200Bil.example/", L"evil.example", L"goes to evil.example."},
        // Addresses in any form.
        {L"https://192.168.1.10/login", L"192.168.1.10", L"bare IP address (192.168.1.10)"},
        {L"https://127.0.0.1./", L"127.0.0.1", L"bare IP address"},
        {L"https://2130706433/", L"127.0.0.1", L"goes to 127.0.0.1."},
        {L"https://0x7f000001/", L"127.0.0.1", L"goes to 127.0.0.1."},
        {L"https://0X7F.1/", L"127.0.0.1", L"goes to 127.0.0.1."},
        {L"https://0177.0.0.01/", L"127.0.0.1", L"goes to 127.0.0.1."},
        {L"https://192.168.257/", L"192.168.1.1", L"goes to 192.168.1.1."},
        {L"https://\uFF11.1.1.1/", L"1.1.1.1", L"goes to 1.1.1.1."},
        {L"https://paypal.com@2130706433/", L"127.0.0.1", L"goes to 127.0.0.1."},
        {L"https://[2001:DB8::1]:8080/", L"[2001:db8::1]", L"bare IP address"},
        // Refused by browsers.
        {L"https://///", L"", L"not a valid one"},
        {L"https://?paypal.com", L"", L"not a valid one"},
        {L"https://user@/paypal.com", L"", L"not a valid one"},
        {L"https://1.2.3.4.5/", L"", L"not a valid one"},
        {L"https://256.1.1.1/", L"", L"not a valid one"},
        {L"https://1.2.3.08/", L"", L"not a valid one"},
        {L"https://example.com:99999/", L"", L"not a valid one"},
        {L"https://example.com:80a/", L"", L"not a valid one"},
        {L"https://evil.example%2F.paypal.com/", L"", L"not a valid one"},
        {L"https://evil.example\uFF0Fpaypal.com/", L"", L"not a valid one"},
        {L"https://moc.\u202Elapyap/", L"", L"not a valid one"},
        {L"https://[::1/", L"", L"not a valid one"},
        // International names people do have.
        {L"https://m\u00FCnchen.de/", L"m\u00FCnchen.de", L""},
        {L"https://M\u00DCNCHEN.de/", L"m\u00FCnchen.de", L""},
        {L"https://mu\u0308nchen.de/", L"m\u00FCnchen.de", L""},
        {L"https://xn--mnchen-3ya.de/", L"m\u00FCnchen.de", L""},
        {L"https://m%C3%BCnchen.de/", L"m\u00FCnchen.de", L"goes to m\u00FCnchen.de."},
        {L"https://espa\u00F1a.es/", L"espa\u00F1a.es", L""},
        {L"https://stra\u00DFe.de/", L"stra\u00DFe.de", L""},
        {L"https://paral\u00B7lel.cat/", L"paral\u00B7lel.cat", L""},
        {L"https://\u043F\u0440\u0438\u043C\u0435\u0440.com/", L"\u043F\u0440\u0438\u043C\u0435\u0440.com", L""},
        {L"https://\u0440\u0435\u0441\u0443\u0440\u0441.\u0440\u0444/", L"\u0440\u0435\u0441\u0443\u0440\u0441.\u0440\u0444", L""},
        {L"https://\u65E5\u672C\u8A9E.jp/", L"\u65E5\u672C\u8A9E.jp", L""},
        {L"https://\u30B3\u30FC\u30D2\u30FCshop.jp/", L"\u30B3\u30FC\u30D2\u30FCshop.jp", L""},
        {L"https://\uD55C\uAD6D.kr/", L"\uD55C\uAD6D.kr", L""},
        {L"https://\u0645\u062B\u0627\u0644.com/", L"\u0645\u062B\u0627\u0644.com", L""},
        {L"https://\u0909\u0926\u093E\u0939\u0930\u0923.com/", L"\u0909\u0926\u093E\u0939\u0930\u0923.com", L""},
        {L"https://\u03C0\u03B1\u03C1\u03AC\u03B4\u03B5\u03B9\u03B3\u03BC\u03B1.gr/",
         L"\u03C0\u03B1\u03C1\u03AC\u03B4\u03B5\u03B9\u03B3\u03BC\u03B1.gr", L""},
        {L"http://m\u00FCnchen.de/", L"m\u00FCnchen.de", L"not encrypted"},
        // Look-alikes: a Cyrillic letter among Latin ones, whole words made of
        // look-alike letters, phonetic letters, symbols, accents on known names.
        {L"https://p\u0430ypal.com/", L"xn--pypal-4ve.com", L"its real name is xn--pypal-4ve.com."},
        {L"https://xn--pypal-4ve.com/", L"xn--pypal-4ve.com", L"look-alike letters"},
        {L"https://xn--a/", L"xn--a", L"look-alike letters"},
        {L"https://xn--pple-43d.com/", L"xn--pple-43d.com", L"look-alike letters"},
        {L"https://\u0430\u0440\u0440\u04CF\u0435.com/", L"xn--80ak6aa92e.com", L"look-alike letters"},
        {L"https://g\u03BFogle.com/", L"xn--gogle-rce.com", L"look-alike letters"},
        {L"https://\u0261oogle.com/", L"xn--oogle-qmc.com", L"look-alike letters"},
        {L"https://paypa\u013A.com/", L"xn--paypa-b6a.com", L"look-alike letters"},
        {L"https://p\u00E1ypal-login.com/", L"xn--pypal-login-k7a.com", L"look-alike letters"},
        {L"https://paypal.com\u2044login.evil.example/", nullptr, L"look-alike letters"},
        {L"https://p\u00E1ypal-espa\u00F1a.com/", nullptr, L"look-alike letters"},
        {L"https://soporte-am\u00E1zon.com/", nullptr, L"look-alike letters"},
        {L"https://xn--0880ak6aa92e.es/", L"xn--0880ak6aa92e.es", L"look-alike letters"},  // letters nobody defined
        // Letters like a slash or a dot after what seems a whole name.
        {L"https://google.com\u30CElogin.evil.example/", L"google.xn--comlogin-634g.evil.example", L"look-alike letters"},
        {L"https://google.com\u30CE\u65E5\u672C.evil.example/", nullptr, L"look-alike letters"},
        {L"https://paypal.com-\u4E00-x.evil.example/", nullptr, L"look-alike letters"},
        {L"https://bbva.es\u4E36acceso.evil.example/", nullptr, L"look-alike letters"},
        {L"https://bbva.es\u4E36-acceso.evil.example/", nullptr, L"look-alike letters"},
        {L"https://bbva.es\u4E36\u00E1rea.evil.example/", nullptr, L"look-alike letters"},
        {L"https://bbva.es\u30CE-acceso.evil.example/", nullptr, L"look-alike letters"},
        {L"https://www.correos.es\u3033\u00E1rea-cliente.evil.example/", nullptr, L"look-alike letters"},
        {L"https://amazon.co.uk\u4E36-login.evil.example/", nullptr, L"look-alike letters"},
        {L"https://google.com\uFF89login.evil.example/", L"google.xn--comlogin-634g.evil.example", L"look-alike letters"},
        {L"https://paypal.com\u4E36login.evil.example/", L"paypal.xn--comlogin-yf0m.evil.example", L"look-alike letters"},
        {L"https://apple.com\u3033login.evil.example/", nullptr, L"look-alike letters"},
        {L"https://paypal\u30FBcom.evil.example/", L"xn--paypalcom-gl5h.evil.example", L"look-alike letters"},
        // Invisible letters.
        {L"https://google.com\u3164login.evil.example/", L"google.comlogin.evil.example", L"goes to google.comlogin.evil.example."},
        {L"https://google.com\u1160login.evil.example/", L"google.comlogin.evil.example", L"goes to google.comlogin.evil.example."},
        {L"https://google.com\u115Flogin.evil.example/", L"google.comlogin.evil.example", L"goes to google.comlogin.evil.example."},
        {L"https://google.com\uFFA0login.evil.example/", L"google.comlogin.evil.example", L"goes to google.comlogin.evil.example."},
        {L"https://google\U000E0100.com/", L"google.com", L"goes to google.com."},
        {L"https://google\U000E01EF.com/", L"google.com", L"goes to google.com."},
        {L"https://google\U0001D173.com/", L"google.com", L"goes to google.com."},
        {L"https://google\U0001D17A.com/", L"google.com", L"goes to google.com."},
        // Mapped as browsers do.
        {L"https://\u0130stanbul.com.tr/", L"xn--istanbul-o0e.com.tr", L"look-alike letters"},
        {L"https://STRA\u1E9EE.de/", L"stra\u00DFe.de", L""},
        {L"https://.example.com/", L".example.com", L""},
        {L"https://[]/", L"", L"not a valid one"},
        {L"https://paypal\u05D5.com/", L"", L"not a valid one"},
        {L"https://1\u05D0*.com/", L"", L"not a valid one"},
        // Letters newer than the ICU of some versions of Windows, or that it
        // reads in another way.
        {L"https://\u0413\u04C0\u0430\u043B\u0433\u04C0\u0430\u0439.com/", L"\u0433\u04CF\u0430\u043B\u0433\u04CF\u0430\u0439.com", L""},
        {L"https://\u10A0\u10A1.com/", L"\u2D00\u2D01.com", L""},
        {L"https://\u0378.com/", L"\uFFFD.com", L"can't tell for sure which site it opens. It reads \uFFFD.com."},
        {L"https://paypal.com\u0378\uFF0E\uFF45vil.example/", L"paypal.com\uFFFD.evil.example", L"can't tell for sure"},
        {L"https://\U0002F868.com/", nullptr, nullptr},
        {L"https://paypal.com@\u0378.example/", L"\uFFFD.example", L"can't tell for sure"},
        {L"https://\u0378\uFF0Fpaypal.com/", L"", L"not a valid one"},
        {L"https://\u0378\u202E.com/", L"", L"not a valid one"},
        {L"https://\uE000.com/", L"", L"not a valid one"},
        {L"https://\uFDD0.com/", L"", L"not a valid one"},
        {L"https://user@p\u0430ypal.com/", L"xn--pypal-4ve.com", L"goes to xn--pypal-4ve.com."},
    };
    for (const Case& item : kCases) {
        const std::wstring host = LinkHost(item.link);
        const std::wstring warning = LinkWarning(item.link);
        const bool warned = !item.warning ? !warning.empty() : *item.warning ? warning.find(item.warning) != std::wstring::npos : warning.empty();
        if ((item.host && host != item.host) || !warned) {
            throw Failure{ToUtf8(std::wstring(item.link) + L" -> " + host + L" | " + warning)};
        }
    }
    // As long as a code can be, and longer than any host.
    std::wstring dashes = L"https://\u00F1";
    for (int i = 0; i < 2000; ++i) dashes += L"-a";
    LinkWarning(dashes + L"/");
    CHECK(!LinkWarning(dashes + dashes + L"/").empty());
}

TEST(PercentEncodingKeepsUnicode) {
    const std::wstring text = L"a b/\u00f1?\U0001F600";
    CHECK(PercentDecode(PercentEncode(text)) == text);
    CHECK(PercentDecode(L"100%") == L"100%");  // A stray percent sign stays as it is.
    CHECK(PercentDecode(L"\U0001F600%20x") == L"\U0001F600 x");
}

// --- Images and clipboard ---------------------------------------------------------------

TEST(PngRoundTrip) {
    const auto matrix = EncodeQrCode(L"png");
    const BgraImage image = RenderQrCode(*matrix, 4);
    const std::vector<uint8_t> png = EncodePng(image);
    CHECK(png.size() > 8 && png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');
    const auto decoded = DecodeImage(png);
    CHECK(decoded && decoded->width == image.width && decoded->height == image.height);
    CHECK(decoded->pixels == image.pixels);

    const fs::path file = TemporaryFile(L"code.png");
    fs::create_directories(file.parent_path());
    CHECK(SavePng(image, file));
    CHECK(fs::file_size(file) == png.size());
    fs::remove(file);
}

TEST(ClipboardTextStopsAtTheEndOfItsBlock) {
    const wchar_t block[] = {L'a', L'b', L'c', L'd'};  // no final zero
    CHECK(ClipboardBlockText(block, sizeof(block)) == L"abcd");
    CHECK(ClipboardBlockText(block, 5) == L"ab");
    CHECK(ClipboardBlockText(block, 0).empty());
    CHECK(ClipboardBlockText(L"ab\0cd", 12) == L"ab");
}

TEST(ClipboardStoresUnicodeText) {
    const auto previous = GetClipboardText(nullptr);
    const std::wstring text = L"Kodo \u00f1 \u65e5\u672c\u8a9e \U0001F600\r\nline 2";
    CHECK(SetClipboardText(nullptr, text));
    CHECK(GetClipboardText(nullptr) == text);
    if (previous) SetClipboardText(nullptr, *previous);
}

TEST(ClipboardStoresImagesAsBitmapAndPng) {
    const auto previous = GetClipboardText(nullptr);
    const BgraImage image = RenderQrCode(*EncodeQrCode(L"clipboard"), 3);
    CHECK(SetClipboardImage(nullptr, image));
    CHECK(IsClipboardFormatAvailable(CF_DIB));
    CHECK(IsClipboardFormatAvailable(RegisterClipboardFormatW(L"PNG")));
    // What another app pastes is the same code.
    CHECK(OpenClipboard(nullptr));
    const auto* header = static_cast<const BITMAPINFOHEADER*>(GlobalLock(GetClipboardData(CF_DIB)));
    CHECK(header && header->biWidth == image.width && header->biHeight == image.height);
    BgraImage pasted;
    pasted.width = header->biWidth;
    pasted.height = header->biHeight;
    pasted.pixels.resize(static_cast<size_t>(pasted.width) * pasted.height * 4);
    const auto* bits = reinterpret_cast<const uint8_t*>(header + 1);
    for (int y = 0; y < pasted.height; ++y) {
        std::copy_n(bits + static_cast<size_t>(pasted.height - 1 - y) * pasted.width * 4, static_cast<size_t>(pasted.width) * 4,
                    &pasted.pixels[static_cast<size_t>(y) * pasted.width * 4]);
    }
    GlobalUnlock(GetClipboardData(CF_DIB));
    CloseClipboard();
    const auto found = DecodeQrCodes(pasted);
    CHECK(found.size() == 1 && found[0] == L"clipboard");
    if (previous) SetClipboardText(nullptr, *previous);
}

TEST(ReadsACodeShownOnTheRealScreen) {
    // Draws a code in a topmost window and reads it back from a screen capture,
    // the same path as the Read QR shortcut.
    const BgraImage code = RenderQrCode(*EncodeQrCode(L"on screen"), 4);
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"KodoTestCode";
    RegisterClassW(&wc);
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"", WS_POPUP | WS_VISIBLE, 100, 100,
                                  code.width, code.height, nullptr, nullptr, wc.hInstance, nullptr);
    CHECK(window);
    HDC dc = GetDC(window);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), code.width, -code.height, 1, 32, BI_RGB};
    for (int i = 0; i < 10; ++i) {
        SetDIBitsToDevice(dc, 0, 0, code.width, code.height, 0, 0, 0, code.height, code.pixels.data(), &info, DIB_RGB_COLORS);
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
        Sleep(30);
    }
    RECT bounds;
    GetWindowRect(window, &bounds);
    auto snapshot = ScreenSnapshot::Capture();
    ReleaseDC(window, dc);
    DestroyWindow(window);
    CHECK(snapshot);
    const POINT topLeft = ScreenToSnapshot({bounds.left, bounds.top}, snapshot->bounds());
    const BgraImage captured = snapshot->Crop(RECT{topLeft.x - 20, topLeft.y - 20, topLeft.x + code.width + 20, topLeft.y + code.height + 20});
    const auto found = DecodeQrCodes(captured);
    if (found.empty()) SKIP("the test window was not visible (locked or remote session)");
    CHECK(found[0] == L"on screen");
}

// --- History ----------------------------------------------------------------------------

TEST(HistoryKeepsNewestFirst) {
    const fs::path file = TemporaryFile(L"history.txt");
    History history(file);
    history.Clear();
    CHECK(history.Load().empty());
    CHECK(history.Add(HistoryEntry::Origin::Read, L"first", 100));
    CHECK(history.Add(HistoryEntry::Origin::Created, L"line 1\nline 2\twith \\ tab", 200));
    const auto entries = history.Load();
    CHECK(entries.size() == 2);
    CHECK(entries[0].text == L"line 1\nline 2\twith \\ tab" && entries[0].origin == HistoryEntry::Origin::Created && entries[0].time == 200);
    CHECK(entries[1].text == L"first" && entries[1].origin == HistoryEntry::Origin::Read);
    CHECK(history.Remove(1));
    CHECK(history.Load().size() == 1);
    CHECK(history.Clear());
    CHECK(!fs::exists(file));
}

TEST(HistoryDoesNotRepeatTheNewestEntry) {
    History history(TemporaryFile(L"history-repeat.txt"));
    history.Clear();
    history.Add(HistoryEntry::Origin::Read, L"same", 1);
    history.Add(HistoryEntry::Origin::Read, L"same", 5);
    const auto entries = history.Load();
    CHECK(entries.size() == 1 && entries[0].time == 5);
    CHECK(!history.Add(HistoryEntry::Origin::Read, L"   ", 6));  // Blank text is not stored.
    history.Clear();
}

TEST(FavoritesStayOnTopAndSurviveClearing) {
    History history(TemporaryFile(L"history-favorites.txt"));
    history.Clear();
    history.Add(HistoryEntry::Origin::Read, L"wifi", 1);
    history.Add(HistoryEntry::Origin::Read, L"other", 2);
    CHECK(history.Load()[1].text == L"wifi");
    CHECK(history.SetFavorite(1, true));
    auto entries = history.Load();
    CHECK(entries[0].text == L"wifi" && entries[0].favorite && !entries[1].favorite);
    // New codes go below the favorites; reading a favorite again keeps it in place.
    history.Add(HistoryEntry::Origin::Read, L"newest", 3);
    history.Add(HistoryEntry::Origin::Created, L"wifi", 4);
    entries = history.Load();
    CHECK(entries.size() == 3 && entries[0].text == L"wifi" && entries[0].time == 4 && entries[1].text == L"newest");
    // The limit never drops a favorite.
    for (int i = 0; i < static_cast<int>(History::kMaxEntries) + 5; ++i) history.Add(HistoryEntry::Origin::Read, std::to_wstring(i), 10 + i);
    entries = history.Load();
    CHECK(entries.size() == History::kMaxEntries + 1 && entries[0].text == L"wifi");
    CHECK(history.ClearKeepingFavorites());
    entries = history.Load();
    CHECK(entries.size() == 1 && entries[0].text == L"wifi");
    CHECK(history.SetFavorite(0, false));
    CHECK(history.ClearKeepingFavorites());
    CHECK(history.Load().empty());
}

TEST(HistoryIsLimited) {
    History history(TemporaryFile(L"history-limit.txt"));
    history.Clear();
    for (int i = 0; i < static_cast<int>(History::kMaxEntries) + 15; ++i) {
        history.Add(HistoryEntry::Origin::Created, L"entry " + std::to_wstring(i), i);
    }
    const auto entries = history.Load();
    CHECK(entries.size() == History::kMaxEntries);
    CHECK(entries.front().text == L"entry " + std::to_wstring(History::kMaxEntries + 14));
    history.Clear();
}

TEST(EveryFavoriteIsKept) {
    const fs::path file = TemporaryFile(L"history-many.txt");
    fs::create_directories(file.parent_path());
    {
        std::ofstream lines(file, std::ios::binary);
        for (int i = 0; i < 500; ++i) lines << "R*\t1\tfavorite " << i << "\n";
        lines << "R\t1\trecent\n";
    }
    History history(file);
    CHECK(history.Add(HistoryEntry::Origin::Read, L"new", 2));
    const auto entries = history.Load();
    CHECK(entries.size() == 502 && entries[499].favorite && entries[500].text == L"new" && entries[501].text == L"recent");
    history.Clear();
}

TEST(AHistoryThatCannotBeReadIsLeftAlone) {
    const fs::path file = TemporaryFile(L"history-locked.txt");
    History history(file);
    history.Clear();
    CHECK(history.Read() && history.Read()->empty());  // no file yet
    CHECK(history.Add(HistoryEntry::Origin::Read, L"kept", 1));
    // Another program has it open: writing is allowed to it, reading isn't.
    HANDLE lock = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    const bool unreadable = !history.Read();
    const bool added = history.Add(HistoryEntry::Origin::Read, L"new", 2);
    const bool cleared = history.ClearKeepingFavorites();
    CloseHandle(lock);
    CHECK(unreadable && !added && !cleared);
    CHECK(history.Load().size() == 1 && history.Load()[0].text == L"kept");
    history.Clear();
}

TEST(ClearingLeavesNoTemporaryFile) {
    const fs::path file = TemporaryFile(L"history-temporary.txt");
    const fs::path temporary = file.wstring() + L".tmp";
    History history(file);
    CHECK(history.Add(HistoryEntry::Origin::Read, L"secret", 1));
    std::ofstream(temporary, std::ios::binary) << "R\t1\tsecret\n";
    CHECK(history.ClearKeepingFavorites());
    CHECK(!fs::exists(file) && !fs::exists(temporary));
}

TEST(HistoryKeepsAFileItCanOnlyReadInPart) {
    const fs::path file = TemporaryFile(L"history-part.txt");
    fs::create_directories(file.parent_path());
    {
        std::ofstream out(file, std::ios::binary);
        for (int i = 0; i < 90; ++i) out << "R\t" << 1700000000 + i << "\t" << std::string(1000, 'a') << i << "\n";
    }
    const auto size = fs::file_size(file);
    History history(file);
    CHECK(history.Load().size() == 90);
    {
        // Reading fails from here on, as on a damaged disk.
        const HANDLE other = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                         nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(other != INVALID_HANDLE_VALUE);
        OVERLAPPED part{};
        part.Offset = 50'000;
        const bool locked = LockFileEx(other, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1000, 0, &part) != FALSE;
        const bool readable = history.Read().has_value();
        const bool changed = history.Add(HistoryEntry::Origin::Read, L"new", 1) || history.Remove(0) || history.SetFavorite(0, true) ||
                             history.ClearKeepingFavorites();
        CloseHandle(other);
        CHECK(locked && !readable && !changed);
    }
    CHECK(fs::file_size(file) == size && history.Load().size() == 90);
    CHECK(history.Add(HistoryEntry::Origin::Read, L"new", 1700001000) && history.Load().size() == 91);
    history.Clear();
}

TEST(HistoryIgnoresDamagedLines) {
    const fs::path file = TemporaryFile(L"history-damaged.txt");
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary) << "garbage\nR\t10\tgood\nX\t1\tbad\n\nC\tnot a number\tstill text\n";
    const auto entries = History(file).Load();
    CHECK(entries.size() == 2 && entries[0].text == L"good" && entries[1].text == L"still text");
    History(file).Clear();
}

TEST(TimesAreReadable) {
    const int64_t now = UnixTimeNow();
    CHECK(FormatTime(now).size() == 5);  // "14:05"
    CHECK(FormatTime(now - 24 * 3600).rfind(L"Yesterday ", 0) == 0);
    CHECK(FormatTime(0).find(L"1970") != std::wstring::npos || FormatTime(0).find(L"1969") != std::wstring::npos);
}

TEST(TextHelpers) {
    CHECK(ToWindowsLineBreaks(L"a\nb\r\nc\rd") == L"a\r\nb\r\nc\r\nd");
    CHECK(ToUnixLineBreaks(L"a\r\nb\rc") == L"a\nb\nc");
    CHECK(Trim(L"  x y \n") == L"x y");
    CHECK(OneLinePreview(L"one\n  two   three", 100) == L"one two three");
    CHECK(OneLinePreview(L"abcdefghij", 4) == L"abcd\u2026");
    CHECK(FromUtf8(ToUtf8(L"\u00f1\U0001F600")) == L"\u00f1\U0001F600");
}

// --- Settings and Start with Windows ---------------------------------------------------

TEST(SettingsPersist) {
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestSettingsKey);
    Settings settings = Settings::Load(kTestSettingsKey);
    CHECK(settings.readHotkey == (Hotkey{MOD_CONTROL | MOD_SHIFT, 'Q'}));
    CHECK(settings.createHotkey == (Hotkey{MOD_CONTROL | MOD_SHIFT, 'G'}));
    CHECK(settings.cameraHotkey == (Hotkey{MOD_CONTROL | MOD_SHIFT | MOD_ALT, 'Q'}));
    CHECK(settings.keepHistory);

    settings.readHotkey = {MOD_CONTROL | MOD_ALT, 'R'};
    settings.keepHistory = false;
    CHECK(settings.Save(kTestSettingsKey));
    const Settings loaded = Settings::Load(kTestSettingsKey);
    CHECK(loaded.readHotkey == settings.readHotkey && loaded.createHotkey == settings.createHotkey);
    CHECK(!loaded.keepHistory);
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestSettingsKey);
}

TEST(InvalidStoredShortcutsFallBackToDefaults) {
    HKEY key;
    CHECK(RegCreateKeyExW(HKEY_CURRENT_USER, kTestSettingsKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS);
    const DWORD noModifier = Pack({0, 'Q'});
    RegSetValueExW(key, L"ReadHotkey", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&noModifier), sizeof(noModifier));
    RegCloseKey(key);
    CHECK(Settings::Load(kTestSettingsKey).readHotkey == (Hotkey{MOD_CONTROL | MOD_SHIFT, 'Q'}));

    // Two equal shortcuts cannot both work.
    const DWORD same = Pack({MOD_CONTROL | MOD_SHIFT, 'G'});
    RegSetKeyValueW(HKEY_CURRENT_USER, kTestSettingsKey, L"ReadHotkey", REG_DWORD, &same, sizeof(same));
    const Settings loaded = Settings::Load(kTestSettingsKey);
    CHECK(!(loaded.readHotkey == loaded.createHotkey));
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestSettingsKey);
}

TEST(CameraChoicePersists) {
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestSettingsKey);
    CHECK(Settings::Load(kTestSettingsKey).camera.empty());
    CHECK(Settings::Load(kTestSettingsKey).cameraMirror);
    Settings settings;
    settings.camera = L"\\\\?\\usb#vid_046d&pid_082d#{e5323777-f976-4f5b-9b55-b94699c46e44}\\global";
    settings.cameraMirror = false;
    CHECK(settings.Save(kTestSettingsKey));
    const Settings loaded = Settings::Load(kTestSettingsKey);
    CHECK(loaded.camera == settings.camera && !loaded.cameraMirror);
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestSettingsKey);
}

TEST(CameraShortcutPersistsAndMustBeUnique) {
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestSettingsKey);
    Settings settings;
    settings.cameraHotkey = {MOD_CONTROL | MOD_ALT, 'W'};
    CHECK(settings.Save(kTestSettingsKey));
    CHECK(Settings::Load(kTestSettingsKey).cameraHotkey == settings.cameraHotkey);
    // The camera shortcut taken by Read falls back to the defaults.
    settings.cameraHotkey = settings.readHotkey;
    CHECK(settings.Save(kTestSettingsKey));
    const Settings loaded = Settings::Load(kTestSettingsKey);
    CHECK(!(loaded.cameraHotkey == loaded.readHotkey));
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestSettingsKey);
}

TEST(FirstRunIsReportedOnce) {
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestSettingsKey);
    CHECK(ConsumeFirstRun(kTestSettingsKey));
    CHECK(!ConsumeFirstRun(kTestSettingsKey));
    CHECK(Settings{}.Save(kTestSettingsKey));
    CHECK(!ConsumeFirstRun(kTestSettingsKey));
    RegDeleteTreeW(HKEY_CURRENT_USER, kTestSettingsKey);
}

TEST(AutostartCanBeEnabledDisabledAndReenabled) {
    const std::wstring exe = L"C:\\Program Files\\Kodo Test\\Kodo.exe";
    SetAutostartEnabled(false, exe, kTestRunValue);
    CHECK(!IsAutostartEnabled(kTestRunValue));
    CHECK(SetAutostartEnabled(true, exe, kTestRunValue));
    CHECK(IsAutostartEnabled(kTestRunValue));
    CHECK(SetAutostartEnabled(true, exe, kTestRunValue));
    wchar_t value[512]{};
    DWORD size = sizeof(value);
    CHECK(RegGetValueW(HKEY_CURRENT_USER, kRunKey, kTestRunValue, RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS);
    CHECK(std::wstring(value) == L"\"C:\\Program Files\\Kodo Test\\Kodo.exe\" --background");
    CHECK(SetAutostartEnabled(false, exe, kTestRunValue));
    CHECK(!IsAutostartEnabled(kTestRunValue));
}

TEST(AutostartRespectsTaskManagerDisable) {
    const std::wstring exe = L"C:\\Kodo\\Kodo.exe";
    CHECK(SetAutostartEnabled(true, exe, kTestRunValue));
    // Task Manager marks a disabled startup entry with an odd first byte.
    const BYTE disabled[12]{3};
    RegSetKeyValueW(HKEY_CURRENT_USER, kStartupApprovedKey, kTestRunValue, REG_BINARY, disabled, sizeof(disabled));
    CHECK(!IsAutostartEnabled(kTestRunValue));
    CHECK(SetAutostartEnabled(true, exe, kTestRunValue));
    CHECK(IsAutostartEnabled(kTestRunValue));
    CHECK(SetAutostartEnabled(false, exe, kTestRunValue));
}

// --- Application lifecycle ----------------------------------------------------------------------

namespace {

HWND FindKodoWindow() { return FindWindowW(L"KodoQRInstantTray", nullptr); }

PROCESS_INFORMATION StartKodo() {
    std::wstring command = L"\"" + (buildDir / L"Kodo.exe").wstring() + L"\" --background";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process);
    if (process.hThread) CloseHandle(process.hThread);
    return process;
}

HWND WaitForKodoWindow() {
    for (int i = 0; i < 100; ++i) {
        if (HWND window = FindKodoWindow()) return window;
        Sleep(50);
    }
    return nullptr;
}

}  // namespace

TEST(ReadSoundIsEmbedded) {
    if (!fs::exists(buildDir / L"Kodo.exe")) SKIP("Kodo.exe not built");
    HMODULE exe = LoadLibraryExW((buildDir / L"Kodo.exe").c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    CHECK(exe);
    HRSRC sound = FindResourceW(exe, MAKEINTRESOURCEW(2), L"WAVE");
    CHECK(sound && SizeofResource(exe, sound) > 1000);
    const auto* data = static_cast<const char*>(LockResource(LoadResource(exe, sound)));
    CHECK(data && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WAVE", 4) == 0);
    FreeLibrary(exe);
}

TEST(SingleInstanceAndCleanShutdown) {
    if (!fs::exists(buildDir / L"Kodo.exe")) SKIP("Kodo.exe not built");
    if (FindKodoWindow()) SKIP("Kodo is already running on this machine");

    // Keep the user's first-run state: mark it done for this run, restore it after.
    const bool firstRunPending = ConsumeFirstRun();
    struct RestoreFirstRun {
        bool pending;
        ~RestoreFirstRun() {
            if (pending) RegDeleteKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"FirstRunDone");
        }
    } restoreFirstRun{firstRunPending};

    // Hold Kodo's default shortcut so it starts with a conflict: it must keep running.
    const bool holdingShortcut = RegisterHotKey(nullptr, 0x6B3, MOD_CONTROL | MOD_SHIFT, 'Q') != FALSE;

    PROCESS_INFORMATION first = StartKodo();
    CHECK(first.hProcess != nullptr);
    HWND window = WaitForKodoWindow();
    CHECK(window != nullptr);

    // A second launch exits at once and leaves the first one running.
    PROCESS_INFORMATION second = StartKodo();
    CHECK(second.hProcess != nullptr);
    CHECK(WaitForSingleObject(second.hProcess, 5000) == WAIT_OBJECT_0);
    DWORD secondExit = 1;
    GetExitCodeProcess(second.hProcess, &secondExit);
    CloseHandle(second.hProcess);
    CHECK(secondExit == 0);
    CHECK(WaitForSingleObject(first.hProcess, 0) == WAIT_TIMEOUT);
    if (holdingShortcut) UnregisterHotKey(nullptr, 0x6B3);

    // WM_CLOSE is what the installer sends; Kodo must exit cleanly.
    PostMessageW(window, WM_CLOSE, 0, 0);
    CHECK(WaitForSingleObject(first.hProcess, 5000) == WAIT_OBJECT_0);
    DWORD firstExit = 1;
    GetExitCodeProcess(first.hProcess, &firstExit);
    CloseHandle(first.hProcess);
    CHECK(firstExit == 0);
    CHECK(FindKodoWindow() == nullptr);
}

// --- Runner -----------------------------------------------------------------------------------------

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    // Capture coordinates are physical pixels, as in Kodo.exe.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    buildDir = argc > 1 ? fs::path(argv[1]) : fs::path(argv[0]).parent_path();
    const bool noDevices = argc > 2 && std::wstring_view(argv[2]) == L"--no-devices";
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 2;

    int passed = 0, failed = 0, skipped = 0;
    for (const auto& test : Tests()) {
        try {
            if (noDevices && std::any_of(std::begin(kDeviceTests), std::end(kDeviceTests),
                                         [&](const char* name) { return std::strcmp(name, test.name) == 0; })) {
                throw Skip{"--no-devices"};
            }
            test.run();
            ++passed;
            std::cout << "PASS " << test.name << "\n";
        } catch (const Skip& skip) {
            ++skipped;
            std::cout << "SKIP " << test.name << ": " << skip.reason << "\n";
        } catch (const Failure& failure) {
            ++failed;
            std::cout << "FAIL " << test.name << ": " << failure.message << "\n";
        } catch (const std::exception& e) {
            ++failed;
            std::cout << "FAIL " << test.name << ": exception: " << e.what() << "\n";
        }
    }
    std::error_code error;
    fs::remove_all(TemporaryFile(L"").parent_path(), error);
    std::cout << "\n" << passed << " passed, " << failed << " failed, " << skipped << " skipped\n";
    CoUninitialize();
    return failed == 0 ? 0 : 1;
}
