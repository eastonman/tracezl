#include <deque>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "common.h"
#include "compressor.h"
#include "config_io.h"
#include "config_wrapper.h"
#include "frame_reader.h"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/zl_decompress.h"
#include "tools/training/utils/thread_pool.h"

namespace {

constexpr size_t kReadBlockSize = 64 * 1024;
constexpr size_t kLargeReadSize = 1024 * 1024;

// Compact the buffer by erasing already-consumed bytes at the front.
void compactBuffer(std::vector<char>& buffer, size_t& pos) {
    if (pos > 0) {
        buffer.erase(buffer.begin(), buffer.begin() + pos);
        pos = 0;
    }
}

// Read more data from the stream into the buffer. Returns bytes actually read.
size_t readIntoBuffer(std::ifstream& stream, std::vector<char>& buffer, size_t amount) {
    size_t currentSize = buffer.size();
    buffer.resize(currentSize + amount);
    stream.read(buffer.data() + currentSize, amount);
    size_t bytesRead = stream.gcount();
    buffer.resize(currentSize + bytesRead);
    return bytesRead;
}

// Ensure the buffer has at least `needed` bytes available starting at `pos`.
// Reads from `stream` as necessary. Returns true if enough data is available.
bool ensureBufferData(std::ifstream& stream, std::vector<char>& buffer, size_t& pos,
                      size_t needed) {
    while (buffer.size() - pos < needed) {
        if (stream.eof()) return false;
        compactBuffer(buffer, pos);
        size_t toRead = std::max(needed - buffer.size(), kLargeReadSize);
        if (readIntoBuffer(stream, buffer, toRead) == 0) return false;
    }
    return true;
}

}  // namespace

void decompress_trace(const std::string& compressed_path, const std::string& output_path,
                      const std::string& config_path, size_t chunk_size, size_t num_threads) {
    std::cout << "Decompressing " << compressed_path << " to " << output_path << " with "
              << num_threads << " threads..." << std::endl;

    std::string configData = tracezl::loadBinaryFile(config_path, "config file");
    tracezl::GshareConfig gshareCfg;
    std::string openzlBlob = tracezl::unwrapConfig(configData, gshareCfg);
    auto compressor = tracezl::createCompressorFromSerialized(openzlBlob, gshareCfg);

    std::ifstream compFile = tracezl::openInputFile(compressed_path, "compressed file");
    size_t compFileSize = compFile.tellg();
    compFile.seekg(0);

    // Read and verify config fingerprint prefix (only present in new-format compressed files).
    // Legacy compressed files (produced before the fingerprint was added) start directly
    // with OpenZL frames and have no prefix. Skip the check for legacy configs.
    if (!gshareCfg.legacy && compFileSize >= tracezl::kCompressedPrefixSize) {
        uint32_t storedFp;
        compFile.read(reinterpret_cast<char*>(&storedFp), sizeof(storedFp));
        uint32_t expectedFp = tracezl::configFingerprint(configData);
        if (storedFp != expectedFp) {
            throw std::runtime_error(
                "Config mismatch: the compressed file was created with different gshare "
                "settings than the provided config file. Please use the same config that "
                "was used for compression.");
        }
        compFileSize -= tracezl::kCompressedPrefixSize;
        if (compFileSize == 0) {
            throw std::runtime_error(
                "Compressed file contains only a config fingerprint prefix with no frame data. "
                "The file may be truncated or corrupt.");
        }
    }

    std::ofstream outFile = tracezl::openOutputFile(output_path, "output file");

    openzl::training::ThreadPool pool(num_threads);
    std::deque<std::future<std::string>> futures;
    const size_t max_queue_size = num_threads * 2;

    std::vector<char> buffer;
    buffer.reserve(chunk_size + 4096);

    size_t bufferPos = 0;
    size_t compProcessed = 0;
    size_t totalDecompressed = 0;

    while (true) {
        // Flow control: drain one result if the queue is full
        if (futures.size() >= max_queue_size) {
            std::string result = futures.front().get();
            futures.pop_front();
            outFile.write(result.data(), result.size());
            totalDecompressed += result.size();
        }

        // Refill buffer if running low
        if (buffer.size() - bufferPos < kReadBlockSize) {
            compactBuffer(buffer, bufferPos);
            size_t bytesRead = readIntoBuffer(compFile, buffer, kReadBlockSize);
            if (bytesRead == 0 && buffer.empty()) break;
        }

        if (buffer.size() - bufferPos == 0) break;

        // Probe frame boundary using the extracted helper
        tracezl::FrameProbeResult probe =
            tracezl::probeFrameBoundary(buffer.data() + bufferPos, buffer.size() - bufferPos);

        if (probe.status == tracezl::FrameProbeResult::kNeedMoreData) {
            compactBuffer(buffer, bufferPos);
            size_t bytesRead = readIntoBuffer(compFile, buffer, kLargeReadSize);
            if (bytesRead == 0) {
                // All input exhausted but still can't parse a frame — data is corrupt
                throw std::runtime_error(
                    "Corrupt or truncated compressed data at offset " +
                    std::to_string(compProcessed));
            }
            continue;
        }

        size_t cSize = probe.compressed_size;

        // Ensure the full frame is in the buffer
        if (!ensureBufferData(compFile, buffer, bufferPos, cSize)) {
            throw std::runtime_error("Unexpected EOF: frame requires " + std::to_string(cSize) +
                                     " bytes at offset " + std::to_string(compProcessed));
        }

        // Copy frame data and submit decompression task
        std::vector<char> frameData(buffer.begin() + bufferPos,
                                    buffer.begin() + bufferPos + cSize);

        futures.push_back(pool.run([frame = std::move(frameData), gshareCfg]() -> std::string {
            openzl::DCtx dctx;
            tracezl::registerGshareDecoder(dctx, gshareCfg);
            auto result = dctx.decompressSerial(std::string_view(frame.data(), frame.size()));
            if (result.size() % kTraceRecordSize != 0) {
                throw std::runtime_error(
                    "Decompressed frame size (" + std::to_string(result.size()) +
                    " bytes) is not a multiple of the trace record size (" +
                    std::to_string(kTraceRecordSize) +
                    " bytes). This may indicate a mismatched config file.");
            }
            return result;
        }));

        bufferPos += cSize;
        compProcessed += cSize;

        std::cout << "\rSubmitted: " << (compProcessed * 100 / compFileSize) << "%" << std::flush;
    }

    // Drain remaining futures
    while (!futures.empty()) {
        std::string result = futures.front().get();
        futures.pop_front();
        outFile.write(result.data(), result.size());
        totalDecompressed += result.size();
    }

    std::cout << std::endl;
    std::cout << "Decompression complete. Recovered " << totalDecompressed << " bytes."
              << std::endl;
}
