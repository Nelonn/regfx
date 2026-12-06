// CoreText reference for a font's own spacing settings (optical size axis, `trak` table):
// what macOS does with the font file, to compare with regfx.
//
//   swift tests/reference/coretext_text_ref.swift <font file> <out dir>
//
// Prints the width of a sample at several sizes for
//   auto      the font as CoreText makes it from the file (its own optical sizing and tracking)
//   opsz=size the `opsz` axis set to the text size, clamped to the axis
//   opsz=def  the `opsz` axis left at its default
//   CGFont    the font made through CGFont (CTFontCreateWithGraphicsFont), which is how Skia
//             makes its CTFonts
// - the same sample and sizes as `regfx_text_test --font <font file>` - and writes
// <out dir>/coretext_text_optical.png, laid out like `regfx_effects_gm --scene text_optical`
// (rows 1 and 2 of each size are the comparable ones: auto, and the default optical size).
//
// Grayscale anti-aliasing, subpixel positioning, 1x scale, sRGB.

import CoreGraphics
import CoreText
import Foundation
import ImageIO

let arguments = CommandLine.arguments
guard arguments.count >= 3 else {
  print("usage: swift coretext_text_ref.swift <font file> <out dir>")
  exit(2)
}
let fontURL = URL(fileURLWithPath: arguments[1])
let outDir = URL(fileURLWithPath: arguments[2], isDirectory: true)
try? FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)

guard let descriptors = CTFontManagerCreateFontDescriptorsFromURL(fontURL as CFURL) as? [CTFontDescriptor],
  let firstDescriptor = descriptors.first
else {
  print("cannot read font descriptors from \(fontURL.path)")
  exit(1)
}
// A variable font lists one descriptor per named instance, in the font's own order (SF Pro
// starts with Compressed Ultralight). The comparison is about the default instance: Regular.
let baseDescriptor =
  descriptors.first { (CTFontDescriptorCopyAttribute($0, kCTFontStyleNameAttribute) as? String) == "Regular" }
  ?? firstDescriptor
guard let provider = CGDataProvider(url: fontURL as CFURL), let cgFont = CGFont(provider) else {
  print("cannot make a CGFont from \(fontURL.path)")
  exit(1)
}

let opszTag: UInt32 = 0x6F70_737A  // 'opsz'

struct Axis {
  var tag: UInt32
  var min: Double
  var max: Double
  var def: Double
}

func tagName(_ tag: UInt32) -> String {
  let bytes = [UInt8(tag >> 24), UInt8((tag >> 16) & 0xFF), UInt8((tag >> 8) & 0xFF), UInt8(tag & 0xFF)]
  return String(bytes: bytes, encoding: .ascii) ?? "????"
}

func axes(of font: CTFont) -> [Axis] {
  guard let list = CTFontCopyVariationAxes(font) as? [[String: Any]] else { return [] }
  return list.compactMap { entry in
    guard let tag = entry[kCTFontVariationAxisIdentifierKey as String] as? NSNumber,
      let min = entry[kCTFontVariationAxisMinimumValueKey as String] as? NSNumber,
      let max = entry[kCTFontVariationAxisMaximumValueKey as String] as? NSNumber,
      let def = entry[kCTFontVariationAxisDefaultValueKey as String] as? NSNumber
    else { return nil }
    return Axis(tag: tag.uint32Value, min: min.doubleValue, max: max.doubleValue, def: def.doubleValue)
  }
}

/// The value CoreText reports for an axis of this font instance, if it reports one.
func variation(of font: CTFont, tag: UInt32) -> Double? {
  guard let dict = CTFontCopyVariation(font) as NSDictionary? else { return nil }
  return (dict[NSNumber(value: tag)] as? NSNumber)?.doubleValue
}

func autoFont(_ size: CGFloat) -> CTFont {
  return CTFontCreateWithFontDescriptor(baseDescriptor, size, nil)
}

func font(_ size: CGFloat, opsz: Double) -> CTFont {
  let descriptor = CTFontDescriptorCreateCopyWithVariation(baseDescriptor, NSNumber(value: opszTag), CGFloat(opsz))
  return CTFontCreateWithFontDescriptor(descriptor, size, nil)
}

func graphicsFont(_ size: CGFloat) -> CTFont {
  return CTFontCreateWithGraphicsFont(cgFont, size, nil, nil)
}

func makeLine(_ text: String, _ font: CTFont, _ color: CGColor) -> CTLine {
  let attributes: [CFString: Any] = [kCTFontAttributeName: font, kCTForegroundColorAttributeName: color]
  let string = CFAttributedStringCreate(nil, text as CFString, attributes as CFDictionary)!
  return CTLineCreateWithAttributedString(string)
}

func width(_ text: String, _ font: CTFont) -> Double {
  let black = CGColor(red: 0, green: 0, blue: 0, alpha: 1)
  return CTLineGetTypographicBounds(makeLine(text, font, black), nil, nil, nil)
}

func pad(_ value: Double, _ columns: Int) -> String {
  let text = String(format: "%.2f", value)
  return String(repeating: " ", count: max(0, columns - text.count)) + text
}

// ---------------------------------------------------------------------------------------------
// Report
// ---------------------------------------------------------------------------------------------

let probe = autoFont(17)
let fontAxes = axes(of: probe)
let opsz = fontAxes.first { $0.tag == opszTag }

print("\(CTFontCopyFamilyName(probe) as String) / \(CTFontCopyName(probe, kCTFontStyleNameKey) as String? ?? "?"), "
  + "\(CTFontGetUnitsPerEm(probe)) units per em, \(descriptors.count) descriptor(s) in the file")
for axis in fontAxes {
  print(String(format: "  axis %@: %.1f .. %.1f, default %.1f", tagName(axis.tag), axis.min, axis.max, axis.def))
}
let hasTrak = CTFontCopyTable(probe, CTFontTableTag(kCTFontTableTrak), []) != nil
print("  trak table: \(hasTrak ? "yes" : "no")")

let reportSample = "Hamburgevons minimum"
print("  width of \"\(reportSample)\":")
print("  size        auto   opsz=size    opsz=def      CGFont   opsz CoreText reports for auto")
for size in [9.0, 11.0, 13.0, 17.0, 20.0, 28.0, 40.0, 72.0] {
  let auto = autoFont(CGFloat(size))
  var columns = "  " + pad(size, 4).replacingOccurrences(of: ".00", with: "   ") + pad(width(reportSample, auto), 12)
  if let opsz = opsz {
    let sized = Swift.min(Swift.max(size, opsz.min), opsz.max)
    columns += pad(width(reportSample, font(CGFloat(size), opsz: sized)), 12)
    columns += pad(width(reportSample, font(CGFloat(size), opsz: opsz.def)), 12)
  } else {
    columns += "           -           -"
  }
  columns += pad(width(reportSample, graphicsFont(CGFloat(size))), 12)
  if let reported = variation(of: auto, tag: opszTag) {
    columns += String(format: "   %.2f", reported)
  } else {
    columns += "   (none)"
  }
  print(columns)
}

// ---------------------------------------------------------------------------------------------
// Picture: the layout of regfx_effects_gm's text_optical scene
// ---------------------------------------------------------------------------------------------

let imageWidth = 900
let imageHeight = 600
let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!
guard
  let context = CGContext(
    data: nil, width: imageWidth, height: imageHeight, bitsPerComponent: 8, bytesPerRow: 0, space: colorSpace,
    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
else {
  print("cannot create the bitmap")
  exit(1)
}
context.setFillColor(CGColor(red: 1, green: 1, blue: 1, alpha: 1))
context.fill(CGRect(x: 0, y: 0, width: imageWidth, height: imageHeight))
context.setAllowsAntialiasing(true)
context.setShouldAntialias(true)
context.setAllowsFontSmoothing(false)
context.setShouldSmoothFonts(false)  // grayscale, no LCD / stem darkening
context.setAllowsFontSubpixelPositioning(true)
context.setShouldSubpixelPositionFonts(true)
context.setAllowsFontSubpixelQuantization(false)
context.setShouldSubpixelQuantizeFonts(false)

let ink = CGColor(red: 0, green: 0, blue: 0, alpha: 1)
let note = CGColor(red: 150.0 / 255.0, green: 30.0 / 255.0, blue: 30.0 / 255.0, alpha: 1)
let labelFont = CTFontCreateWithName("Menlo" as CFString, 10, nil)
let sceneSample = "Hamburgevons minimum illumination 0123"

func draw(_ line: CTLine, x: CGFloat, baselineFromTop y: CGFloat) {
  context.textPosition = CGPoint(x: x, y: CGFloat(imageHeight) - y)
  CTLineDraw(line, context)
}

var y: CGFloat = 24
for size in [11.0, 13.0, 15.0, 17.0, 20.0] {
  var rows: [(String, CTFont)] = [("CoreText auto", autoFont(CGFloat(size)))]
  if let opsz = opsz {
    rows.append(("opsz default", font(CGFloat(size), opsz: opsz.def)))
    rows.append(("opsz = size", font(CGFloat(size), opsz: Swift.min(Swift.max(size, opsz.min), opsz.max))))
  }
  rows.append(("via CGFont", graphicsFont(CGFloat(size))))
  for (label, rowFont) in rows {
    let line = makeLine(sceneSample, rowFont, ink)
    draw(line, x: 12, baselineFromTop: y)
    let lineWidth = CTLineGetTypographicBounds(line, nil, nil, nil)
    let text = String(format: "%.0f px  %@  = %.1f px wide", size, label, lineWidth)
    draw(makeLine(text, labelFont, note), x: 520, baselineFromTop: y)
    y += CGFloat(size) * 1.25 + 3
  }
  y += 8
}

let pngURL = outDir.appendingPathComponent("coretext_text_optical.png")
guard let image = context.makeImage(),
  let destination = CGImageDestinationCreateWithURL(pngURL as CFURL, "public.png" as CFString, 1, nil)
else {
  print("cannot encode the picture")
  exit(1)
}
CGImageDestinationAddImage(destination, image, nil)
if CGImageDestinationFinalize(destination) {
  print("written \(pngURL.path)")
} else {
  print("cannot write \(pngURL.path)")
  exit(1)
}
