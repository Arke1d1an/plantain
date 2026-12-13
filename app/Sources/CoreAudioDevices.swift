import CoreAudio
import Foundation

/// UIDs published by the Plantain virtual driver.
enum PlantainUID {
    static let virtualIn  = "PlantainVirtualIn_UID"
    static let virtualAux = "PlantainVirtualAUX_UID"
    static let busB1      = "PlantainBusB1_UID"
    static let busB2      = "PlantainBusB2_UID"
    static let all: Set<String> = [virtualIn, virtualAux, busB1, busB2]
    static let aggregatePrefix = "audio.plantain.engine"
}

struct AudioDevice: Identifiable, Hashable {
    let id: AudioObjectID
    let uid: String
    let name: String
    let inputChannels: Int
    let outputChannels: Int
    var isPlantain: Bool { PlantainUID.all.contains(uid) }
}

enum CA {
    static func address(_ selector: AudioObjectPropertySelector,
                        _ scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal) -> AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(mSelector: selector, mScope: scope, mElement: kAudioObjectPropertyElementMain)
    }

    static func string(_ obj: AudioObjectID, _ selector: AudioObjectPropertySelector) -> String? {
        var addr = address(selector)
        var value: Unmanaged<CFString>?
        var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
        let err = AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &value)
        guard err == noErr, let v = value else { return nil }
        return v.takeRetainedValue() as String
    }

    static func scalar<T: BitwiseCopyable>(_ obj: AudioObjectID, _ selector: AudioObjectPropertySelector,
                          _ scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal, default def: T) -> T {
        var addr = address(selector, scope)
        var value = def
        var size = UInt32(MemoryLayout<T>.size)
        let err = AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &value)
        return err == noErr ? value : def
    }

    @discardableResult
    static func set<T: BitwiseCopyable>(_ obj: AudioObjectID, _ selector: AudioObjectPropertySelector, _ value: T,
                       _ scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal) -> OSStatus {
        var addr = address(selector, scope)
        var v = value
        return AudioObjectSetPropertyData(obj, &addr, 0, nil, UInt32(MemoryLayout<T>.size), &v)
    }

    static func objectIDs(_ obj: AudioObjectID, _ selector: AudioObjectPropertySelector,
                          _ scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal) -> [AudioObjectID] {
        var addr = address(selector, scope)
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(obj, &addr, 0, nil, &size) == noErr, size > 0 else { return [] }
        var ids = [AudioObjectID](repeating: 0, count: Int(size) / MemoryLayout<AudioObjectID>.size)
        guard AudioObjectGetPropertyData(obj, &addr, 0, nil, &size, &ids) == noErr else { return [] }
        return Array(ids.prefix(Int(size) / MemoryLayout<AudioObjectID>.size))
    }

    /// Channel count of each stream (buffer) of a device in one direction, in IOProc order.
    static func streamChannels(_ device: AudioObjectID, input: Bool) -> [Int] {
        let scope = input ? kAudioObjectPropertyScopeInput : kAudioObjectPropertyScopeOutput
        var addr = address(kAudioDevicePropertyStreamConfiguration, scope)
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(device, &addr, 0, nil, &size) == noErr, size > 0 else { return [] }
        let raw = UnsafeMutableRawPointer.allocate(byteCount: Int(size), alignment: MemoryLayout<AudioBufferList>.alignment)
        defer { raw.deallocate() }
        guard AudioObjectGetPropertyData(device, &addr, 0, nil, &size, raw) == noErr else { return [] }
        let abl = UnsafeMutableAudioBufferListPointer(raw.assumingMemoryBound(to: AudioBufferList.self))
        return abl.map { Int($0.mNumberChannels) }
    }

    static func allDevices() -> [AudioDevice] {
        objectIDs(AudioObjectID(kAudioObjectSystemObject), kAudioHardwarePropertyDevices).compactMap { id in
            guard let uid = string(id, kAudioDevicePropertyDeviceUID) else { return nil }
            if uid.hasPrefix(PlantainUID.aggregatePrefix) { return nil }   // our own engine
            let name = string(id, kAudioObjectPropertyName) ?? uid
            return AudioDevice(id: id, uid: uid, name: name,
                               inputChannels: streamChannels(id, input: true).reduce(0, +),
                               outputChannels: streamChannels(id, input: false).reduce(0, +))
        }
    }

    static func device(uid: String) -> AudioObjectID? {
        allDevices().first { $0.uid == uid }?.id
    }

    static func defaultDevice(input: Bool) -> AudioObjectID {
        scalar(AudioObjectID(kAudioObjectSystemObject),
               input ? kAudioHardwarePropertyDefaultInputDevice : kAudioHardwarePropertyDefaultOutputDevice,
               default: AudioObjectID(0))
    }
}

/// Calls back on the main queue whenever devices are added or removed.
final class DeviceListWatcher {
    private var addr = CA.address(kAudioHardwarePropertyDevices)
    private let block: AudioObjectPropertyListenerBlock

    init(onChange: @escaping () -> Void) {
        block = { _, _ in onChange() }
        AudioObjectAddPropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &addr, DispatchQueue.main, block)
    }

    deinit {
        AudioObjectRemovePropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &addr, DispatchQueue.main, block)
    }
}
