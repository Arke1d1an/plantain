import CoreAudio
import Foundation

/// What the engine should connect, independent of UI state.
struct EnginePlan: Equatable {
    struct Input: Equatable { var uid: String; var startChannel: Int; var stereo: Bool }
    var strips: [Input?]        // PE_STRIPS entries
    var buses: [String?]        // PE_BUSES entries (output device UIDs)
    var sampleRate: Double
    var bufferFrames: UInt32

    /// Every device the plan needs, master clock first (A1, then other outputs, then inputs).
    var orderedUIDs: [String] {
        var seen = Set<String>(), out: [String] = []
        for uid in buses.compactMap({ $0 }) + strips.compactMap({ $0?.uid })
            where uid != NetworkSource.uid && seen.insert(uid).inserted {
            out.append(uid)
        }
        return out
    }
}

enum EngineError: LocalizedError {
    case nothingToRun, createFailed(OSStatus), subdevicesMissing, startFailed(OSStatus)
    var errorDescription: String? {
        switch self {
        case .nothingToRun: return "No devices selected."
        case .createFailed(let e): return "Could not create the mixing device (error \(e))."
        case .subdevicesMissing: return "Devices did not come online in time."
        case .startFailed(let e): return "Audio engine failed to start (error \(e))."
        }
    }
}

/// Builds a private aggregate device from every device the mixer uses (Core Audio keeps
/// their clocks in sync with drift compensation), then runs the C engine on it.
final class AggregateEngine: @unchecked Sendable {
    private(set) var aggregateID: AudioObjectID = 0
    private(set) var runningUIDs: [String] = []
    private(set) var actualSampleRate: Double = 0
    private(set) var actualBufferFrames: UInt32 = 0

    var isRunning: Bool { pe_is_running() != 0 }

    func start(_ plan: EnginePlan) throws {
        stop()
        let present = Set(CA.allDevices().map(\.uid))
        let uids = plan.orderedUIDs.filter { present.contains($0) }
        guard !uids.isEmpty else { throw EngineError.nothingToRun }

        // All members need the same nominal rate.
        for uid in uids {
            guard let id = CA.device(uid: uid) else { continue }
            let current: Float64 = CA.scalar(id, kAudioDevicePropertyNominalSampleRate, default: 0)
            if abs(current - plan.sampleRate) > 0.5 {
                CA.set(id, kAudioDevicePropertyNominalSampleRate, Float64(plan.sampleRate))
            }
        }

        let master = uids[0]
        let subs: [[String: Any]] = uids.map {
            [kAudioSubDeviceUIDKey: $0, kAudioSubDeviceDriftCompensationKey: $0 == master ? 0 : 1]
        }
        let desc: [String: Any] = [
            kAudioAggregateDeviceNameKey: "Plantain Engine",
            kAudioAggregateDeviceUIDKey: "\(PlantainUID.aggregatePrefix).\(UUID().uuidString)",
            kAudioAggregateDeviceIsPrivateKey: 1,
            kAudioAggregateDeviceIsStackedKey: 0,
            kAudioAggregateDeviceSubDeviceListKey: subs,
            kAudioAggregateDeviceMainSubDeviceKey: master,
        ]
        var agg: AudioObjectID = 0
        let err = AudioHardwareCreateAggregateDevice(desc as CFDictionary, &agg)
        guard err == noErr, agg != 0 else { throw EngineError.createFailed(err) }
        aggregateID = agg

        // Wait for the sub-devices to come up (usually immediate, occasionally ~100 ms).
        var active: [AudioObjectID] = []
        for _ in 0..<40 {
            active = CA.objectIDs(agg, kAudioAggregateDevicePropertyActiveSubDeviceList)
            if active.count == uids.count { break }
            usleep(50_000)
        }
        guard !active.isEmpty else { stop(); throw EngineError.subdevicesMissing }

        CA.set(agg, kAudioDevicePropertyBufferFrameSize, plan.bufferFrames)
        actualBufferFrames = CA.scalar(agg, kAudioDevicePropertyBufferFrameSize, default: plan.bufferFrames)
        actualSampleRate = CA.scalar(agg, kAudioDevicePropertyNominalSampleRate, default: plan.sampleRate)

        // Map each member's streams onto the aggregate's buffer list (members appear in order).
        struct Layout { var inBase: Int; var inStreams: [Int]; var outBase: Int; var outStreams: [Int] }
        var layouts: [String: Layout] = [:]
        var inBase = 0, outBase = 0
        for id in active {
            guard let uid = CA.string(id, kAudioDevicePropertyDeviceUID) else { continue }
            let ins = CA.streamChannels(id, input: true), outs = CA.streamChannels(id, input: false)
            layouts[uid] = Layout(inBase: inBase, inStreams: ins, outBase: outBase, outStreams: outs)
            inBase += ins.count
            outBase += outs.count
        }
        let aggIn = CA.streamChannels(agg, input: true).count, aggOut = CA.streamChannels(agg, input: false).count
        if aggIn != inBase || aggOut != outBase {
            NSLog("Plantain: stream layout mismatch (in \(aggIn) vs \(inBase), out \(aggOut) vs \(outBase))")
        }

        func ref(_ uid: String, channel: Int, input: Bool) -> (Int32, Int32)? {
            guard let l = layouts[uid] else { return nil }
            var c = channel
            let streams = input ? l.inStreams : l.outStreams
            for (i, n) in streams.enumerated() {
                if c < n { return (Int32((input ? l.inBase : l.outBase) + i), Int32(c)) }
                c -= n
            }
            return nil
        }

        var routing = PERouting()
        pe_routing_clear(&routing, actualSampleRate)
        for (s, input) in plan.strips.enumerated() {
            guard let input else { continue }
            if input.uid == NetworkSource.uid {
                pe_routing_set_strip(&routing, Int32(s), 0, PE_REF_VBAN, 0)
                pe_routing_set_strip(&routing, Int32(s), 1, PE_REF_VBAN, input.stereo ? 1 : 0)
                continue
            }
            let left = ref(input.uid, channel: input.startChannel, input: true)
            let right = input.stereo ? ref(input.uid, channel: input.startChannel + 1, input: true) : left
            if let left { pe_routing_set_strip(&routing, Int32(s), 0, left.0, left.1) }
            if let r = right ?? left { pe_routing_set_strip(&routing, Int32(s), 1, r.0, r.1) }
        }
        for (b, uid) in plan.buses.enumerated() {
            guard let uid, let left = ref(uid, channel: 0, input: false) else { continue }
            let right = ref(uid, channel: 1, input: false) ?? left
            pe_routing_set_bus(&routing, Int32(b), 0, left.0, left.1)
            pe_routing_set_bus(&routing, Int32(b), 1, right.0, right.1)
        }

        let status = pe_start(agg, &routing)
        guard status == noErr else { stop(); throw EngineError.startFailed(status) }
        runningUIDs = uids
    }

    func stop() {
        pe_stop()
        if aggregateID != 0 {
            AudioHardwareDestroyAggregateDevice(aggregateID)
            aggregateID = 0
        }
        runningUIDs = []
    }
}
