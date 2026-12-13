#!/usr/bin/env python3
"""
Plantain audio doctor (Mac side). Read-only.

1. Checks this Mac: Plantain running, its VBAN port, traffic in/out, firewall, the PC answering.
2. Serves vban-doctor.ps1 over HTTP so the Windows PC can run it with one line.
3. Waits for the PC's report (UDP 6990), then prints both ends' findings together and saves them.

Usage:  python3 doctor/doctor.py --pc <Voicemeeter PC IP> [--port 6980] [--wait 600]
"""
import argparse, datetime, hashlib, http.server, json, os, plistlib, re, socket, subprocess, sys, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
REPORT_PORT = 6990
HTTP_PORT = 8099


def sh(cmd, timeout=10):
    try:
        return subprocess.run(cmd, capture_output=True, text=True, timeout=timeout).stdout
    except Exception as e:
        return f"<{e}>"


def plantain_settings():
    raw = sh(["defaults", "export", "audio.plantain.mixer", "-"])
    try:
        d = plistlib.loads(raw.encode())
        return json.loads(d["PlantainMixerSettings.v1"])
    except Exception:
        return None


def local_ip_toward(host):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((host, 9))
        return s.getsockname()[0]
    finally:
        s.close()


def nettop_bytes(pid):
    out = sh(["nettop", "-P", "-L", "1", "-p", str(pid), "-J", "bytes_in,bytes_out", "-x"])
    line = [l for l in out.splitlines() if l.strip()][-1:] or [""]
    nums = re.findall(r",(\d*)", line[0])
    vals = [int(n) if n else 0 for n in nums[:2]]
    return (vals + [0, 0])[:2]


def mac_checks(pc, port):
    lines, findings = [], []
    say = lines.append
    say(f"=== PLANTAIN DOCTOR (Mac) {datetime.datetime.now().isoformat(timespec='seconds')} ===")
    my_ip = local_ip_toward(pc)
    say(f"This Mac: {my_ip}   PC: {pc}   VBAN port: {port}")

    st = plantain_settings()
    if st:
        net = st.get("network") or {}
        say(f"Plantain VBAN settings: {json.dumps(net)}")
        if net.get("remoteIP") != pc:
            findings.append(f"Plantain sends to {net.get('remoteIP')}, not the PC {pc}.")
        if net.get("port") != port:
            findings.append(f"Plantain uses port {net.get('port')}, expected {port}.")
        if not net.get("sendEnabled"):
            findings.append("Plantain VBAN Send is off.")
        if not net.get("receiveEnabled"):
            findings.append("Plantain VBAN Receive is off.")
        bus_names = ["A1", "A2", "A3", "B1", "B2"]
        send_bus = net.get("sendBus", 4)
        feeding = [s["label"] for s in st["strips"] if s.get("deviceUID") and (s.get("routes", 0) >> send_bus) & 1]
        say(f"Strips feeding the sent bus {bus_names[send_bus]}: {', '.join(feeding) or 'none'}")
        if not feeding:
            findings.append(f"Nothing is routed to {bus_names[send_bus]}, so the PC receives silence.")
        for s in st["strips"]:
            say(f"  strip '{s['label']}': source={s.get('deviceUID')} routes={[b for i, b in enumerate(bus_names) if (s.get('routes', 0) >> i) & 1]} mute={s.get('mute')}")
        srcs = {}
        for s in st["strips"]:
            if s.get("deviceUID"):
                srcs.setdefault(s["deviceUID"], []).append(s["label"])
        for uid, labels in srcs.items():
            if len(labels) > 1:
                findings.append(f"Strips {', '.join(labels)} all use the same source ({uid}); that audio is mixed in twice.")
        net_strips = [s["label"] for s in st["strips"] if s.get("deviceUID") == "vban:rx"]
        say(f"Strips playing the PC stream: {', '.join(net_strips) or 'none'}")
    else:
        findings.append("Could not read Plantain's settings.")

    pid = sh(["pgrep", "-x", "Plantain"]).strip().split("\n")[0]
    if not pid:
        findings.append("Plantain is not running.")
    else:
        bound = sh(["lsof", "-nP", f"-iUDP:{port}"])
        say("UDP port: " + (bound.strip().splitlines()[-1] if "Plantain" in bound else "not bound by Plantain"))
        if "Plantain" not in bound:
            findings.append(f"Plantain is not listening on UDP {port}.")
        a = nettop_bytes(pid); time.sleep(3); b = nettop_bytes(pid)
        rin, rout = (b[0] - a[0]) / 3, (b[1] - a[1]) / 3
        say(f"Traffic: in {rin/1000:.0f} KB/s, out {rout/1000:.0f} KB/s   (a 48 kHz stereo VBAN stream is ~200 KB/s)")
        if rout < 50_000:
            findings.append("Plantain is not sending a full stream (engine stopped, or Send off).")
        if rin < 50_000:
            findings.append(f"Little or nothing arrives from the PC on UDP {port}: its outgoing VBAN stream to {my_ip}:{port} is off or misaddressed.")

    fw = sh(["/usr/libexec/ApplicationFirewall/socketfilterfw", "--getglobalstate"]).strip()
    say(f"macOS firewall: {fw}")
    if "enabled" in fw.lower() and "disabled" not in fw.lower():
        blockall = sh(["/usr/libexec/ApplicationFirewall/socketfilterfw", "--getblockall"])
        if "enabled" in blockall.lower():
            findings.append("macOS firewall is set to block all incoming connections.")

    ping = sh(["ping", "-c", "2", "-t", "4", pc])
    ok = " 0.0% packet loss" in ping or " 0% packet loss" in ping
    say(f"Ping {pc}: {'ok' if ok else 'FAILED'}")
    if not ok:
        findings.append(f"The PC {pc} does not answer ping.")
    return my_ip, lines, findings


def serve_script(my_ip, port):
    with open(os.path.join(HERE, "vban-doctor.ps1"), encoding="utf-8") as f:
        script = f.read().replace("__MAC_IP__", my_ip).replace("__PORT__", str(port)).encode("utf-8")
    serve_script.sha256 = hashlib.sha256(script).hexdigest().upper()

    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path.startswith("/vban-doctor.ps1"):
                self.send_response(200)
                self.send_header("Content-Type", "text/plain; charset=utf-8")
                self.send_header("Content-Length", str(len(script)))
                self.end_headers()
                self.wfile.write(script)
                print(f"  -> PC {self.client_address[0]} downloaded the script")
            else:
                self.send_response(404); self.end_headers()
        def log_message(self, *a):
            pass

    srv = http.server.ThreadingHTTPServer(("0.0.0.0", HTTP_PORT), H)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return srv


def wait_for_report(wait, pc):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.bind(("0.0.0.0", REPORT_PORT))
    except OSError:
        print(f"UDP {REPORT_PORT} is busy; use --report-port (and -ReportPort on the PC).")
        return None, None
    s.settimeout(1.0)
    parts, total, deadline, last = {}, None, time.time() + wait, None
    while time.time() < deadline:
        try:
            data, addr = s.recvfrom(4096)
        except socket.timeout:
            if total and len(parts) == total:
                break
            continue
        if addr[0] != pc or not data.startswith(b"PLDIAG "):   # only accept the PC we asked

            continue
        hdr, _, body = data.partition(b"\n")
        _, rid, idx, tot = hdr.decode().split()
        if last is not None and rid != last:
            parts = {}
        last, total = rid, int(tot)
        parts[int(idx)] = body
        if len(parts) == total:
            time.sleep(0.3)
            break
    s.close()
    if not parts:
        return None, None
    missing = [i for i in range(total) if i not in parts]
    text = b"".join(parts.get(i, b"\n[...missing chunk...]\n") for i in range(total)).decode("utf-8", "replace")
    return text, missing


def main():
    global HTTP_PORT, REPORT_PORT
    st = plantain_settings() or {}
    net = st.get("network") or {}
    ap = argparse.ArgumentParser()
    ap.add_argument("--pc", default=net.get("remoteIP") or None, required=not net.get("remoteIP"), help="IP of the Voicemeeter PC")
    ap.add_argument("--port", type=int, default=net.get("port", 6980))
    ap.add_argument("--wait", type=int, default=600, help="seconds to wait for the PC report")
    ap.add_argument("--mac-only", action="store_true")
    ap.add_argument("--http-port", type=int, default=HTTP_PORT)
    ap.add_argument("--report-port", type=int, default=REPORT_PORT)
    args = ap.parse_args()
    HTTP_PORT, REPORT_PORT = args.http_port, args.report_port

    my_ip, mac_lines, mac_findings = mac_checks(args.pc, args.port)
    print("\n".join(mac_lines))

    pc_text = None
    if not args.mac_only:
        try:
            serve_script(my_ip, args.port)
        except OSError:
            sys.exit(f"Port {HTTP_PORT} is busy (another doctor still running?). Close it or use --http-port.")
        print("\n" + "=" * 78)
        print(f"On the streaming PC ({args.pc}), open PowerShell AS ADMINISTRATOR and run:\n")
        h = serve_script.sha256
        print(f"  $f=\"$env:TEMP\\vban-doctor.ps1\"; irm http://{my_ip}:{HTTP_PORT}/vban-doctor.ps1 -OutFile $f; "
              f"if ((Get-FileHash $f -Algorithm SHA256).Hash -ne '{h}') {{ Remove-Item $f; throw 'Script was altered in transit - not running it.' }}; "
              f"powershell -ExecutionPolicy Bypass -File $f\n")
        print("The command checks the script's SHA-256 fingerprint before running it, so a tampered copy is refused.")
        print("It only reads settings; it changes nothing on the PC.")
        print(f"Waiting up to {args.wait // 60} min for the PC's report...")
        print("=" * 78)
        pc_text, missing = wait_for_report(args.wait, args.pc)
        if pc_text is None:
            mac_findings.append(f"No report came back from the PC on UDP {REPORT_PORT} (script not run, or PC→Mac UDP is blocked).")
        else:
            print("\n" + pc_text)
            if missing:
                print(f"(note: {len(missing)} chunk(s) of the PC report were lost on the way)")

    print("\n=== MAC FINDINGS ===")
    print("\n".join(f"{i}. {f}" for i, f in enumerate(mac_findings, 1)) or "No problems found on the Mac.")

    os.makedirs(os.path.join(HERE, "reports"), exist_ok=True)
    out = os.path.join(HERE, "reports", datetime.datetime.now().strftime("report-%Y%m%d-%H%M%S.txt"))
    with open(out, "w") as f:
        f.write("\n".join(mac_lines) + "\n\n=== MAC FINDINGS ===\n" + "\n".join(mac_findings) + "\n\n" + (pc_text or "(no PC report)") + "\n")
    print(f"\nFull report saved: {out}")


if __name__ == "__main__":
    main()
