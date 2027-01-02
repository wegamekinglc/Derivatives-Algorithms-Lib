#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <dal/risk/xva/aggregator.hpp>
#include <dal/risk/xva/snapshot.hpp>
#include <dal/string/strings.hpp>

namespace Dal::Xva {
    enum class BinaryPrecisionMode_ : std::uint8_t {
        Float64Lossless = 0,
        Float32Compact = 1
    };

    struct BinarySerializationStats_ {
        size_t serializedBytes_ = 0;
        std::uint64_t checksumFnv1a64_ = 0;
        BinaryPrecisionMode_ precision_ = BinaryPrecisionMode_::Float64Lossless;
        std::uint32_t formatVersion_ = 1;
    };

    // Compact, versioned, checksum-protected binary serialization for TradeExposureChunk_.
    // Preserves full ScenarioIdentity_ provenance so deserialized cubes can be safely merged & aggregated.
    [[nodiscard]] std::vector<std::uint8_t> SerializeTradeExposureChunk(const TradeExposureChunk_& chunk,
                                                                        BinaryPrecisionMode_ precision = BinaryPrecisionMode_::Float64Lossless,
                                                                        BinarySerializationStats_* stats = nullptr);

    [[nodiscard]] TradeExposureChunk_ DeserializeTradeExposureChunk(const std::vector<std::uint8_t>& bytes,
                                                                    const ScenarioIdentity_* expectedIdentity = nullptr);

    void SaveTradeExposureChunkToFile(const TradeExposureChunk_& chunk,
                                      const String_& filePath,
                                      BinaryPrecisionMode_ precision = BinaryPrecisionMode_::Float64Lossless,
                                      BinarySerializationStats_* stats = nullptr);

    [[nodiscard]] TradeExposureChunk_ LoadTradeExposureChunkFromFile(const String_& filePath,
                                                                     const ScenarioIdentity_* expectedIdentity = nullptr);

    // Compact, versioned, checksum-protected binary serialization for NettingSetSnapshot_
    // (state arrays, base netting-set MTMs, FX, base exposures, and provenance identity).
    // On reload, attach the matching ModelData_ handle (verified against ScenarioIdentity_::modelDigest_)
    // to immediately serve sub-50ms pre-trade incremental xVA across processes.
    [[nodiscard]] std::vector<std::uint8_t> SerializeNettingSetSnapshot(const NettingSetSnapshot_& snapshot,
                                                                        BinaryPrecisionMode_ precision = BinaryPrecisionMode_::Float64Lossless,
                                                                        BinarySerializationStats_* stats = nullptr);

    [[nodiscard]] NettingSetSnapshot_ DeserializeNettingSetSnapshot(const std::vector<std::uint8_t>& bytes,
                                                                    const Handle_<ModelData_>& model,
                                                                    const XvaEvaluationConfig_& config,
                                                                    bool verifyModelDigest = true);

    void SaveNettingSetSnapshotToFile(const NettingSetSnapshot_& snapshot,
                                      const String_& filePath,
                                      BinaryPrecisionMode_ precision = BinaryPrecisionMode_::Float64Lossless,
                                      BinarySerializationStats_* stats = nullptr);

    [[nodiscard]] NettingSetSnapshot_ LoadNettingSetSnapshotFromFile(const String_& filePath,
                                                                     const Handle_<ModelData_>& model,
                                                                     const XvaEvaluationConfig_& config,
                                                                     bool verifyModelDigest = true);
} // namespace Dal::Xva
