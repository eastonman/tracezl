#include "tools/training/train.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "compressor.h"
#include "config_io.h"
#include "config_wrapper.h"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/zl_compress.h"
#include "tools/io/InputSetBuilder.h"

void train_compressor(const std::string& trace_path, const std::string& config_path,
                      size_t num_threads, bool gshare_enabled) {
    std::cerr << "Training compressor on " << trace_path << " with " << num_threads << " threads..."
              << std::endl;

    std::ifstream traceStream = tracezl::openInputFile(trace_path, "trace file");
    traceStream.seekg(0, std::ios::end);
    std::streampos endPos = traceStream.tellg();
    if (endPos < 0) {
        throw std::runtime_error("Failed to determine size of trace file: " + trace_path);
    }
    size_t traceSize = static_cast<size_t>(endPos);
    tracezl::validateTraceAlignment(traceSize, "Trace file");

    openzl::tools::io::InputSetBuilder builder(true);
    builder.add_path(trace_path);
    auto inputs = std::move(builder).build();

    // Choose a held-out validation slice from the tail of the trace so that
    // evaluation does not only measure the region that training already saw.
    const size_t kValidationBytes = 1024 * 1024;
    const size_t kFullTraceThreshold = 2 * kValidationBytes;
    size_t evalSize = (traceSize >= kFullTraceThreshold) ? kValidationBytes : traceSize;
    evalSize = (evalSize / kTraceRecordSize) * kTraceRecordSize;
    size_t evalOffset = traceSize - evalSize;

    traceStream.clear();
    traceStream.seekg(static_cast<std::streamoff>(evalOffset), std::ios::beg);
    std::vector<char> evalData(evalSize);
    traceStream.read(evalData.data(), static_cast<std::streamsize>(evalSize));
    if (!traceStream) {
        throw std::runtime_error("Failed to read validation slice from trace file: " + trace_path);
    }
    traceStream.close();

    const std::vector<size_t> candidates =
        gshare_enabled ? std::vector<size_t>{8, 10, 12, 14, 16}
                       : std::vector<size_t>{12};  // single candidate when gshare is disabled

    std::string bestBlob;
    size_t bestHistoryBits = 0;
    size_t bestCompressedSize = SIZE_MAX;

    for (size_t hb : candidates) {
        std::cerr << "  Trying history_bits=" << hb << "..." << std::endl;

        try {
            auto gshareCfg = tracezl::defaultGshareConfig(static_cast<uint8_t>(hb));
            gshareCfg.enabled = gshare_enabled;

            openzl::Compressor compressor;
            ZL_GraphID startGraph = tracezl::registerGraph(compressor, gshareCfg);
            openzl::unwrap(ZL_Compressor_selectStartingGraphID(compressor.get(), startGraph),
                           "Failed to select starting graph");
            compressor.setParameter(openzl::CParam::FormatVersion, ZL_MAX_FORMAT_VERSION);

            auto compressorGenFunc = [gshareCfg](openzl::poly::string_view serialized,
                                                 openzl::poly::string_view fatBundle) {
                return tracezl::createCompressorFromSerialized(serialized, gshareCfg, fatBundle);
            };

            openzl::training::TrainParams params;
            params.compressorGenFunc = compressorGenFunc;
            params.threads = static_cast<uint32_t>(num_threads);
            params.noClustering = true;
            params.paretoFrontier = true;

            auto multiInputsCopy = openzl::training::inputSetToMultiInputs(*inputs);
            auto result = openzl::training::train(multiInputsCopy, compressor, params);

            if (result.empty()) {
                std::cerr << "  Warning: no candidates for history_bits=" << hb << std::endl;
                continue;
            }

            for (size_t ri = 0; ri < result.size(); ++ri) {
                try {
                    std::string blob(result[ri].serializedCompressor.data(),
                                     result[ri].serializedCompressor.size());
                    auto testCompressor = tracezl::createCompressorFromSerialized(
                        blob, gshareCfg, openzl::poly::string_view{});
                    testCompressor->setParameter(openzl::CParam::FormatVersion,
                                                 ZL_MAX_FORMAT_VERSION);

                    openzl::CCtx cctx;
                    cctx.refCompressor(*testCompressor);
                    size_t bound = ZL_compressBound(evalData.size());
                    std::vector<char> compressed(bound);
                    size_t compSize = openzl::unwrap(
                        ZL_CCtx_compress(cctx.get(), compressed.data(), compressed.size(),
                                         evalData.data(), evalData.size()),
                        "eval compress");

                    std::cerr << "  history_bits=" << hb << " pareto[" << ri << "] -> compressed "
                              << compSize
                              << " bytes (ratio: " << (evalData.size() / (double)compSize) << "x)"
                              << std::endl;

                    if (compSize < bestCompressedSize) {
                        bestCompressedSize = compSize;
                        bestBlob = std::move(blob);
                        bestHistoryBits = hb;
                    }
                } catch (const std::exception& e) {
                    std::cerr << "  history_bits=" << hb << " pareto[" << ri
                              << "] eval skipped: " << e.what() << std::endl;
                }
            }
        } catch (const std::exception& e) {
            std::cerr << "  history_bits=" << hb << " training failed: " << e.what() << std::endl;
        }
    }

    if (bestBlob.empty()) {
        throw std::runtime_error("Training produced no compressor candidates for any history_bits");
    }

    double bestRatio = evalData.size() / (double)bestCompressedSize;
    std::cerr << "Selected history_bits=" << bestHistoryBits << " (best ratio: " << bestRatio
              << "x)" << std::endl;

    auto gshareCfg = tracezl::defaultGshareConfig(static_cast<uint8_t>(bestHistoryBits));
    gshareCfg.enabled = gshare_enabled;
    std::string wrappedConfig = tracezl::wrapConfig(bestBlob, gshareCfg);

    std::ofstream out = tracezl::openOutputFile(config_path, "output config file");
    out.write(wrappedConfig.data(), static_cast<std::streamsize>(wrappedConfig.size()));
    out.close();

    std::cerr << "Training complete. Config saved to " << config_path
              << " (history_bits=" << bestHistoryBits << ")" << std::endl;
}
