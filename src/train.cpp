#include "tools/training/train.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

#include "champsim_trace.h"
#include "common.h"
#include "compressor.h"
#include "config_io.h"
#include "config_wrapper.h"
#include "gshare_codec.h"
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

    const size_t history_bits = tracezl::kDefaultHistoryBits;

    openzl::Compressor compressor;
    ZL_GraphID startGraph = tracezl::registerGraph(compressor, history_bits);

    openzl::unwrap(ZL_Compressor_selectStartingGraphID(compressor.get(), startGraph),
                   "Failed to select starting graph");

    auto compressorGenFunc = [history_bits](openzl::poly::string_view serialized) {
        return tracezl::createCompressorFromSerialized(serialized, history_bits);
    };

    openzl::training::TrainParams params = {
        .compressorGenFunc = compressorGenFunc,
        .threads = (uint32_t)num_threads,
        .noClustering = true,
        .paretoFrontier = true};

    auto multiInputs = openzl::training::inputSetToMultiInputs(*inputs);
    auto result = openzl::training::train(multiInputs, compressor, params);

    if (result.empty()) {
        throw std::runtime_error("Training produced no compressor candidates");
    }

    // Wrap OpenZL blob with tracezl gshare metadata
    std::string openzlBlob(*result[0]);
    std::string wrappedConfig = tracezl::wrapConfig(openzlBlob, static_cast<uint16_t>(history_bits));

    std::ofstream out = tracezl::openOutputFile(config_path, "output config file");
    out.write(wrappedConfig.data(), wrappedConfig.size());
    out.close();

    std::cout << "Training complete. Config saved to " << config_path
              << " (history_bits=" << history_bits << ")" << std::endl;
}
