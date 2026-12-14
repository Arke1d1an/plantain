# Changelog

## 1.1.0 (December 2026)
**New look**
- Plantain has an app icon: a high-res plantain on a transparent background (`art/make_icon.swift` draws it).

**Security**
- VBAN only connects to local-network addresses (10.x, 172.16–31.x, 192.168.x, link-local, Tailscale-style 100.64.x and loopback). It refuses public internet IPs.
- Incoming audio is accepted only from the PC you named, always. The old "accept from anyone" switch is gone.
- Incoming samples are cleaned: NaN or infinite values become silence and huge values are clamped. A bad packet can no longer break the mixer's EQ and compressor until restart.
- Packet flood protection: at most 4000 VBAN packets per second (normal is about 190).
- Ports below 1024 are refused.
- Saved settings are re-checked on launch.
- The app is signed with Apple's **hardened runtime** (blocks code injection), with microphone access as the only exception. C code is built with stack protection and `_FORTIFY_SOURCE`.

**Community**
- New GitHub forms for suggestions and bug reports.

Note: macOS will ask for microphone access once more after updating, because the app's signature changed.

## 1.0.0 (December 2026)
- First public release.
- Virtual driver with 4 loopback devices (Virtual In, Virtual AUX, Bus B1, Bus B2).
- Mixer with 3 hardware + 2 virtual inputs and A1–A3 / B1–B2 buses. Each strip has EQ, gate, compressor, pan, mute, solo and mono.
- VBAN send and receive, compatible with Voicemeeter.
- Two-sided audio doctor (Mac + Windows) with tamper-checked script delivery.

## Coming next
Updates are coming. Follow the repo, or the HowToNewb channel, for news.
- Signed and notarized release (no build step)
- More buses and strips, and saved scenes
- Menu-bar mode and keyboard shortcuts
- Tracking new Voicemeeter / VBAN releases for compatibility
