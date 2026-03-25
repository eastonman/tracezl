#include "tools/training/train.h"

#include <fstream>
#include <iostream>
#include <stdexcept>

#include "champsim_trace.h"
#include "common.h"
#include "compressor.h"
#include "config_io.h"
#include "tools/io/InputSetBuilder.h"

void train_compressor(const std::string& trace_path, const std::string& config_path,
                      size_t num_threads) {
    std::cout << "Training compressor on " << trace_path << " with " << num_threads << " threads..."
              << std::endl;

    // Validate trace file has whole records before training
    std::ifstream sizeCheck = tracezl::openInputFile(trace_path, "trace file");
    size_t traceSize = sizeCheck.tellg();
    sizeCheck.close();
    if (traceSize == 0) {
        throw std::runtime_error("Trace file is empty, no training data available");
    }
    if (traceSize % kTraceRecordSize != 0) {
        throw std::runtime_error("Trace file size (" + std::to_string(traceSize) +
                                 " bytes) is not a multiple of the record size (" +
                                 std::to_string(kTraceRecordSize) + " bytes). File may be corrupt.");
    }

    openzl::tools::io::InputSetBuilder builder(true);
    builder.add_path(trace_path);
    auto inputs = std::move(builder).build();

    openzl::Compressor compressor;
    ZL_GraphID startGraph = tracezl::registerGraph(compressor);

    openzl::unwrap(ZL_Compressor_selectStartingGraphID(compressor.get(), startGraph),
                   "Failed to select starting graph");

    openzl::training::TrainParams params = {
        .compressorGenFunc = tracezl::createCompressorFromSerialized,
        .threads = (uint32_t)num_threads,
        .noClustering = true,
        .paretoFrontier = true};

    auto multiInputs = openzl::training::inputSetToMultiInputs(*inputs);
    auto result = openzl::training::train(multiInputs, compressor, params);

    if (result.empty()) {
        throw std::runtime_error("Training produced no compressor candidates");
    }

    std::ofstream out = tracezl::openOutputFile(config_path, "output config file");
    out << *result[0];
    out.close();

    std::cout << "Training complete. Config saved to " << config_path << std::endl;
}
