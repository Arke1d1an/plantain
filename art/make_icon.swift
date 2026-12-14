// Draws the Plantain app icon (a plantain on a transparent background) and writes
// app/Plantain.iconset/*.png. build.sh turns that into Plantain.icns with iconutil.
// Run: swift art/make_icon.swift
import AppKit

let S: CGFloat = 1024

func rgb(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat, _ a: CGFloat = 1) -> CGColor {
    CGColor(srgbRed: r / 255, green: g / 255, blue: b / 255, alpha: a)
}

func drawIcon(_ ctx: CGContext) {
    ctx.setAllowsAntialiasing(true)
    ctx.interpolationQuality = .high
    // Centre the fruit and let it fill the canvas
    ctx.translateBy(x: 512, y: 512); ctx.scaleBy(x: 1.1, y: 1.1); ctx.translateBy(x: -486, y: -548)

    // Fruit outline: a thick crescent, stem at the top right, tip at the lower left.
    let body = CGMutablePath()
    body.move(to: CGPoint(x: 700, y: 772))                                   // stem end, inner side
    body.addCurve(to: CGPoint(x: 196, y: 318),
                  control1: CGPoint(x: 676, y: 520), control2: CGPoint(x: 470, y: 300))   // inner (top) curve
    body.addCurve(to: CGPoint(x: 176, y: 236),
                  control1: CGPoint(x: 150, y: 300), control2: CGPoint(x: 140, y: 252))   // tip
    body.addCurve(to: CGPoint(x: 800, y: 760),
                  control1: CGPoint(x: 560, y: 90), control2: CGPoint(x: 905, y: 360))   // outer (bottom) curve
    body.closeSubpath()

    // Soft shadow under the fruit
    ctx.saveGState()
    ctx.setShadow(offset: CGSize(width: 0, height: -18), blur: 36, color: rgb(0, 0, 0, 0.35))
    ctx.addPath(body); ctx.setFillColor(rgb(150, 190, 60)); ctx.fillPath()
    ctx.restoreGState()

    // Body gradient: ripe yellow near the tip side, plantain green toward the stem.
    ctx.saveGState()
    ctx.addPath(body); ctx.clip()
    let cs = CGColorSpace(name: CGColorSpace.sRGB)!
    let g = CGGradient(colorsSpace: cs, colors: [rgb(255, 214, 64), rgb(214, 214, 58), rgb(122, 176, 52)] as CFArray,
                       locations: [0, 0.55, 1])!
    ctx.drawLinearGradient(g, start: CGPoint(x: 220, y: 230), end: CGPoint(x: 790, y: 760), options: [])
    // Shading on the outer belly for roundness
    let shade = CGGradient(colorsSpace: cs, colors: [rgb(0, 0, 0, 0), rgb(70, 90, 10, 0.35)] as CFArray, locations: [0, 1])!
    ctx.drawRadialGradient(shade, startCenter: CGPoint(x: 470, y: 470), startRadius: 120,
                           endCenter: CGPoint(x: 470, y: 470), endRadius: 470, options: [])
    // Highlight band along the inner curve
    let hl = CGMutablePath()
    hl.move(to: CGPoint(x: 668, y: 700))
    hl.addCurve(to: CGPoint(x: 250, y: 300), control1: CGPoint(x: 640, y: 500), control2: CGPoint(x: 460, y: 300))
    ctx.addPath(hl)
    ctx.setStrokeColor(rgb(255, 255, 220, 0.55)); ctx.setLineWidth(30); ctx.setLineCap(.round); ctx.strokePath()
    // Ridge line (plantains are angular)
    let ridge = CGMutablePath()
    ridge.move(to: CGPoint(x: 752, y: 740))
    ridge.addCurve(to: CGPoint(x: 205, y: 262), control1: CGPoint(x: 760, y: 430), control2: CGPoint(x: 480, y: 210))
    ctx.addPath(ridge)
    ctx.setStrokeColor(rgb(90, 120, 20, 0.45)); ctx.setLineWidth(9); ctx.strokePath()
    // A few ripening speckles
    for (x, y, r) in [(560.0, 330.0, 13.0), (600, 380, 8), (420, 268, 10), (660, 470, 9), (470, 300, 6), (700, 560, 7)] {
        ctx.setFillColor(rgb(110, 70, 25, 0.55))
        ctx.fillEllipse(in: CGRect(x: x - r, y: y - r, width: r * 2, height: r * 1.6))
    }
    ctx.restoreGState()

    // Outline
    ctx.addPath(body)
    ctx.setStrokeColor(rgb(70, 95, 20)); ctx.setLineWidth(10); ctx.setLineJoin(.round); ctx.strokePath()

    // Dark tip
    ctx.setFillColor(rgb(70, 45, 20))
    ctx.fillEllipse(in: CGRect(x: 150, y: 228, width: 58, height: 50))

    // Stem
    let stem = CGMutablePath()
    stem.move(to: CGPoint(x: 704, y: 760))
    stem.addCurve(to: CGPoint(x: 730, y: 900), control1: CGPoint(x: 712, y: 820), control2: CGPoint(x: 712, y: 870))
    stem.addLine(to: CGPoint(x: 800, y: 892))
    stem.addCurve(to: CGPoint(x: 798, y: 752), control1: CGPoint(x: 790, y: 850), control2: CGPoint(x: 798, y: 800))
    stem.closeSubpath()
    ctx.addPath(stem)
    ctx.setFillColor(rgb(96, 128, 40)); ctx.fillPath()
    ctx.addPath(stem)
    ctx.setStrokeColor(rgb(60, 80, 18)); ctx.setLineWidth(10); ctx.strokePath()
    ctx.setFillColor(rgb(80, 60, 30))
    ctx.fill(CGRect(x: 728, y: 884, width: 74, height: 26))
}

func render(_ px: Int) -> Data {
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: px, pixelsHigh: px, bitsPerSample: 8,
                               samplesPerPixel: 4, hasAlpha: true, isPlanar: false,
                               colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    let ctx = NSGraphicsContext(bitmapImageRep: rep)!.cgContext
    ctx.clear(CGRect(x: 0, y: 0, width: px, height: px))
    ctx.scaleBy(x: CGFloat(px) / S, y: CGFloat(px) / S)
    drawIcon(ctx)
    return rep.representation(using: .png, properties: [:])!
}

let root = URL(fileURLWithPath: CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : "app/Plantain.iconset")
try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
for base in [16, 32, 128, 256, 512] {
    try render(base).write(to: root.appendingPathComponent("icon_\(base)x\(base).png"))
    try render(base * 2).write(to: root.appendingPathComponent("icon_\(base)x\(base)@2x.png"))
}
print("Wrote \(root.path)")
