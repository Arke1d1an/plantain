# Plantain 🍌 — a free virtual audio mixer for Mac

**Created by Arkeidian** · [HowToNewb](https://www.youtube.com/@HowToNewb) · MIT License

Mac users have wanted a Voicemeeter Banana–style mixer for years. Plantain is one, written from scratch for macOS.
It also talks to Voicemeeter on Windows over the network (VBAN), so a Mac and a Windows streaming PC can share audio.

> Updates are on the way. Watch this repo for new releases. See [CHANGELOG.md](CHANGELOG.md).

## What it does

- **5 inputs:** 3 hardware (mics, interfaces) and 2 virtual (any Mac app can play into them).
- **5 outputs:** A1–A3 go to speakers or headphones. B1–B2 are virtual mics you can pick in Zoom, Discord, OBS and so on.
- **Per input:** gain fader, mute, solo, mono, pan, 3-band EQ, noise gate, compressor, and routing buttons for each output.
- **VBAN networking:** send any bus to a Voicemeeter PC, and play a PC's stream on any input strip.
- **Audio doctor:** one command checks the Mac *and* the Windows PC (Voicemeeter settings, firewall, actual packets) and lists what's wrong on each side.

## Install (build from source)

Needs macOS 13 or later and Apple's Command Line Tools (`xcode-select --install`).

```bash
git clone https://github.com/Arke1d1an/plantain.git
cd plantain
bash build.sh             # builds the app and the driver
bash install-driver.sh    # installs the virtual devices (asks for your password)
cp -R build/Plantain.app /Applications/   # optional: puts Plantain (with its icon) in Launchpad
open /Applications/Plantain.app
```

Remove the driver any time with `bash uninstall-driver.sh`.

## Quick setup

1. **System Settings › Sound › Output** → choose **Plantain Virtual In**. Mac audio now flows into the mixer.
2. In Plantain, set **A1** to your speakers or headphones.
3. Pick your mic on hardware strip 1. It's routed to **B1**.
4. In your call or stream app, choose **Plantain Bus B1** as the microphone.

### Mac ↔ Voicemeeter PC (VBAN)

1. In Plantain's VBAN bar, type the PC's IP, tick **Send** (pick a bus) and/or **Receive**.
2. In Voicemeeter, click **VBAN** and turn it on.
   - **Incoming stream:** name `Mac`, IP = your Mac's IP, port 6980, On.
   - **Outgoing stream:** IP = your Mac, port 6980, 48 kHz.
3. In Plantain, choose **Network (VBAN)** as the source of any input strip to hear the PC.
4. Stuck? Run `python3 doctor/doctor.py --pc <PC IP>` and follow its findings. See [docs/TROUBLESHOOTING.md](docs/TROUBLESHOOTING.md).

## How it works

| Part | File | |
|---|---|---|
| Virtual driver | `driver/PlantainDriver.c` | A Core Audio HAL plug-in with 4 stereo loopback devices. |
| Mixing engine | `app/Engine/PlantainEngine.c` | Lock-free realtime DSP in C. |
| Network audio | `app/Engine/PlantainVBAN.c` | VBAN sender and receiver. |
| App | `app/Sources/*.swift` | SwiftUI interface. It joins your devices into one private aggregate device, so their clocks stay in sync. |
| Doctor | `doctor/` | Mac + Windows diagnostics. |

## Security

Networking is off until you turn it on. It only talks to the one IP you set, and only to local-network addresses. Incoming audio is cleaned and rate-limited, and the app is built with Apple's hardened runtime. Never expose VBAN to the internet. Full details: [SECURITY.md](SECURITY.md).

## Credits

- **Arkeidian** created Plantain: the idea, the design and direction, and testing on a real Mac + Voicemeeter setup.
- **Vincent Burel / [VB-Audio Software](https://vb-audio.com)** created **Voicemeeter** and **Voicemeeter Banana**, the mixers that inspired this project, and the **VBAN** protocol Plantain uses to talk to them. If you're on Windows, use the real thing and support their work (it's donationware).
- Built with help from Claude (Anthropic).

*Plantain is an independent project. It isn't affiliated with or endorsed by VB-Audio Software. "Voicemeeter" and "VBAN" are names belonging to VB-Audio and are used here only to describe compatibility.*

## Ideas and requests

Got an idea or found a bug? Open an issue with the **Suggestion** or **Bug report** form. Every suggestion gets read, and the good ones go into future updates.

## License

MIT © 2026 Arkeidian. See [LICENSE](LICENSE).
