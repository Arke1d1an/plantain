import SwiftUI

enum Theme {
    static let bg = Color(red: 0.09, green: 0.10, blue: 0.11)
    static let panel = Color(red: 0.14, green: 0.15, blue: 0.17)
    static let panelHi = Color(red: 0.19, green: 0.20, blue: 0.23)
    static let line = Color.white.opacity(0.08)
    static let text = Color(white: 0.92)
    static let dim = Color(white: 0.55)
    static let accent = Color(red: 0.98, green: 0.80, blue: 0.25)     // ripe plantain
    static let busA = Color(red: 0.36, green: 0.72, blue: 0.98)
    static let busB = Color(red: 0.62, green: 0.86, blue: 0.42)
    static let mute = Color(red: 0.93, green: 0.33, blue: 0.30)
    static let solo = Color(red: 0.98, green: 0.62, blue: 0.20)
}

func dbString(_ db: Float) -> String {
    db <= -59.9 ? "-∞" : String(format: "%+.1f", db)
}

/// Vertical gain fader in dB. Drag to move, double-click to reset to 0 dB, Option-drag for fine control.
struct VerticalFader: View {
    @Binding var value: Float
    var range: ClosedRange<Float> = -60...12
    var tint: Color = Theme.accent
    @State private var dragStart: Float?

    var body: some View {
        GeometryReader { geo in
            let h = geo.size.height - 22
            let frac = CGFloat((value - range.lowerBound) / (range.upperBound - range.lowerBound))
            let zeroFrac = CGFloat((0 - range.lowerBound) / (range.upperBound - range.lowerBound))
            ZStack(alignment: .top) {
                RoundedRectangle(cornerRadius: 2).fill(Color.black.opacity(0.5))
                    .frame(width: 4).padding(.vertical, 11)
                Rectangle().fill(Theme.dim.opacity(0.6)).frame(width: 14, height: 1)
                    .offset(y: 11 + h * (1 - zeroFrac))
                RoundedRectangle(cornerRadius: 3)
                    .fill(LinearGradient(colors: [Color(white: 0.85), Color(white: 0.55)], startPoint: .top, endPoint: .bottom))
                    .overlay(Rectangle().fill(tint).frame(height: 2))
                    .frame(width: 30, height: 22)
                    .shadow(color: .black.opacity(0.5), radius: 2, y: 1)
                    .offset(y: h * (1 - frac))
            }
            .frame(maxWidth: .infinity)
            .contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 0)
                .onChanged { g in
                    if dragStart == nil { dragStart = value }
                    let fine: Float = NSEvent.modifierFlags.contains(.option) ? 0.2 : 1
                    let delta = Float(-g.translation.height / h) * (range.upperBound - range.lowerBound) * fine
                    value = min(max((dragStart ?? value) + delta, range.lowerBound), range.upperBound)
                }
                .onEnded { _ in dragStart = nil })
            .onTapGesture(count: 2) { value = 0 }
        }
    }
}

/// Rotary knob. Drag up/down to change, double-click to reset.
struct Knob: View {
    let label: String
    @Binding var value: Float
    var range: ClosedRange<Float>
    var defaultValue: Float = 0
    var format: (Float) -> String = { String(format: "%+.0f", $0) }
    var tint: Color = Theme.accent
    @State private var dragStart: Float?

    var body: some View {
        let frac = Double((value - range.lowerBound) / (range.upperBound - range.lowerBound))
        let startFrac = Double((min(max(defaultValue, range.lowerBound), range.upperBound) - range.lowerBound) / (range.upperBound - range.lowerBound))
        VStack(spacing: 2) {
            ZStack {
                Circle().trim(from: 0.125, to: 0.875).stroke(Color.black.opacity(0.5), lineWidth: 3)
                    .rotationEffect(.degrees(90))
                Circle().trim(from: 0.125 + 0.75 * min(frac, startFrac), to: 0.125 + 0.75 * max(frac, startFrac))
                    .stroke(tint, style: StrokeStyle(lineWidth: 3, lineCap: .round))
                    .rotationEffect(.degrees(90))
                Circle().fill(Theme.panelHi).padding(5)
                Rectangle().fill(Theme.text).frame(width: 2, height: 7).offset(y: -6)
                    .rotationEffect(.degrees(-135 + 270 * frac))
            }
            .frame(width: 30, height: 30)
            .contentShape(Rectangle())
            .gesture(DragGesture(minimumDistance: 0)
                .onChanged { g in
                    if dragStart == nil { dragStart = value }
                    let delta = Float(-g.translation.height / 120) * (range.upperBound - range.lowerBound)
                    value = min(max((dragStart ?? value) + delta, range.lowerBound), range.upperBound)
                }
                .onEnded { _ in dragStart = nil })
            .onTapGesture(count: 2) { value = defaultValue }
            Text(label).font(.system(size: 8, weight: .semibold)).foregroundStyle(Theme.dim)
            Text(format(value)).font(.system(size: 9, design: .monospaced)).foregroundStyle(Theme.text)
        }
        .help("\(label): drag up/down, double-click to reset")
    }
}

/// Stereo peak meter, -60 dB to +6 dB.
struct Meter: View {
    let levels: [Float]

    var body: some View {
        HStack(spacing: 2) {
            ForEach(0..<levels.count, id: \.self) { i in bar(levels[i]) }
        }
    }

    private func frac(_ linear: Float) -> CGFloat {
        let db = 20 * log10(max(linear, 1e-6))
        return CGFloat(min(max((db + 60) / 66, 0), 1))
    }

    private func bar(_ level: Float) -> some View {
        GeometryReader { geo in
            ZStack(alignment: .bottom) {
                Rectangle().fill(Color.black.opacity(0.55))
                Rectangle()
                    .fill(LinearGradient(stops: [
                        .init(color: Color(red: 0.30, green: 0.85, blue: 0.45), location: 0),
                        .init(color: Color(red: 0.30, green: 0.85, blue: 0.45), location: 0.72),
                        .init(color: Theme.accent, location: 0.86),
                        .init(color: Theme.mute, location: 1),
                    ], startPoint: .bottom, endPoint: .top))
                    .mask(alignment: .bottom) {
                        Rectangle().frame(height: geo.size.height * frac(level))
                    }
            }
        }
        .frame(width: 5)
        .clipShape(RoundedRectangle(cornerRadius: 1))
    }
}

/// Small latching button used for mute/solo/routing.
struct Chip: View {
    let title: String
    let on: Bool
    var color: Color = Theme.accent
    var width: CGFloat? = nil
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            Text(title)
                .font(.system(size: 10, weight: .bold))
                .frame(width: width, height: 20)
                .frame(maxWidth: width == nil ? .infinity : nil)
                .foregroundStyle(on ? Color.black : Theme.dim)
                .background(RoundedRectangle(cornerRadius: 4).fill(on ? color : Theme.panelHi))
                .overlay(RoundedRectangle(cornerRadius: 4).stroke(Theme.line))
        }
        .buttonStyle(.plain)
    }
}
