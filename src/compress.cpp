#include <deque>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "compressor.h"
#include "config_io.h"
#include "config_wrapper.h"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/zl_compress.h"
#include "tools/training/utils/thread_pool.h"

void compress_trace(const std::string& trace_path, const std::string& output_path,
                    const std::string& config_path, size_t chunk_size, size_t num_threads) {
    std::cout << "Compressing " << trace_path << " with " << num_threads << " threads..."
              << std::endl;

    std::string configData = tracezl::loadBinaryFile(config_path, "config file");
    tracezl::GshareConfig gshareCfg;
    std::string openzlBlob = tracezl::unwrapConfig(configData, gshareCfg);
    auto compressor = tracezl::createCompressorFromSerialized(openzlBlob, gshareCfg);
    compressor->setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);

    std::ifstream inFile = tracezl::openInputFile(trace_path, "trace file");
    size_t totalSize = inFile.tellg();
    inFile.seekg(0);

    // Empty trace produces empty output
    if (totalSize == 0) {
        tracezl::openOutputFile(output_path, "output file");
        std::cout << "Empty trace file, nothing to compress." << std::endl;
        return;
    }

    tracezl::validateTraceAlignment(totalSize, "Trace file");

    std::ofstream outFile = tracezl::openOutputFile(output_path, "output file");

    // Write config fingerprint prefix for non-legacy configs so decompression
    // can detect mismatched configs. Legacy configs produce legacy compressed
    // files without a prefix.
    if (!gshareCfg.legacy) {
        uint32_t fp = tracezl::configFingerprint(configData);
        outFile.write(reinterpret_cast<const char*>(&fp), sizeof(fp));
    }

    openzl::training::ThreadPool pool(num_threads);
    std::deque<std::future<std::string>> futures;
    const size_t max_queue_size = num_threads * 2;

    size_t processed = 0;
    size_t totalCompressed = gshareCfg.legacy ? 0 : tracezl::kCompressedPrefixSize;

    while (processed < totalSize) {
        // Flow control: if queue is full, write one result
        if (futures.size() >= max_queue_size) {
            std::string result = futures.front().get();
            futures.pop_front();

            outFile.write(result.data(), result.size());
            totalCompressed += result.size();
        }

        size_t remaining = totalSize - processed;
        size_t toRead = std::min(remaining, chunk_size);

        // Align to trace record boundary
        if (toRead % kTraceRecordSize != 0 && toRead < remaining) {
            toRead = (toRead / kTraceRecordSize) * kTraceRecordSize;
        }

        // Read chunk
        std::vector<char> buffer(toRead);
        inFile.read(buffer.data(), toRead);
        processed += toRead;

        // Submit task
        // We capture compressor by raw pointer. The main thread outlives the tasks.
        openzl::Compressor* rawCompressor = compressor.get();

        futures.push_back(pool.run([rawCompressor, data = std::move(buffer)]() -> std::string {
            openzl::CCtx cctx;
            cctx.refCompressor(*rawCompressor);
            cctx.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);
            cctx.setParameter(openzl::CParam::StickyParameters,
                              1);  // Sticky local to this CCtx, fine.

            size_t bound = ZL_compressBound(data.size());
            std::string compressed(bound, '\0');

            ZL_Report res =
                ZL_CCtx_compress(cctx.get(), compressed.data(), bound, data.data(), data.size());
            size_t cSize = cctx.unwrap(res, "Compression failed");
            compressed.resize(cSize);
            return compressed;
        }));

        std::cout << "\rSubmitted: " << (processed * 100 / totalSize) << "%" << std::flush;
    }

    // Drain remaining futures
    while (!futures.empty()) {
        std::string result = futures.front().get();
        futures.pop_front();
        outFile.write(result.data(), result.size());
        totalCompressed += result.size();
    }

    std::cout << std::endl;
    std::cout << "Compressed size: " << totalCompressed
              << " bytes (Ratio: " << (double)totalSize / totalCompressed << ")" << std::endl;
}
