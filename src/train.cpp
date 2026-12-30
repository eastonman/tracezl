#include "tools/training/train.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "champsim_trace.h"
#include "common.h"
#include "compressor.h"
#include "config_io.h"
#include "config_wrapper.h"
#include "fused_codec.h"
#include "io_targets.h"
#include "openzl/codecs/zl_ace.h"
#include "openzl/cpp/CCtx.hpp"
#include "openzl/cpp/DCtx.hpp"
#include "openzl/zl_compress.h"
#include "openzl/zl_decompress.h"
#include "openzl/zl_graph_api.h"
#include "presets.h"

namespace {

constexpr std::size_t kTrainChunkBytes = 4u * 1024u * 1024u;
constexpr std::size_t kMaxTrainChunksPerTrace = 4;
constexpr std::size_t kMaxValBytesPerTrace = 4u * 1024u * 1024u;
constexpr std::size_t kLegacyMaxValBytes = 1024u * 1024u;

void validateCommonTrainArgs(std::size_t num_threads, std::size_t max_time_secs,
                             double min_decomp_mibs) {
    if (num_threads == 0) {
        throw std::invalid_argument("Thread count must be at least 1");
    }
    if (num_threads > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
        throw std::invalid_argument("Thread count exceeds maximum supported value");
    }
    if (max_time_secs == 0) {
        throw std::invalid_argument("Training time budget must be at least 1 second");
    }
    if (!std::isfinite(min_decomp_mibs) || min_decomp_mibs < 0.0) {
        throw std::invalid_argument(
            "Minimum decompression speed must be a finite non-negative number");
    }
}

std::uint64_t inspectRegularTraceFile(const std::string& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        throw std::runtime_error("Training input is not a regular file: " + path);
    }
    const std::uint64_t sz = std::filesystem::file_size(path, ec);
    if (ec || sz == 0) {
        throw std::runtime_error("Empty or unreadable trace file: " + path);
    }
    tracezl::validateTraceAlignment(static_cast<std::size_t>(sz), "Trace file");
    return sz;
}

std::vector<char> readSlice(const std::string& path, std::uint64_t offset, std::size_t size) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Cannot open trace file: " + path);
    }
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!in) {
        throw std::runtime_error("Failed seeking in trace file: " + path);
    }
    std::vector<char> buf(size);
    if (!in.read(buf.data(), static_cast<std::streamsize>(size))) {
        throw std::runtime_error("Failed reading slice from trace file: " + path);
    }
    return buf;
}

// Sample bounded 64-byte-aligned training chunks and a disjoint tail validation slice
// (when the trace is large enough) so multi-GiB traces never OOM or exceed the 512 MiB
// codec frame cap.
struct SampledCorpus {
    std::vector<std::vector<char>> train_buffers;
    std::vector<std::vector<char>> val_buffers;
};

SampledCorpus loadBoundedCorpus(const std::vector<std::string>& trace_paths,
                                std::size_t max_val_bytes) {
    SampledCorpus corpus;
    for (const std::string& path : trace_paths) {
        const std::uint64_t file_size = inspectRegularTraceFile(path);

        // Reserve up to max_val_bytes at the tail for validation; keep it disjoint
        // from training whenever the trace has at least 2 records.
        std::size_t val_size = static_cast<std::size_t>(
            std::min<std::uint64_t>(file_size, static_cast<std::uint64_t>(max_val_bytes)));
        if (file_size >= 2 * kTraceRecordSize && val_size > file_size / 2) {
            val_size = static_cast<std::size_t>(file_size / 2);
        }
        val_size = (val_size / kTraceRecordSize) * kTraceRecordSize;
        if (val_size == 0) {
            val_size = kTraceRecordSize;
        }
        const std::uint64_t val_offset = file_size - static_cast<std::uint64_t>(val_size);
        corpus.val_buffers.push_back(readSlice(path, val_offset, val_size));

        // Sample training chunks from [0, train_region_end). If file has only 1 record,
        // train on the full record.
        const std::uint64_t train_region_end =
            (val_offset >= kTraceRecordSize) ? val_offset : file_size;
        const std::uint64_t max_chunk =
            std::min<std::uint64_t>(static_cast<std::uint64_t>(kTrainChunkBytes), train_region_end);
        const std::size_t chunk_size =
            static_cast<std::size_t>((max_chunk / kTraceRecordSize) * kTraceRecordSize);

        const std::size_t chunk_instrs = chunk_size / kTraceRecordSize;
        const std::size_t num_chunks = static_cast<std::size_t>(std::min<std::uint64_t>(
            kMaxTrainChunksPerTrace, std::max<std::uint64_t>(1, train_region_end / chunk_size)));
        for (std::size_t c = 0; c < num_chunks; ++c) {
            std::uint64_t off = 0;
            if (num_chunks > 1 && train_region_end > static_cast<std::uint64_t>(chunk_size)) {
                const std::uint64_t span =
                    train_region_end - static_cast<std::uint64_t>(chunk_size);
                off = (span * static_cast<std::uint64_t>(c)) /
                      static_cast<std::uint64_t>(num_chunks - 1);
                off = (off / kTraceRecordSize) * kTraceRecordSize;
            }
            // Vary chunk record counts across slices so coprime lengths prevent ACE from
            // specializing fixed-width serial-to-struct transforms to a shared divisor.
            const std::size_t slice_instrs = (num_chunks > 1 && chunk_instrs > num_chunks + 1)
                                                 ? (chunk_instrs - c)
                                                 : chunk_instrs;
            corpus.train_buffers.push_back(readSlice(path, off, slice_instrs * kTraceRecordSize));
        }

        // For small traces that fit in a single training chunk, add a second slice with a
        // coprime instruction count so ACE sees varied stream lengths during search.
        if (num_chunks == 1 && chunk_instrs >= 4) {
            std::size_t sub_instrs = chunk_instrs / 2;
            while (sub_instrs > 1 && std::gcd(chunk_instrs, sub_instrs) != 1) {
                --sub_instrs;
            }
            if (sub_instrs >= 1 && sub_instrs < chunk_instrs) {
                corpus.train_buffers.push_back(readSlice(path, 0, sub_instrs * kTraceRecordSize));
            }
        }
    }
    return corpus;
}

std::vector<openzl::training::MultiInput> buildMultiInputs(
    const std::vector<std::vector<char>>& buffers) {
    std::vector<openzl::training::MultiInput> out;
    out.reserve(buffers.size());
    for (const auto& buf : buffers) {
        openzl::training::MultiInput mi;
        mi.add(openzl::Input::refSerial(buf.data(), buf.size()));
        out.push_back(std::move(mi));
    }
    return out;
}

std::unique_ptr<openzl::Compressor> createFusedCompressorFromSerialized(
    openzl::poly::string_view serialized, const tracezl::FusedCodecConfig& cfg,
    openzl::poly::string_view fatBundle = {}) {
    auto comp = std::make_unique<openzl::Compressor>();
    tracezl::registerFusedEncoder(*comp, std::make_shared<tracezl::FusedMicroarchEncoder>(cfg));
    if (!fatBundle.empty()) {
        comp->deserialize(serialized, fatBundle);
    } else {
        comp->deserialize(serialized);
    }
    comp->setParameter(openzl::CParam::FormatVersion, tracezl::kTracezlOpenzlFormatVersion);
    return comp;
}

// Build small edge-case trace frames (empty, 1-record, prime-length, and arbitrary-byte)
// used to reject ACE candidates whose transforms assume fixed stream-length divisibility
// (such as convert_serial_to_struct with width > 1).
std::vector<std::vector<char>> buildEdgeCaseProbes(
    const std::vector<std::vector<char>>& val_buffers) {
    std::vector<std::vector<char>> probes;

    // 1. Empty frame (0 instructions).
    probes.emplace_back();

    // 2. Single non-branch, non-memory instruction (branch/store/load streams empty).
    {
        trace_instr_format_t rec{};
        rec.ip = 0x401000ULL;
        std::vector<char> buf(kTraceRecordSize);
        std::memcpy(buf.data(), &rec, kTraceRecordSize);
        probes.push_back(std::move(buf));
    }

    // 3. Single branch + store + load instruction (every emitted stream has length 1).
    {
        trace_instr_format_t rec{};
        rec.ip = 0x401004ULL;
        rec.is_branch = 1;
        rec.branch_taken = 1;
        rec.destination_registers[0] = 6;
        rec.source_registers[0] = 6;
        rec.destination_memory[0] = 0x7fffffffe000ULL;
        rec.source_memory[0] = 0x7fffffffe008ULL;
        std::vector<char> buf(kTraceRecordSize);
        std::memcpy(buf.data(), &rec, kTraceRecordSize);
        probes.push_back(std::move(buf));
    }

    // 4. Prime-length mixed trace (7 instructions).
    {
        std::vector<char> buf(7 * kTraceRecordSize, '\0');
        for (std::size_t i = 0; i < 7; ++i) {
            trace_instr_format_t rec{};
            rec.ip = 0x402000ULL + (i % 3) * 4;
            rec.is_branch = (i % 2 == 0) ? 1 : 0;
            rec.branch_taken = (i % 3 == 0) ? 1 : 0;
            rec.destination_registers[0] = static_cast<std::uint8_t>((i + 1) & 0x1F);
            rec.source_registers[0] = static_cast<std::uint8_t>((i + 3) & 0x1F);
            if (i % 2 == 0) {
                rec.destination_memory[0] = 0x7fff0000ULL + i * 8;
            }
            if (i != 5) {
                rec.source_memory[0] = 0x7ffe0000ULL + i * 16;
            }
            std::memcpy(buf.data() + i * kTraceRecordSize, &rec, kTraceRecordSize);
        }
        probes.push_back(std::move(buf));
    }

    // 5. Prime-length arbitrary-byte trace (17 instructions).
    {
        std::vector<char> buf(17 * kTraceRecordSize);
        std::uint32_t state = 0x9e3779b9u;
        for (char& ch : buf) {
            state = state * 1664525u + 1013904223u;
            ch = static_cast<char>((state >> 16) & 0xFFu);
        }
        probes.push_back(std::move(buf));
    }

    // 6. Prime-length real-data prefixes from validation data when available.
    if (!val_buffers.empty()) {
        const auto& val0 = val_buffers[0];
        for (std::size_t instrs : {std::size_t{3}, std::size_t{13}, std::size_t{23}}) {
            const std::size_t bytes = instrs * kTraceRecordSize;
            if (val0.size() >= bytes) {
                probes.emplace_back(val0.begin(),
                                    val0.begin() + static_cast<std::ptrdiff_t>(bytes));
            }
        }
    }

    return probes;
}

bool verifyEdgeCaseProbes(openzl::CCtx& cctx, openzl::DCtx& dctx,
                          const std::vector<std::vector<char>>& probes) {
    std::size_t max_bytes = 1;
    for (const auto& p : probes) {
        max_bytes = std::max(max_bytes, p.size());
    }
    const std::size_t comp_bound = ZL_compressBound(max_bytes);
    std::vector<char> comp_buf(comp_bound);
    std::vector<char> decomp_buf(max_bytes);

    for (const auto& probe : probes) {
        const char* src = probe.empty() ? "" : probe.data();
        ZL_Report cr = ZL_CCtx_compress(cctx.get(), comp_buf.data(), comp_bound, src, probe.size());
        const std::size_t csize = cctx.unwrap(cr, "edge probe compress");

        ZL_Report dr =
            ZL_DCtx_decompress(dctx.get(), decomp_buf.data(), probe.size(), comp_buf.data(), csize);
        const std::size_t dsize = dctx.unwrap(dr, "edge probe decompress");
        if (dsize != probe.size()) {
            return false;
        }
        if (!probe.empty() && std::memcmp(decomp_buf.data(), probe.data(), probe.size()) != 0) {
            return false;
        }
    }
    return true;
}

void writeModelAtomically(const std::string& path, const std::string& content) {
    tracezl::OutputTarget output(path);
    output.write(content.data(), content.size());
    output.commit();
}

}  // namespace

void train_fused_compressor(const std::vector<std::string>& trace_paths,
                            const std::string& config_path, size_t num_threads,
                            size_t max_time_secs, double min_decomp_mibs) {
    if (trace_paths.empty()) {
        throw std::invalid_argument("At least one training trace file is required");
    }
    validateCommonTrainArgs(num_threads, max_time_secs, min_decomp_mibs);

    std::cerr << "Training fused ACE compressor on " << trace_paths.size() << " trace(s) with "
              << num_threads << " threads (budget=" << max_time_secs
              << "s, min_decomp=" << min_decomp_mibs << " MiB/s)...\n";

    SampledCorpus corpus = loadBoundedCorpus(trace_paths, kMaxValBytesPerTrace);
    auto multi_inputs = buildMultiInputs(corpus.train_buffers);

    const tracezl::FusedCodecConfig cfg = tracezl::defaultFusedCodecConfig();
    openzl::Compressor base_comp;
    openzl::NodeID node = tracezl::registerFusedEncoder(
        base_comp, std::make_shared<tracezl::FusedMicroarchEncoder>(cfg));
    std::array<ZL_GraphID, tracezl::FusedMicroarchEncoder::kNumOutputs> ace_graphs{};
    for (std::size_t i = 0; i < ace_graphs.size(); ++i) {
        ace_graphs[i] = ZL_Compressor_buildACEGraph(base_comp.get());
        if (!ZL_GraphID_isValid(ace_graphs[i])) {
            throw std::runtime_error("Failed to build ACE graph for fused stream");
        }
    }
    ZL_GraphID start_graph = ZL_Compressor_registerStaticGraph_fromNode(
        base_comp.get(), node, ace_graphs.data(), ace_graphs.size());
    if (!ZL_GraphID_isValid(start_graph)) {
        throw std::runtime_error("Failed to register fused ACE starting graph");
    }
    base_comp.selectStartingGraph(start_graph);
    base_comp.setParameter(openzl::CParam::FormatVersion, tracezl::kTracezlOpenzlFormatVersion);

    openzl::training::TrainParams params;
    params.compressorGenFunc = [cfg](openzl::poly::string_view serialized,
                                     openzl::poly::string_view fatBundle) {
        return createFusedCompressorFromSerialized(serialized, cfg, fatBundle);
    };
    params.threads = static_cast<std::uint32_t>(num_threads);
    params.maxTimeSecs = max_time_secs;
    params.noClustering = true;
    params.paretoFrontier = true;

    auto candidates = openzl::training::train(multi_inputs, base_comp, params);
    if (candidates.empty()) {
        throw std::runtime_error("ACE training produced no candidates");
    }

    openzl::DCtx dctx;
    tracezl::registerFusedDecoder(dctx);

    std::size_t max_val_slice = 0;
    std::size_t total_val_bytes = 0;
    for (const auto& vb : corpus.val_buffers) {
        max_val_slice = std::max(max_val_slice, vb.size());
        total_val_bytes += vb.size();
    }
    const std::size_t comp_bound = ZL_compressBound(max_val_slice);
    std::vector<char> comp_buf(comp_bound);
    std::vector<char> decomp_buf(max_val_slice, '\0');  // pre-touch pages before timing
    const double eval_mib = static_cast<double>(total_val_bytes) / (1024.0 * 1024.0);
    const auto edge_probes = buildEdgeCaseProbes(corpus.val_buffers);

    std::string best_qualifying_blob;
    std::size_t best_qualifying_size = std::numeric_limits<std::size_t>::max();
    double best_qualifying_decomp = 0.0;

    std::string fastest_fallback_blob;
    double fastest_fallback_decomp = -1.0;
    std::size_t fastest_fallback_size = std::numeric_limits<std::size_t>::max();
    std::string last_error;

    for (const auto& candidate : candidates) {
        try {
            std::string blob(candidate.serializedCompressor.data(),
                             candidate.serializedCompressor.size());
            auto comp = createFusedCompressorFromSerialized(blob, cfg);

            openzl::CCtx cctx;
            cctx.refCompressor(*comp);
            cctx.setParameter(openzl::CParam::FormatVersion, tracezl::kTracezlOpenzlFormatVersion);
            cctx.setParameter(openzl::CParam::StickyParameters, 1);

            std::vector<std::vector<char>> compressed_slices;
            compressed_slices.reserve(corpus.val_buffers.size());
            std::size_t total_csize = 0;
            for (const auto& vb : corpus.val_buffers) {
                ZL_Report cr =
                    ZL_CCtx_compress(cctx.get(), comp_buf.data(), comp_bound, vb.data(), vb.size());
                const std::size_t csize = cctx.unwrap(cr, "eval compress");
                compressed_slices.emplace_back(comp_buf.data(), comp_buf.data() + csize);
                total_csize += csize;
            }

            // Verify byte-exact round-trip (also warms up decoder arena).
            bool verified = true;
            for (std::size_t s = 0; s < corpus.val_buffers.size(); ++s) {
                const auto& vb = corpus.val_buffers[s];
                const auto& cb = compressed_slices[s];
                ZL_Report dr = ZL_DCtx_decompress(dctx.get(), decomp_buf.data(), vb.size(),
                                                  cb.data(), cb.size());
                const std::size_t dsize = dctx.unwrap(dr, "eval decompress");
                if (dsize != vb.size() ||
                    std::memcmp(decomp_buf.data(), vb.data(), vb.size()) != 0) {
                    verified = false;
                    break;
                }
            }
            if (!verified) {
                last_error = "round-trip mismatch";
                continue;
            }
            if (!verifyEdgeCaseProbes(cctx, dctx, edge_probes)) {
                last_error = "edge-case probe round-trip mismatch";
                continue;
            }

            // Median of 3 timed decode passes over all validation slices.
            std::array<double, 3> pass_secs{};
            for (double& sec : pass_secs) {
                const auto t0 = std::chrono::steady_clock::now();
                for (std::size_t s = 0; s < corpus.val_buffers.size(); ++s) {
                    const auto& vb = corpus.val_buffers[s];
                    const auto& cb = compressed_slices[s];
                    ZL_Report dr = ZL_DCtx_decompress(dctx.get(), decomp_buf.data(), vb.size(),
                                                      cb.data(), cb.size());
                    (void)dctx.unwrap(dr, "timed eval decompress");
                }
                const auto t1 = std::chrono::steady_clock::now();
                sec = std::chrono::duration<double>(t1 - t0).count();
            }
            std::sort(pass_secs.begin(), pass_secs.end());
            const double median_sec = pass_secs[1];
            const double decomp_mibs = (median_sec > 0.0) ? (eval_mib / median_sec)
                                                          : std::numeric_limits<double>::infinity();

            if (decomp_mibs >= min_decomp_mibs && total_csize < best_qualifying_size) {
                best_qualifying_size = total_csize;
                best_qualifying_blob = blob;
                best_qualifying_decomp = decomp_mibs;
            }
            if (decomp_mibs > fastest_fallback_decomp) {
                fastest_fallback_decomp = decomp_mibs;
                fastest_fallback_blob = std::move(blob);
                fastest_fallback_size = total_csize;
            }
        } catch (const std::exception& e) {
            last_error = e.what();
        }
    }

    const bool used_qualifying = !best_qualifying_blob.empty();
    const std::string& chosen_blob = used_qualifying ? best_qualifying_blob : fastest_fallback_blob;
    const std::size_t chosen_size = used_qualifying ? best_qualifying_size : fastest_fallback_size;
    const double chosen_decomp = used_qualifying ? best_qualifying_decomp : fastest_fallback_decomp;

    if (chosen_blob.empty()) {
        throw std::runtime_error("No valid ACE candidate passed round-trip verification" +
                                 (last_error.empty() ? std::string() : (": " + last_error)));
    }
    if (!used_qualifying) {
        std::cerr << "Warning: no ACE candidate met --min-decomp-mibs " << min_decomp_mibs
                  << " MiB/s; selected fastest candidate (" << std::fixed << std::setprecision(2)
                  << chosen_decomp << " MiB/s)\n";
    }

    const std::string wrapped = tracezl::wrapFusedModel(chosen_blob);
    writeModelAtomically(config_path, wrapped);

    std::cerr << std::fixed << std::setprecision(2) << "Training complete. Saved fused model to "
              << config_path << " (val ratio="
              << (static_cast<double>(total_val_bytes) / static_cast<double>(chosen_size))
              << "x, val 1T decomp=" << chosen_decomp << " MiB/s)\n";
}

void train_compressor(const std::string& trace_path, const std::string& config_path,
                      size_t num_threads, bool gshare_enabled) {
    validateCommonTrainArgs(num_threads, 5, 0.0);

    std::cerr << "Training legacy gshare compressor on " << trace_path << " with " << num_threads
              << " threads...\n";

    SampledCorpus corpus = loadBoundedCorpus({trace_path}, kLegacyMaxValBytes);
    const std::vector<char>& evalData = corpus.val_buffers[0];
    const auto edge_probes = buildEdgeCaseProbes(corpus.val_buffers);

    const std::vector<std::size_t> candidates =
        gshare_enabled ? std::vector<std::size_t>{10, 12, 14} : std::vector<std::size_t>{12};

    openzl::DCtx dctx;
    tracezl::registerGshareDecoder(dctx);
    const std::size_t bound = ZL_compressBound(evalData.size());
    std::vector<char> compressed(bound);
    std::vector<char> decompressed(evalData.size());

    std::string bestBlob;
    std::size_t bestHistoryBits = 0;
    std::size_t bestCompressedSize = std::numeric_limits<std::size_t>::max();
    std::string lastError;

    for (std::size_t hb : candidates) {
        try {
            auto gshareCfg = tracezl::defaultGshareConfig(static_cast<std::uint8_t>(hb));
            gshareCfg.enabled = gshare_enabled;

            openzl::Compressor compressor;
            ZL_GraphID startGraph = tracezl::registerGraph(compressor, gshareCfg);
            if (!ZL_GraphID_isValid(startGraph)) {
                throw std::runtime_error("Failed to register legacy gshare graph");
            }
            compressor.selectStartingGraph(startGraph);
            compressor.setParameter(openzl::CParam::FormatVersion,
                                    tracezl::kTracezlOpenzlFormatVersion);

            auto compressorGenFunc = [gshareCfg](openzl::poly::string_view serialized,
                                                 openzl::poly::string_view fatBundle) {
                return tracezl::createCompressorFromSerialized(serialized, gshareCfg, fatBundle);
            };

            openzl::training::TrainParams params;
            params.compressorGenFunc = compressorGenFunc;
            params.threads = static_cast<std::uint32_t>(num_threads);
            params.maxTimeSecs = 5;
            params.noClustering = true;
            params.paretoFrontier = true;

            auto multiInputsCopy = buildMultiInputs(corpus.train_buffers);
            auto result = openzl::training::train(multiInputsCopy, compressor, params);

            for (const auto& candidate : result) {
                try {
                    std::string blob(candidate.serializedCompressor.data(),
                                     candidate.serializedCompressor.size());
                    auto testCompressor = tracezl::createCompressorFromSerialized(
                        blob, gshareCfg, openzl::poly::string_view{});
                    testCompressor->setParameter(openzl::CParam::FormatVersion,
                                                 tracezl::kTracezlOpenzlFormatVersion);

                    openzl::CCtx cctx;
                    cctx.refCompressor(*testCompressor);
                    cctx.setParameter(openzl::CParam::FormatVersion,
                                      tracezl::kTracezlOpenzlFormatVersion);
                    cctx.setParameter(openzl::CParam::StickyParameters, 1);
                    const std::size_t compSize = cctx.unwrap(
                        ZL_CCtx_compress(cctx.get(), compressed.data(), compressed.size(),
                                         evalData.data(), evalData.size()),
                        "eval compress");

                    const std::size_t decompSize = dctx.unwrap(
                        ZL_DCtx_decompress(dctx.get(), decompressed.data(), decompressed.size(),
                                           compressed.data(), compSize),
                        "eval decompress");
                    if (decompSize != evalData.size() ||
                        std::memcmp(decompressed.data(), evalData.data(), evalData.size()) != 0) {
                        lastError = "legacy candidate round-trip mismatch";
                        continue;
                    }
                    if (!verifyEdgeCaseProbes(cctx, dctx, edge_probes)) {
                        lastError = "legacy candidate edge-case probe mismatch";
                        continue;
                    }

                    if (compSize < bestCompressedSize) {
                        bestCompressedSize = compSize;
                        bestBlob = std::move(blob);
                        bestHistoryBits = hb;
                    }
                } catch (const std::exception& e) {
                    lastError = e.what();
                }
            }
        } catch (const std::exception& e) {
            lastError = e.what();
            std::cerr << "  history_bits=" << hb << " training failed: " << e.what() << "\n";
        }
    }

    if (bestBlob.empty()) {
        throw std::runtime_error(
            "Training produced no valid compressor candidates for any history_bits" +
            (lastError.empty() ? std::string() : (": " + lastError)));
    }

    auto gshareCfg = tracezl::defaultGshareConfig(static_cast<std::uint8_t>(bestHistoryBits));
    gshareCfg.enabled = gshare_enabled;
    const std::string wrappedConfig = tracezl::wrapConfig(bestBlob, gshareCfg);
    writeModelAtomically(config_path, wrappedConfig);

    std::cerr << "Training complete. Config saved to " << config_path
              << " (history_bits=" << bestHistoryBits << ")\n";
}
