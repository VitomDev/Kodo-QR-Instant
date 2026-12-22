<p align="center"><img src="assets/kodo.png" width="96" alt="Kodo QR Instant"></p>

# 🔳 Kodo — QR Instant
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)

Read and create QR codes on your PC in a second. ⚡  
Press a shortcut, drag over a QR code anywhere on your screen, and see what's inside. Or turn your clipboard into a QR code, ready to scan with your phone.

Kodo lives in the notification area, uses almost no memory and works **offline**, on your PC.

<p align="center"><img src="assets/screenshots/screenshot-1.png" width="400" alt="Create a QR code">&nbsp;&nbsp;<img src="assets/screenshots/screenshot-2.png" width="420" alt="Read a QR code"></p>

---

## 🚀 Features

- 🔍 **Read a QR code** (`Ctrl + Shift + Q`): select an area of the screen and a small card shows what the code holds
  - 🔗 **Links**: open them in your browser or copy them. Short links (bit.ly…), look-alike addresses, bare IPs and unencrypted links get a warning and ask before opening
  - 📶 **Wi-Fi**: see the network name and password, copy either one
  - 📋 **Text**: copied straight to your clipboard
  - 📧 Emails, 📞 phone numbers, 💬 text messages, 👤 contacts (vCard / MeCard) and 📍 locations too
  - Several codes in the selection? Go through them with **Next code**
- 📷 **Read with the camera** (`Ctrl + Shift + Alt + Q`): a window opens your default camera; hold up a QR code (on your phone, a ticket, a poster…) and it's read the moment it's in view. Pick another camera if you have several, and turn the mirror view on or off
- ✨ **Create a QR code from the clipboard** (`Ctrl + Shift + G`): copy any text or link, press the shortcut and the code is there
  - 🖼️ **Copy image** to paste it into a chat or a document, or 💾 **Save PNG**
- 🧩 **Templates**: create codes for a 📶 **Wi-Fi network**, a 👤 **contact** (vCard) or an 📧 **email**, with a live preview
- 🕘 **History**: the codes you read and create, to show them again or copy their text. Mark the ones you reuse (your Wi-Fi, your contact card) as ⭐ **favorites** to keep them on top. Scanning a favorite link opens it right away. Stays on your PC, and you can turn it off
- ✨ A light sweeps over the code you selected, with a glow and a few sparks, and a soft glass sound plays (a green flash on the camera). You can turn the sound off
- 🖱️ Left-click the tray icon to read a code; right-click for the menu
- 🔒 100% offline: screenshots, camera images and codes never leave your PC. No telemetry, no accounts
- 🌍 Accents, emoji and any alphabet (日本語, Русский…) both when reading and creating
- 🌗 Reads dark-mode codes (light on dark), rotated and tiny on-screen codes
- 🖥️ Multiple monitors, mixed DPI scaling and monitors placed left of or above the main one
- 🌙 Clean Windows 11 look that follows your light or dark theme and accent color
- 🪶 Tiny: ~0.6 MB of memory and 0% CPU while idle, a ~2.6 MB installer, no .NET or Visual C++ runtime needed
- 🚦 Starts with Windows (you can turn it off)

---

## 📦 Install

Download `KodoSetup.exe` from [Releases](https://github.com/VitomDev/Kodo-QR-Instant/releases/latest) and run it.

> 🧰 **Recommended:** install it with [Vitool Box](https://github.com/VitomDev/Vitool-Box), which keeps all VitomDev apps in one place and installs or removes them with a switch.

- Per-user install, no admin rights needed
- Kodo starts right away and its icon appears in the notification area
- It starts with Windows from then on

Uninstalling (Settings → Apps) removes Kodo, its startup entry, its settings and its history.

---

## 🖱️ Usage

| Action | How |
| --- | --- |
| Read a QR code | `Ctrl + Shift + Q`, or left-click the tray icon, then drag over the code |
| Read with the camera | `Ctrl + Shift + Alt + Q`, or right-click the tray icon → **Read QR with camera** |
| Create a QR from the clipboard | `Ctrl + Shift + G`, or right-click the tray icon → **Create QR from clipboard** |
| Wi-Fi, contact or email code | Right-click the tray icon → **Create QR code…** and pick a template |
| History | Right-click the tray icon → **History** |
| Cancel a selection | `Esc` or right-click |
| Settings | Right-click the tray icon → **Settings** |
| Exit | Right-click the tray icon → **Exit Kodo** |

After reading, the card closes with `Esc`, the ✕ button or by clicking elsewhere. `Enter` runs the main action (e.g. **Open link**). If there's no QR code in the selection, Kodo tells you with a small *No QR code found* note.

🛡️ For your safety, Kodo only opens `http` and `https` links. Anything else (files, programs, other schemes) is shown as text, never run. The one exception is email: **Write email** on an email code opens your mail app with the message ready, and nothing is sent until you send it.

### ⚙️ Settings

- **Shortcuts** for reading and creating
- **History**: keep it or not, and clear it (favorites are kept)
- **Sound when a code is read**
- **Start with Windows**

---

## 🎯 What it reads

All QR code variants: **QR Code**, **Micro QR** and **rMQR**, as they appear on screen: in web pages, PDFs, images, videos or a video call.

Tip: select the code with a little space around it. Very small codes (2 pixels per module) are read too, but zooming in helps if a code is blurry.

Codes Kodo creates use the standard error correction level M (15%) and fit up to ~2,300 characters of plain text (fewer with accents or other alphabets). They are created at 1024 px for **Save PNG** and ~600 px for **Copy image**, so they stay sharp when printed.

---

## ⚡ Performance

Measured on the development PC (Windows 11):

| | |
| --- | --- |
| Idle CPU (60 s) | 0 ms |
| Idle memory | 0.6 MB working set, 2.1 MB private |
| Idle threads | 1 |
| `Kodo.exe` / installer | 1.3 MB / 2.6 MB |

---

## 🔧 Build

Requirements: Visual Studio 2022 or newer with the C++ x64 tools and Inno Setup 6 (`winget install JRSoftware.InnoSetup`).

```powershell
.\build.ps1
```

It downloads the pinned dependencies into `.deps/` (Windows SDK, CMake, Ninja and ZXing-C++, all verified by hash), builds everything, runs the tests and writes the installer to `dist/KodoSetup.exe`.

`.\build.ps1 -SkipTests` and `.\build.ps1 -SkipInstaller` skip those steps.

---

## 📚 Dependencies

- [ZXing-C++](https://github.com/zxing-cpp/zxing-cpp) — reading and creating QR codes
- [Windows Imaging Component](https://learn.microsoft.com/windows/win32/wic/-wic-about-windows-imaging-codec) — PNG images, built into Windows
- [Media Foundation](https://learn.microsoft.com/windows/win32/medfound/microsoft-media-foundation-sdk) — the camera, built into Windows
- [Interface Sounds by Kenney](https://kenney.nl/assets/interface-sounds) — the read sound (CC0)

See [third-party notices](THIRD-PARTY-NOTICES.md) for licenses.

---

## 🪟 Compatibility

Windows 10 (version 1809 or newer) and Windows 11, 64-bit.

---

## 🧪 Project Status

✅ Stable.  
This project is fully functional as-is and ready to use.
Future updates to improve features or the interface are not ruled out.

---

## 📄 License

[MIT](LICENSE) © VitomDev

The names and logos are not covered by the license: see [TRADEMARKS.md](TRADEMARKS.md). 💸 Kodo is free: if you paid for it, you were scammed. Get it only from GitHub or Vitool Box.

---

## 📲 Contact

Feel free to reach out or follow me:

- 🐙 GitHub: [@VitomDev](https://github.com/VitomDev)
- 🐦 Twitter/X: [@VitomDev](https://twitter.com/VitomDev)
- 🎮 Twitch: [@VitomDev](https://www.twitch.tv/VitomDev)
- 💼 LinkedIn: [VitomDev](https://www.linkedin.com/in/víctor-escós-batalla/)
