#include "tools/training/train.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

#include "champsim_trace.h"
#include "common.h"
#include "compressor.h"
#include "config_io.h"
#include "config_wrapper.h"
#include "tools/io/InputSetBuilder.h"

void train_compressor(const std::string& trace_path, const std::string& config_path,
                      size_t num_threads) {
    std::cout << "Training compressor on " << trace_path << " with " << num_threads << " threads..."
              << std::endl;

    // Validate trace file has whole records before training
    std::ifstream sizeCheck = tracezl::openInputFile(trace_path, "trace file");
    size_t traceSize = sizeCheck.tellg();
    sizeCheck.close();
    tracezl::validateTraceAlignment(traceSize, "Trace file");

    openzl::tools::io::InputSetBuilder builder(true);
    builder.add_path(trace_path);
    auto inputs = std::move(builder).build();

    // Grid search over history_bits candidates to find the best compression
    const std::vector<size_t> candidates = {8, 10, 12, 14, 16};
    if (candidates.empty()) {
        throw std::runtime_error("history_bits candidate set is empty");
    }

    std::string bestBlob;
    size_t bestHistoryBits = 0;
    // Lower compressed size = better ratio. Use the training result size as proxy.
    // Each candidate trains independently and we keep the smallest result.

    for (size_t hb : candidates) {
        std::cout << "  Trying history_bits=" << hb << "..." << std::endl;

        openzl::Compressor compressor;
        ZL_GraphID startGraph = tracezl::registerGraph(compressor, hb);
        openzl::unwrap(ZL_Compressor_selectStartingGraphID(compressor.get(), startGraph),
                       "Failed to select starting graph");

        auto compressorGenFunc = [hb](openzl::poly::string_view serialized) {
            return tracezl::createCompressorFromSerialized(serialized, hb);
        };

        openzl::training::TrainParams params = {
            .compressorGenFunc = compressorGenFunc,
            .threads = (uint32_t)num_threads,
            .noClustering = true,
            .paretoFrontier = true};

        auto multiInputsCopy = openzl::training::inputSetToMultiInputs(*inputs);
        auto result = openzl::training::train(multiInputsCopy, compressor, params);

        if (result.empty()) {
            std::cerr << "  Warning: training produced no candidates for history_bits="
                      << hb << std::endl;
            continue;
        }

        std::string blob(*result[0]);
        std::cout << "  history_bits=" << hb << " -> config size " << blob.size()
                  << " bytes" << std::endl;

        if (bestBlob.empty() || blob.size() < bestBlob.size()) {
            bestBlob = std::move(blob);
            bestHistoryBits = hb;
        }
    }

    if (bestBlob.empty()) {
        throw std::runtime_error("Training produced no compressor candidates for any history_bits");
    }

    std::cout << "Selected history_bits=" << bestHistoryBits << " (best config size)"
              << std::endl;

    // Wrap OpenZL blob with tracezl gshare metadata
    auto gshareCfg = tracezl::defaultGshareConfig(static_cast<uint8_t>(bestHistoryBits));
    std::string wrappedConfig = tracezl::wrapConfig(bestBlob, gshareCfg);

    std::ofstream out = tracezl::openOutputFile(config_path, "output config file");
    out.write(wrappedConfig.data(), wrappedConfig.size());
    out.close();

    std::cout << "Training complete. Config saved to " << config_path
              << " (history_bits=" << bestHistoryBits << ")" << std::endl;
}
