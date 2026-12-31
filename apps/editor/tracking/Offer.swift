import CoreImage
import CoreImage.CIFilterBuiltins
import Foundation

extension PairingOffer {
    // Keep the four-module quiet zone in the bitmap, including in dark mode.
    func makeQRCode() -> Data? {
        let filter = CIFilter.qrCodeGenerator()
        filter.message = Data(text.utf8)
        filter.correctionLevel = "M"
        guard let code = filter.outputImage else { return nil }
        let border: CGFloat = 4
        let backdrop = CIImage(color: .white).cropped(to: code.extent.insetBy(dx: -border, dy: -border))
        let image = code.composited(over: backdrop)
        return CIContext(options: [.useSoftwareRenderer: true])
            .pngRepresentation(of: image, format: .RGBA8, colorSpace: CGColorSpaceCreateDeviceRGB())
    }
}

typealias OfferSink = @convention(c) (UnsafeMutableRawPointer, UnsafePointer<CChar>,
                                      UnsafeRawPointer?, Int32) -> Void

@_cdecl("LudusMakePoseOffer")
func makePoseOffer(_ payload: UnsafePointer<CChar>, _ context: UnsafeMutableRawPointer, _ receive: OfferSink) {
    guard let offer = PairingOffer(String(cString: payload)) else { return }
    let image = offer.makeQRCode() ?? Data()
    offer.recipient.withCString { text in
        image.withUnsafeBytes { receive(context, text, $0.baseAddress, Int32($0.count)) }
    }
}
