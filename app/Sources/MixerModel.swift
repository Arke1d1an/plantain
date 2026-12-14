import AVFoundation
import Combine
import CoreAudio
import Foundation

let busNames = ["A1", "A2", "A3", "B1", "B2"]

struct StripSettings: Codable, Equatable {
    var label: String
    var deviceUID: String?
    var startChannel = 0
    var stereo = true
    var gainDb: Float = 0
    var mute = false
    var solo = false
    var mono = false
    var pan: Float = 0
    var eqLow: Float = 0
    var eqMid: Float = 0
    var eqHigh: Float = 0
    var gate: Float = 0
    var comp: Float = 0
    var routes: UInt32 = 0b00001   // A1
}

struct BusSettings: Codable, Equatable {
    var deviceUID: String?
    var gainDb: Float = 0
    var mute = false
    var mono = false
}

/// A pseudo-device: the incoming VBAN network stream.
enum NetworkSource {
    static let uid = "vban:rx"
    static let name = "Network (VBAN)"
}

struct NetworkSettings: Codable, Equatable {
    var remoteIP = ""               // the Voicemeeter PC's IP address, set in the VBAN bar
    var port = 6980                 // VBAN default port
    var sendEnabled = false
    var sendStreamName = "Mac"
    var sendBus = 4                 // B2
    var receiveEnabled = false
    var receiveStreamName = ""      // empty = accept any stream from the remote IP
}

extension NetworkSettings {
    /// Saved settings are re-checked on load so a tampered preferences file can't push odd values.
    var sanitized: NetworkSettings {
        var n = self
        func clean(_ s: String) -> String { String(s.unicodeScalars.filter { $0.isASCII && $0.value >= 32 }.prefix(16).map(Character.init)) }
        n.remoteIP = String(n.remoteIP.filter { $0.isNumber || $0 == "." }.prefix(15))
        n.port = (1024...65535).contains(n.port) ? n.port : 6980
        n.sendBus = (0..<Int(PE_BUSES)).contains(n.sendBus) ? n.sendBus : 4
        n.sendStreamName = clean(n.sendStreamName)
        n.receiveStreamName = clean(n.receiveStreamName)
        return n
    }
}

struct MixerSettings: Codable, Equatable {
    var strips: [StripSettings]
    var buses: [BusSettings]
    var sampleRate: Double = 48000
    var bufferFrames: UInt32 = 256
    var network: NetworkSettings? = nil

    var net: NetworkSettings {
        get { network ?? NetworkSettings() }
        set { network = newValue }
    }

    static var defaults: MixerSettings {
        let defIn = CA.allDevices().first { $0.id == CA.defaultDevice(input: true) && !$0.isPlantain }
        let all = CA.allDevices()
        // If the Mac's output is already routed into Plantain, fall back to the first real output device.
        let defOut = all.first { $0.id == CA.defaultDevice(output: true) && !$0.isPlantain }
            ?? all.first { $0.outputChannels > 0 && !$0.isPlantain }
        var strips = [
            StripSettings(label: "Mic", deviceUID: defIn?.uid, stereo: (defIn?.inputChannels ?? 1) >= 2, routes: 0b01000),
            StripSettings(label: "Input 2", routes: 0b00001),
            StripSettings(label: "Input 3", routes: 0b00001),
            StripSettings(label: "Virtual In", deviceUID: PlantainUID.virtualIn, routes: 0b00001),
            StripSettings(label: "Virtual AUX", deviceUID: PlantainUID.virtualAux, routes: 0b00001),
        ]
        if defIn?.inputChannels == 1 { strips[0].stereo = false }
        strips[0].routes |= 0b10000   // mic and Mac audio also go to B2, which is streamed to the PC
        strips[3].routes |= 0b10000
        return MixerSettings(
            strips: strips,
            buses: [
                BusSettings(deviceUID: defOut?.uid), BusSettings(), BusSettings(),
                BusSettings(deviceUID: PlantainUID.busB1), BusSettings(deviceUID: PlantainUID.busB2),
            ])
    }
}

extension CA {
    static func defaultDevice(output: Bool) -> AudioObjectID { defaultDevice(input: !output) }
}

/// Peak meters, published separately so 30 fps updates only redraw meters.
final class MeterStore: ObservableObject {
    @Published var strips = Array(repeating: [Float](repeating: 0, count: 2), count: Int(PE_STRIPS))
    @Published var buses = Array(repeating: [Float](repeating: 0, count: 2), count: Int(PE_BUSES))
    private var timer: Timer?

    func start() {
        timer = Timer.scheduledTimer(withTimeInterval: 1.0 / 30.0, repeats: true) { [weak self] _ in self?.tick() }
    }

    private func decay(_ old: Float, _ new: Float) -> Float { max(new, old * 0.85) }

    private func tick() {
        var s = strips, b = buses
        for i in 0..<Int(PE_STRIPS) { for c in 0..<2 { s[i][c] = decay(s[i][c], pe_take_strip_peak(Int32(i), Int32(c))) } }
        for i in 0..<Int(PE_BUSES) { for c in 0..<2 { b[i][c] = decay(b[i][c], pe_take_bus_peak(Int32(i), Int32(c))) } }
        strips = s
        buses = b
    }
}

@MainActor
final class MixerModel: ObservableObject {
    @Published var settings: MixerSettings { didSet { settingsChanged(from: oldValue) } }
    @Published private(set) var devices: [AudioDevice] = []
    @Published private(set) var status = "Starting…"
    @Published private(set) var running = false
    @Published private(set) var micDenied = false
    @Published private(set) var netStatus = ""

    let meters = MeterStore()
    private let engine = AggregateEngine()
    private var watcher: DeviceListWatcher?
    private var saveWork: DispatchWorkItem?
    private var netTimer: Timer?
    private var lastStats = PEVbanStats()
    private static let storeKey = "PlantainMixerSettings.v1"

    var driverInstalled: Bool { devices.contains { $0.isPlantain } }
    var inputDevices: [AudioDevice] { devices.filter { $0.inputChannels > 0 } }
    var outputDevices: [AudioDevice] { devices.filter { $0.outputChannels > 0 } }

    init() {
        if let data = UserDefaults.standard.data(forKey: Self.storeKey),
           let saved = try? JSONDecoder().decode(MixerSettings.self, from: data),
           saved.strips.count == Int(PE_STRIPS), saved.buses.count == Int(PE_BUSES) {
            var migrated = saved
            if migrated.network == nil {
                // First run with networking: send mic + Mac audio to the streaming PC on B2.
                migrated.network = NetworkSettings()
                migrated.strips[0].routes |= 0b10000
                migrated.strips[3].routes |= 0b10000
            }
            migrated.network = migrated.net.sanitized
            settings = migrated
        } else {
            settings = .defaults
        }
        devices = CA.allDevices()
        pushAllParams()
        meters.start()
        restartNetwork()
        netTimer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.refreshNetStatus() }
        }
        watcher = DeviceListWatcher { [weak self] in
            MainActor.assumeIsolated { self?.devicesChanged() }
        }
        scheduleSave()
        restart()
        AVCaptureDevice.requestAccess(for: .audio) { granted in
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    self.micDenied = !granted
                    if granted { self.restart() }
                }
            }
        }
    }

    // MARK: Engine

    var plan: EnginePlan {
        EnginePlan(
            strips: settings.strips.map { s in
                s.deviceUID.map { EnginePlan.Input(uid: $0, startChannel: s.startChannel, stereo: s.stereo) }
            },
            buses: settings.buses.map(\.deviceUID),
            sampleRate: settings.sampleRate,
            bufferFrames: settings.bufferFrames)
    }

    private let engineQueue = DispatchQueue(label: "audio.plantain.engine")
    private var startGeneration = 0

    /// Engine start can block for a long time (macOS may hold it until microphone access is answered),
    /// so it runs off the main thread and reports back.
    func restart() {
        startGeneration += 1
        let gen = startGeneration
        let plan = self.plan
        let present = devices
        status = micDenied ? "Microphone access is off" : "Starting… (if macOS asks for microphone access, click Allow)"
        engineQueue.async { [engine] in
            let result: Result<Void, Error> = Result { try engine.start(plan) }
            let rate = engine.actualSampleRate, frames = engine.actualBufferFrames
            DispatchQueue.main.async {
                MainActor.assumeIsolated {
                    guard gen == self.startGeneration else { return }
                    switch result {
                    case .success:
                        self.running = true
                        let missing = plan.orderedUIDs.filter { uid in !present.contains { $0.uid == uid } }
                        self.status = String(format: "Running · %.1f kHz · %d frames (%.1f ms)",
                                             rate / 1000, frames, Double(frames) / max(rate, 1) * 1000)
                            + (missing.isEmpty ? "" : " · \(missing.count) device(s) unavailable")
                    case .failure(let error):
                        self.running = false
                        self.status = error.localizedDescription
                    }
                }
            }
        }
    }

    func stop() {
        startGeneration += 1
        engineQueue.async { [engine] in engine.stop() }
        running = false
        status = "Stopped"
    }

    private func devicesChanged() {
        let fresh = CA.allDevices()
        guard fresh != devices else { return }
        devices = fresh
        // Rebuild only if the set of usable devices for our plan changed.
        let wanted = plan.orderedUIDs.filter { uid in fresh.contains { $0.uid == uid } }
        if wanted != engine.runningUIDs { restart() }
    }

    // MARK: Parameters

    private func settingsChanged(from old: MixerSettings) {
        if settings == old { return }
        pushAllParams()
        let routingChanged = zip(old.strips, settings.strips).contains {
            $0.deviceUID != $1.deviceUID || $0.startChannel != $1.startChannel || $0.stereo != $1.stereo
        } || old.buses.map(\.deviceUID) != settings.buses.map(\.deviceUID)
            || old.sampleRate != settings.sampleRate || old.bufferFrames != settings.bufferFrames
        if routingChanged { restart() }
        if old.net != settings.net { restartNetwork() }
        scheduleSave()
    }

    private func pushAllParams() {
        for (i, s) in settings.strips.enumerated() {
            let idx = Int32(i)
            let values: [(Int, Float)] = [
                (Int(PE_S_GAIN_DB), s.gainDb), (Int(PE_S_MUTE), s.mute ? 1 : 0), (Int(PE_S_SOLO), s.solo ? 1 : 0),
                (Int(PE_S_PAN), s.pan), (Int(PE_S_EQ_LOW), s.eqLow), (Int(PE_S_EQ_MID), s.eqMid),
                (Int(PE_S_EQ_HIGH), s.eqHigh), (Int(PE_S_GATE), s.gate), (Int(PE_S_COMP), s.comp),
                (Int(PE_S_ROUTES), Float(s.routes)), (Int(PE_S_MONO), s.mono ? 1 : 0),
            ]
            for (p, v) in values { pe_set_strip(idx, Int32(p), v) }
        }
        for (i, b) in settings.buses.enumerated() {
            pe_set_bus(Int32(i), Int32(PE_B_GAIN_DB), b.gainDb)
            pe_set_bus(Int32(i), Int32(PE_B_MUTE), b.mute ? 1 : 0)
            pe_set_bus(Int32(i), Int32(PE_B_MONO), b.mono ? 1 : 0)
        }
    }

    private func scheduleSave() {
        saveWork?.cancel()
        let snapshot = settings
        let work = DispatchWorkItem {
            if let data = try? JSONEncoder().encode(snapshot) {
                UserDefaults.standard.set(data, forKey: Self.storeKey)
            }
        }
        saveWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5, execute: work)
    }

    // MARK: Network (VBAN)

    func restartNetwork() {
        let n = settings.net
        guard !n.remoteIP.isEmpty, n.sendEnabled || n.receiveEnabled else {
            pe_vban_stop()
            netStatus = n.remoteIP.isEmpty ? "Enter your Voicemeeter PC's IP to stream over the network" : "Off"
            return
        }
        let rc = pe_vban_start(n.remoteIP, Int32(n.port), n.sendStreamName, n.sendEnabled ? 1 : 0, Int32(n.sendBus),
                               n.receiveStreamName, n.receiveEnabled ? 1 : 0, 1)
        switch rc {
        case 0: netStatus = "Starting…"
        case -1: netStatus = "Invalid IP address"
        case -3: netStatus = "Port \(n.port) is in use by another app"
        case -4: netStatus = "For safety, VBAN only works with local-network addresses (like 192.168.x.x)"
        case -5: netStatus = "Port must be between 1024 and 65535"
        default: netStatus = "Network error \(rc)"
        }
        lastStats = PEVbanStats()
    }

    private func refreshNetStatus() {
        var st = PEVbanStats()
        pe_vban_stats(&st)
        guard st.running != 0 else { return }
        let n = settings.net
        var parts: [String] = []
        if n.sendEnabled {
            let rate = Double(st.sentPackets &- lastStats.sentPackets) * 2
            parts.append(rate > 0 ? "Sending \(busNames[n.sendBus]) → \(n.remoteIP) as \"\(n.sendStreamName)\"" : "Send idle (engine stopped?)")
        }
        if n.receiveEnabled {
            let rate = Double(st.receivedPackets &- lastStats.receivedPackets) * 2
            if rate > 0 {
                var warn = ""
                if Double(st.rxSampleRate) != settings.sampleRate { warn = " — rate mismatch, set both to the same rate" }
                parts.append("Receiving \(st.rxSampleRate / 1000) kHz \(st.rxChannels)ch\(warn)")
            } else {
                parts.append("Nothing received from \(n.remoteIP)")
            }
        }
        lastStats = st
        netStatus = parts.joined(separator: " · ")
    }

    func resetToDefaults() { settings = .defaults }

    func deviceName(_ uid: String?) -> String {
        guard let uid else { return "None" }
        if uid == NetworkSource.uid { return NetworkSource.name }
        return devices.first { $0.uid == uid }?.name ?? "Unavailable"
    }
}
