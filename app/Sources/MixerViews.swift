import SwiftUI

struct ContentView: View {
    @EnvironmentObject var model: MixerModel

    var body: some View {
        VStack(spacing: 0) {
            TopBar()
            if !model.driverInstalled {
                Banner(text: "Virtual devices not found. Install the Plantain driver (see README) to get Virtual In/AUX and Bus B1/B2.")
            }
            if model.micDenied {
                Banner(text: "Microphone access is off, so inputs are silent. Turn on Plantain in System Settings › Privacy & Security › Microphone.")
            }
            NetworkBar()
            HStack(alignment: .top, spacing: 8) {
                SectionBox(title: "HARDWARE INPUTS") {
                    ForEach(0..<3, id: \.self) { StripView(index: $0) }
                }
                SectionBox(title: "VIRTUAL INPUTS") {
                    ForEach(3..<5, id: \.self) { StripView(index: $0) }
                }
                SectionBox(title: "OUTPUT BUSES") {
                    ForEach(0..<5, id: \.self) { BusView(index: $0) }
                }
            }
            .padding(10)
        }
        .background(Theme.bg)
        .foregroundStyle(Theme.text)
    }
}

struct Banner: View {
    let text: String
    var body: some View {
        Text(text)
            .font(.system(size: 11, weight: .medium))
            .foregroundStyle(.black)
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, 12).padding(.vertical, 6)
            .background(Theme.accent)
    }
}

struct TopBar: View {
    @EnvironmentObject var model: MixerModel

    var body: some View {
        HStack(spacing: 14) {
            HStack(spacing: 6) {
                Image(systemName: "slider.vertical.3").foregroundStyle(Theme.accent)
                Text("PLANTAIN").font(.system(size: 14, weight: .heavy)).tracking(2)
                Text("virtual mixer").font(.system(size: 11)).foregroundStyle(Theme.dim)
            }
            Circle().fill(model.running ? Color.green : Theme.mute).frame(width: 8, height: 8)
            Text(model.status).font(.system(size: 11, design: .monospaced)).foregroundStyle(Theme.dim)
                .lineLimit(1)
            Spacer()
            Picker("Rate", selection: $model.settings.sampleRate) {
                Text("44.1 kHz").tag(44100.0)
                Text("48 kHz").tag(48000.0)
                Text("96 kHz").tag(96000.0)
            }
            .frame(width: 140)
            Picker("Buffer", selection: $model.settings.bufferFrames) {
                ForEach([UInt32(64), 128, 256, 512, 1024], id: \.self) { Text("\($0)").tag($0) }
            }
            .frame(width: 130)
            Button(model.running ? "Restart" : "Start") { model.restart() }
            if model.running { Button("Stop") { model.stop() } }
        }
        .font(.system(size: 11))
        .padding(.horizontal, 12).padding(.vertical, 8)
        .background(Theme.panel)
        .overlay(alignment: .bottom) { Rectangle().fill(Theme.line).frame(height: 1) }
    }
}

struct SectionBox<Content: View>: View {
    let title: String
    @ViewBuilder var content: Content
    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(title).font(.system(size: 9, weight: .bold)).tracking(1.5).foregroundStyle(Theme.dim)
                .padding(.leading, 4)
            HStack(alignment: .top, spacing: 6) { content }
        }
        .padding(6)
        .background(RoundedRectangle(cornerRadius: 8).fill(Theme.panel.opacity(0.5)))
    }
}

// MARK: - Input strip

struct StripView: View {
    @EnvironmentObject var model: MixerModel
    @EnvironmentObject var meters: MeterStore
    let index: Int

    private var s: Binding<StripSettings> { $model.settings.strips[index] }
    private var isVirtual: Bool { index >= 3 }

    var body: some View {
        VStack(spacing: 8) {
            TextField("", text: s.label)
                .textFieldStyle(.plain)
                .font(.system(size: 12, weight: .bold))
                .multilineTextAlignment(.center)
                .foregroundStyle(isVirtual ? Theme.busB : Theme.accent)

            devicePicker
            channelPicker

            HStack(spacing: 4) {
                Knob(label: "LOW", value: s.eqLow, range: -12...12)
                Knob(label: "MID", value: s.eqMid, range: -12...12)
                Knob(label: "HIGH", value: s.eqHigh, range: -12...12)
            }
            HStack(spacing: 4) {
                Knob(label: "GATE", value: s.gate, range: 0...1, format: { $0 == 0 ? "off" : String(format: "%.0f", $0 * 10) })
                Knob(label: "COMP", value: s.comp, range: 0...1, format: { $0 == 0 ? "off" : String(format: "%.0f", $0 * 10) })
                Knob(label: "PAN", value: s.pan, range: -1...1, format: { abs($0) < 0.01 ? "C" : ($0 < 0 ? "L" : "R") + String(format: "%.0f", abs($0) * 100) }, tint: Theme.dim)
            }

            routing

            HStack(alignment: .top, spacing: 6) {
                VerticalFader(value: s.gainDb, tint: isVirtual ? Theme.busB : Theme.accent)
                    .frame(width: 40)
                Meter(levels: meters.strips[index])
            }
            .frame(height: 190)

            Text(dbString(model.settings.strips[index].gainDb) + " dB")
                .font(.system(size: 10, design: .monospaced)).foregroundStyle(Theme.dim)

            HStack(spacing: 4) {
                Chip(title: "M", on: s.wrappedValue.mute, color: Theme.mute) { s.wrappedValue.mute.toggle() }
                Chip(title: "S", on: s.wrappedValue.solo, color: Theme.solo) { s.wrappedValue.solo.toggle() }
                Chip(title: "MONO", on: s.wrappedValue.mono, color: Theme.dim) { s.wrappedValue.mono.toggle() }
            }
        }
        .padding(8)
        .frame(width: 132)
        .background(RoundedRectangle(cornerRadius: 6).fill(Theme.panel))
        .overlay(RoundedRectangle(cornerRadius: 6).stroke(Theme.line))
    }

    private var devicePicker: some View {
        Menu {
            Button("None") { s.wrappedValue.deviceUID = nil }
            Button(NetworkSource.name) {
                s.wrappedValue.deviceUID = NetworkSource.uid
                s.wrappedValue.startChannel = 0
                s.wrappedValue.stereo = true
            }
            Divider()
            ForEach(model.inputDevices) { d in
                Button(d.name) {
                    s.wrappedValue.deviceUID = d.uid
                    s.wrappedValue.startChannel = 0
                    s.wrappedValue.stereo = d.inputChannels >= 2
                }
            }
        } label: {
            Text(model.deviceName(s.wrappedValue.deviceUID)).font(.system(size: 10)).lineLimit(1)
        }
        .menuStyle(.borderlessButton)
        .frame(maxWidth: .infinity)
        .padding(.horizontal, 6).frame(height: 22)
        .background(RoundedRectangle(cornerRadius: 4).fill(Theme.panelHi))
    }

    private var channelPicker: some View {
        let count = s.wrappedValue.deviceUID == NetworkSource.uid ? 2
            : (model.devices.first { $0.uid == s.wrappedValue.deviceUID }?.inputChannels ?? 0)
        var options: [(String, Int, Bool)] = []
        for c in stride(from: 0, to: count - 1, by: 2) { options.append(("Ch \(c + 1)–\(c + 2)", c, true)) }
        for c in 0..<count { options.append(("Ch \(c + 1) mono", c, false)) }
        let current = options.first { $0.1 == s.wrappedValue.startChannel && $0.2 == s.wrappedValue.stereo }?.0 ?? "—"
        return Menu {
            ForEach(options, id: \.0) { o in
                Button(o.0) { s.wrappedValue.startChannel = o.1; s.wrappedValue.stereo = o.2 }
            }
        } label: {
            Text(current).font(.system(size: 10)).foregroundStyle(Theme.dim)
        }
        .menuStyle(.borderlessButton)
        .disabled(options.isEmpty)
        .frame(maxWidth: .infinity)
    }

    private var routing: some View {
        VStack(spacing: 4) {
            HStack(spacing: 4) { ForEach(0..<3, id: \.self) { routeChip($0) } }
            HStack(spacing: 4) { ForEach(3..<5, id: \.self) { routeChip($0) } }
        }
    }

    private func routeChip(_ bus: Int) -> some View {
        let bit = UInt32(1) << UInt32(bus)
        return Chip(title: busNames[bus], on: s.wrappedValue.routes & bit != 0, color: bus < 3 ? Theme.busA : Theme.busB) {
            s.wrappedValue.routes ^= bit
        }
    }
}

// MARK: - Output bus

struct BusView: View {
    @EnvironmentObject var model: MixerModel
    @EnvironmentObject var meters: MeterStore
    let index: Int

    private var b: Binding<BusSettings> { $model.settings.buses[index] }
    private var color: Color { index < 3 ? Theme.busA : Theme.busB }

    var body: some View {
        VStack(spacing: 8) {
            Text(busNames[index]).font(.system(size: 13, weight: .heavy)).foregroundStyle(color)
            Menu {
                Button("None") { b.wrappedValue.deviceUID = nil }
                Divider()
                ForEach(model.outputDevices) { d in Button(d.name) { b.wrappedValue.deviceUID = d.uid } }
            } label: {
                Text(model.deviceName(b.wrappedValue.deviceUID)).font(.system(size: 10)).lineLimit(2)
            }
            .menuStyle(.borderlessButton)
            .frame(maxWidth: .infinity)
            .padding(.horizontal, 4).frame(height: 30)
            .background(RoundedRectangle(cornerRadius: 4).fill(Theme.panelHi))

            Text(index < 3 ? "hardware out" : "virtual out")
                .font(.system(size: 8, weight: .semibold)).foregroundStyle(Theme.dim)

            Spacer(minLength: 0)

            HStack(alignment: .top, spacing: 6) {
                VerticalFader(value: b.gainDb, tint: color).frame(width: 40)
                Meter(levels: meters.buses[index])
            }
            .frame(height: 300)

            Text(dbString(b.wrappedValue.gainDb) + " dB")
                .font(.system(size: 10, design: .monospaced)).foregroundStyle(Theme.dim)

            VStack(spacing: 4) {
                Chip(title: "MUTE", on: b.wrappedValue.mute, color: Theme.mute) { b.wrappedValue.mute.toggle() }
                Chip(title: "MONO", on: b.wrappedValue.mono, color: Theme.dim) { b.wrappedValue.mono.toggle() }
            }
        }
        .padding(8)
        .frame(width: 92)
        .frame(maxHeight: .infinity)
        .background(RoundedRectangle(cornerRadius: 6).fill(Theme.panel))
        .overlay(RoundedRectangle(cornerRadius: 6).stroke(Theme.line))
    }
}

// MARK: - Network (VBAN)

struct NetworkBar: View {
    @EnvironmentObject var model: MixerModel
    private var n: Binding<NetworkSettings> { $model.settings.net }

    var body: some View {
        HStack(spacing: 10) {
            Text("VBAN").font(.system(size: 11, weight: .heavy)).foregroundStyle(Theme.accent)
            Text("PC").foregroundStyle(Theme.dim)
            TextField("IP address", text: n.remoteIP)
                .textFieldStyle(.roundedBorder).frame(width: 120)
                .onSubmit { model.restartNetwork() }
            Divider().frame(height: 16)
            Toggle("Send", isOn: n.sendEnabled).toggleStyle(.checkbox)
            Picker("", selection: n.sendBus) {
                ForEach(0..<5, id: \.self) { Text(busNames[$0]).tag($0) }
            }.frame(width: 64)
            Text("as").foregroundStyle(Theme.dim)
            TextField("Stream", text: n.sendStreamName).textFieldStyle(.roundedBorder).frame(width: 80)
            Divider().frame(height: 16)
            Toggle("Receive", isOn: n.receiveEnabled).toggleStyle(.checkbox)
            TextField("any stream", text: n.receiveStreamName).textFieldStyle(.roundedBorder).frame(width: 90)
            Circle().fill(model.netStatus.hasPrefix("Sending") || model.netStatus.contains("Receiving") ? Color.green : Theme.dim)
                .frame(width: 7, height: 7)
            Text(model.netStatus).font(.system(size: 10, design: .monospaced)).foregroundStyle(Theme.dim).lineLimit(1)
            Spacer()
        }
        .font(.system(size: 11))
        .padding(.horizontal, 12).padding(.vertical, 6)
        .background(Theme.panel.opacity(0.7))
        .overlay(alignment: .bottom) { Rectangle().fill(Theme.line).frame(height: 1) }
    }
}
