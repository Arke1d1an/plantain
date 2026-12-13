# Troubleshooting Mac ↔ Voicemeeter audio (VBAN)

```
Mac apps → "Plantain Virtual In" ┐
Mic ─────────────────────────────┼─► Plantain bus (e.g. B2) ─VBAN "Mac"─► PC: Voicemeeter incoming stream → strip
PC: Voicemeeter bus ─VBAN─► Mac: Plantain input strip set to "Network (VBAN)" → A1
```

## Tools

| Tool | Where | What it does |
|---|---|---|
| `python3 doctor/doctor.py` | Mac | Checks Plantain (settings, port, KB/s in/out, firewall, ping). Hosts the PC script and waits for the PC's report, then prints both sides' findings. Saves to `doctor/reports/`. |
| `vban-doctor.ps1` | PC (run as Admin) | Read-only. Reads Voicemeeter's live settings and levels via VoicemeeterRemote64.dll, firewall rules, network profile and UDP port owners, and counts packets from the Mac with pktmon. Sends the report back to the Mac on UDP 6990. |

The doctor prints the exact PowerShell command to run on the PC, including a SHA-256 check of the script.

Healthy numbers: a 48 kHz stereo VBAN stream is about **190 packets/s ≈ 200 KB/s** each way.

## Patterns: symptom → likely cause → fix

| What you see | Likely cause | Fix |
|---|---|---|
| Mac "out" ≈ 200 KB/s, but the PC's pktmon count is 0 | Packets are lost between the machines: wrong IP in Plantain, a switch/VLAN, or Wi-Fi client isolation | Check Plantain's VBAN IP = PC IP. Ping both ways. Put both machines on the same wired LAN or VLAN. |
| PC pktmon sees packets, but Banana's incoming meter is flat | Windows Firewall drops them, the network profile is **Public**, or the stream row doesn't match | Set the network to Private, or add a rule allowing UDP 6980 from <Mac IP>. In the row, the name must equal the sender's stream name exactly (`Mac`), IP = sender IP, port = 6980, **On** ticked. |
| Mac "in" ≈ 0 KB/s | Banana's outgoing row is off, points to the wrong IP or port, or VBAN's master switch is off | Outgoing row: IP To <Mac IP>, port 6980, On. The VBAN switch at top left of that window must be ON. |
| Mac "in" ≈ 200 KB/s, but the PC strip meter is flat | The Banana bus being sent (A3) is silent: nothing is routed to A3, or A3 is muted | In Banana, turn on A3 on the strips that should go to the Mac. Unmute A3. |
| Plantain shows "rate mismatch" | Banana and Plantain run at different sample rates | Set both to 48 kHz: Voicemeeter Menu › System Settings, Plantain's top bar. |
| Crackles or dropouts over the network | Wi-Fi, or the buffer is too small | Use wired Ethernet. In Voicemeeter set the stream's Net Quality to Medium or Slow. In Plantain raise Buffer to 512. |
| Echo or doubled audio | The same source is in two strips (for example Mic strip = Virtual In), or a loop: the Mac sends PC audio back to the PC | Give each strip one unique source. Don't route the "PC (VBAN)" strip to the sent bus (B2). |
| Feedback squeal | Mic routed to the speaker bus | Send the mic to B buses only, not A1, unless using headphones. |
| Nothing works after a Mac rebuild or restart | Plantain is waiting for microphone permission (an ad-hoc signed app is asked again after each rebuild) | Click Allow on the macOS prompt. The status bar says "Starting…" until then. |
| Virtual devices missing on the Mac | The driver isn't installed, or coreaudiod didn't restart | Run `bash install-driver.sh` (asks for the Mac password). |
| Port in use / stream never starts | Another app (an old VBAN tool, or a second Plantain) holds the UDP port | Find the owner: Mac `lsof -nP -iUDP:6980`, PC `Get-NetUDPEndpoint -LocalPort 6980`. Close the other app. |

## Order of operations when "it doesn't work"

1. Run `doctor.py` on the Mac and the PC script on the PC.
2. Read **both** FINDINGS lists before touching anything. Usually one side shows the actual cause (for example, pktmon = 0 means look at the network or the Mac sender).
3. Follow the packets one hop at a time: sender KB/s → receiver's packet count → receiver's stream row → strip meter → bus meter → speakers.
4. Change one setting at a time, then rerun the doctor to confirm.
5. Ask before:
   - adding firewall rules
   - changing network profiles
   - touching Voicemeeter rows that are already in use

