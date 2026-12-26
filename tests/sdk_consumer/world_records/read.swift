// Run only the generated named loads. No World query, renderer or frame submission is needed.
import Foundation
import Metal

guard let device = MTLCreateSystemDefaultDevice() else {
    fatalError("[capability-unavailable:compute-storage] No Metal device")
}
FileHandle.standardError.write(Data("\(device.name)\n".utf8))
let source = try String(contentsOfFile: CommandLine.arguments[1], encoding: .utf8)
let library = try device.makeLibrary(source: source, options: nil)
let pipeline = try device.makeComputePipelineState(function: library.makeFunction(name: "ReadSentinels")!)
let packed = FileHandle.standardInput.readDataToEndOfFile()
let edgeBytes = 96
let sampleBytes = 16
precondition(packed.count == edgeBytes + sampleBytes)
let queue = device.makeCommandQueue()!
let command = queue.makeCommandBuffer()!
let encoder = command.makeComputeCommandEncoder()!
encoder.setComputePipelineState(pipeline)
packed.withUnsafeBytes { bytes in
    encoder.setBytes(bytes.baseAddress!, length: edgeBytes, index: 0)
    encoder.setBytes(bytes.baseAddress!.advanced(by: edgeBytes), length: sampleBytes, index: 1)
}
let result = device.makeBuffer(length: 13 * MemoryLayout<UInt32>.size, options: .storageModeShared)!
encoder.setBuffer(result, offset: 0, index: 2)
let one = MTLSize(width: 1, height: 1, depth: 1)
encoder.dispatchThreadgroups(one, threadsPerThreadgroup: one)
encoder.endEncoding()
command.commit()
command.waitUntilCompleted()
precondition(command.status == .completed, String(describing: command.error))
FileHandle.standardOutput.write(Data(bytes: result.contents(), count: result.length))
