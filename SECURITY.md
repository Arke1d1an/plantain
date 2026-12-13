# Security

## What Plantain exposes

| Part | Exposure | Protection |
|---|---|---|
| Virtual audio driver | Runs inside macOS's sandboxed audio server. It only moves audio between apps on this Mac. | No network access. Fixed-size buffers, with every frame count clamped. |
| VBAN networking | **Off by default.** When on, it uses one UDP port (default 6980) on your local network. | Sends only to the IP you type. Accepts audio **only from that same IP**. Packets are bounds-checked before parsing. Nothing is executed from the network. |
| Audio doctor (Mac) | While running, it serves one diagnostic script over HTTP on your LAN (port 8099) and accepts one report on UDP 6990. | The PC command checks the script's SHA-256 fingerprint before running it. Reports are accepted only from the PC you named. It stops when it's done. |
| Audio doctor (Windows) | Read-only. It changes nothing on the PC. | It prints firewall commands as advice and never runs them. |

## Good practice

- Use VBAN only on a network you trust (home or studio LAN). **Never port-forward VBAN to the internet.** UDP source addresses can be spoofed, so anyone on the same LAN could inject audio.
- Build from source yourself. The scripts sign with an ad-hoc signature that's valid only on your Mac.
- The driver install asks for your password because it copies into `/Library/Audio/Plug-Ins/HAL`. Read `install-driver.sh` first; it is a few lines long.

## Reporting a problem

Please open a GitHub issue titled **"Security:"** without exploit details, and ask for a private contact. Or use GitHub's **Report a vulnerability** button on the Security tab.
