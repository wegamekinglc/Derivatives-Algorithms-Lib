#include <dal/platform/platform.hpp>

#include <cstring>
#include <fstream>
#include <limits>

#include <dal/risk/xva/serialization.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        constexpr char MAGIC_BYTES[8] = {'D', 'A', 'L', 'X', 'V', 'A', '0', '1'};
        constexpr std::uint32_t FORMAT_VERSION = 1;
        constexpr std::uint8_t PAYLOAD_CHUNK = 1;
        constexpr std::uint8_t PAYLOAD_SNAPSHOT = 2;

        // 4-lane 64-bit word FNV-1a-64 checksum (~12+ GB/s on x86-64, deterministic across little-endian builds).
        std::uint64_t ComputeFnv1a64(const std::uint8_t* data, size_t len) noexcept {
            constexpr std::uint64_t prime = 1099511628211ULL;
            std::uint64_t h0 = 14695981039346656037ULL;
            std::uint64_t h1 = 14695981039346656037ULL ^ 0x9e3779b97f4a7c15ULL;
            std::uint64_t h2 = 14695981039346656037ULL ^ 0xbf58476d1ce4e5b9ULL;
            std::uint64_t h3 = 14695981039346656037ULL ^ 0x94d049bb133111ebULL;
            size_t i = 0;
            for (; i + 32 <= len; i += 32) {
                std::uint64_t w0 = 0, w1 = 0, w2 = 0, w3 = 0;
                std::memcpy(&w0, data + i, 8);
                std::memcpy(&w1, data + i + 8, 8);
                std::memcpy(&w2, data + i + 16, 8);
                std::memcpy(&w3, data + i + 24, 8);
                h0 = (h0 ^ w0) * prime;
                h1 = (h1 ^ w1) * prime;
                h2 = (h2 ^ w2) * prime;
                h3 = (h3 ^ w3) * prime;
            }
            std::uint64_t hash = ((h0 ^ (h1 * prime)) ^ (h2 * prime)) ^ (h3 * prime);
            for (; i < len; ++i) {
                hash ^= static_cast<std::uint64_t>(data[i]);
                hash *= prime;
            }
            return hash;
        }

        class BinaryWriter_ {
            std::vector<std::uint8_t> buf_;

        public:
            void Reserve(size_t n) { buf_.reserve(n); }
            [[nodiscard]] const std::vector<std::uint8_t>& Data() const noexcept { return buf_; }
            [[nodiscard]] std::vector<std::uint8_t> Release() noexcept { return std::move(buf_); }

            void WriteRaw(const void* src, size_t n) {
                if (n == 0)
                    return;
                const auto* p = static_cast<const std::uint8_t*>(src);
                buf_.insert(buf_.end(), p, p + n);
            }

            template <class T_> void WritePod(T_ v) { WriteRaw(&v, sizeof(T_)); }

            void WriteString(const String_& s) {
                const auto len = static_cast<std::uint64_t>(s.size());
                WritePod(len);
                WriteRaw(s.data(), s.size());
            }

            void WriteDate(const Date_& d) {
                const std::int32_t serial = d.IsValid() ? static_cast<std::int32_t>(Date::ToExcel(d)) : 0;
                WritePod(serial);
            }

            void WriteOptDate(const std::optional<Date_>& od) {
                WritePod<std::uint8_t>(od.has_value() ? 1 : 0);
                if (od.has_value())
                    WriteDate(*od);
            }

            void WriteDateVec(const Vector_<Date_>& v) {
                WritePod<std::uint64_t>(v.size());
                for (const auto& d : v)
                    WriteDate(d);
            }

            void WriteStringVec(const Vector_<String_>& v) {
                WritePod<std::uint64_t>(v.size());
                for (const auto& s : v)
                    WriteString(s);
            }

            void WriteDoubleVec(const Vector_<>& v, BinaryPrecisionMode_ prec) {
                WritePod<std::uint64_t>(v.size());
                if (v.empty())
                    return;
                if (prec == BinaryPrecisionMode_::Float64Lossless) {
                    WriteRaw(v.data(), v.size() * sizeof(double));
                    return;
                }
                const size_t n = v.size();
                std::vector<float> tmp(n);
                for (size_t i = 0; i < n; ++i)
                    tmp[i] = static_cast<float>(v[i]);
                WriteRaw(tmp.data(), n * sizeof(float));
            }

            void WriteExactDoubleVec(const Vector_<>& v) { WriteDoubleVec(v, BinaryPrecisionMode_::Float64Lossless); }
        };

        class BinaryReader_ {
            const std::uint8_t* data_;
            size_t size_;
            size_t pos_ = 0;

        public:
            BinaryReader_(const std::uint8_t* data, size_t size) : data_(data), size_(size) {}

            [[nodiscard]] size_t Remaining() const noexcept { return size_ - pos_; }

            void ReadRaw(void* dst, size_t n) {
                REQUIRE(n <= Remaining(), "CorruptXvaBinary: unexpected end of buffer");
                if (n > 0)
                    std::memcpy(dst, data_ + pos_, n);
                pos_ += n;
            }

            template <class T_> T_ ReadPod() {
                T_ v{};
                ReadRaw(&v, sizeof(T_));
                return v;
            }

            String_ ReadString() {
                const auto len = ReadPod<std::uint64_t>();
                REQUIRE(len <= Remaining(), "CorruptXvaBinary: invalid string length");
                std::string tmp(static_cast<size_t>(len), '\0');
                if (len > 0)
                    ReadRaw(tmp.data(), static_cast<size_t>(len));
                return String_(tmp);
            }

            Date_ ReadDate() {
                const auto serial = ReadPod<std::int32_t>();
                return serial == 0 ? Date_() : Date::FromExcel(static_cast<int>(serial));
            }

            std::optional<Date_> ReadOptDate() {
                const auto flag = ReadPod<std::uint8_t>();
                if (flag == 0)
                    return std::nullopt;
                return ReadDate();
            }

            Vector_<Date_> ReadDateVec() {
                const auto n = ReadPod<std::uint64_t>();
                REQUIRE(n <= Remaining() / sizeof(std::int32_t), "CorruptXvaBinary: invalid date vector length");
                Vector_<Date_> out;
                out.reserve(static_cast<size_t>(n));
                for (std::uint64_t i = 0; i < n; ++i)
                    out.push_back(ReadDate());
                return out;
            }

            Vector_<String_> ReadStringVec() {
                const auto n = ReadPod<std::uint64_t>();
                REQUIRE(n <= Remaining(), "CorruptXvaBinary: invalid string vector length");
                Vector_<String_> out;
                out.reserve(static_cast<size_t>(n));
                for (std::uint64_t i = 0; i < n; ++i)
                    out.push_back(ReadString());
                return out;
            }

            Vector_<> ReadDoubleVec(BinaryPrecisionMode_ prec) {
                const auto n = ReadPod<std::uint64_t>();
                const size_t elemBytes = prec == BinaryPrecisionMode_::Float64Lossless ? sizeof(double) : sizeof(float);
                REQUIRE(n <= Remaining() / elemBytes, "CorruptXvaBinary: invalid numeric vector length");
                const auto cnt = static_cast<size_t>(n);
                Vector_<> out;
                out.Resize(cnt);
                if (cnt == 0)
                    return out;
                if (prec == BinaryPrecisionMode_::Float64Lossless) {
                    ReadRaw(out.data(), cnt * sizeof(double));
                    return out;
                }
                const std::uint8_t* src = data_ + pos_;
                pos_ += cnt * sizeof(float);
                for (size_t i = 0; i < cnt; ++i) {
                    float f = 0.0F;
                    std::memcpy(&f, src + i * sizeof(float), sizeof(float));
                    out[i] = static_cast<double>(f);
                }
                return out;
            }

            Vector_<> ReadExactDoubleVec() { return ReadDoubleVec(BinaryPrecisionMode_::Float64Lossless); }
        };

        void WriteHeader(BinaryWriter_* w, std::uint8_t payloadKind, BinaryPrecisionMode_ prec) {
            w->WriteRaw(MAGIC_BYTES, sizeof(MAGIC_BYTES));
            w->WritePod<std::uint32_t>(FORMAT_VERSION);
            w->WritePod<std::uint8_t>(payloadKind);
            w->WritePod<std::uint8_t>(static_cast<std::uint8_t>(prec));
            w->WritePod<std::uint16_t>(0);
        }

        BinaryPrecisionMode_ ValidateAndReadHeader(const std::vector<std::uint8_t>& bytes,
                                                   std::uint8_t expectedKind,
                                                   BinaryReader_* r) {
            REQUIRE(bytes.size() >= 24, "CorruptXvaBinary: buffer too short for header and checksum");
            const size_t bodySize = bytes.size() - sizeof(std::uint64_t);
            std::uint64_t storedHash = 0;
            std::memcpy(&storedHash, bytes.data() + bodySize, sizeof(std::uint64_t));
            const std::uint64_t actualHash = ComputeFnv1a64(bytes.data(), bodySize);
            REQUIRE(storedHash == actualHash, "CorruptXvaBinary: FNV-1a checksum mismatch");
            char magic[8]{};
            r->ReadRaw(magic, sizeof(magic));
            REQUIRE(std::memcmp(magic, MAGIC_BYTES, sizeof(MAGIC_BYTES)) == 0, "CorruptXvaBinary: invalid magic bytes");
            const auto ver = r->ReadPod<std::uint32_t>();
            REQUIRE(ver == FORMAT_VERSION, "CorruptXvaBinary: unsupported format version");
            const auto kind = r->ReadPod<std::uint8_t>();
            REQUIRE(kind == expectedKind, "CorruptXvaBinary: unexpected payload type");
            const auto precRaw = r->ReadPod<std::uint8_t>();
            REQUIRE(precRaw <= 1, "CorruptXvaBinary: unknown precision mode");
            (void)r->ReadPod<std::uint16_t>();
            return static_cast<BinaryPrecisionMode_>(precRaw);
        }

        std::vector<std::uint8_t> FinalizeWithChecksum(BinaryWriter_* w,
                                                       BinaryPrecisionMode_ prec,
                                                       BinarySerializationStats_* stats) {
            const auto& cur = w->Data();
            const std::uint64_t hash = ComputeFnv1a64(cur.data(), cur.size());
            w->WritePod<std::uint64_t>(hash);
            auto out = w->Release();
            if (stats != nullptr) {
                stats->serializedBytes_ = out.size();
                stats->checksumFnv1a64_ = hash;
                stats->precision_ = prec;
                stats->formatVersion_ = FORMAT_VERSION;
            }
            return out;
        }

        void WriteIdentity(BinaryWriter_* w, const ScenarioIdentity_& id) {
            w->WriteString(id.modelDigest_);
            w->WriteString(id.numeraireCcy_);
            w->WriteDateVec(id.simGrid_);
            w->WriteString(id.rngSignature_);
            w->WritePod<std::uint64_t>(id.pathOffset_);
            w->WritePod<std::uint64_t>(id.pathCount_);
            w->WriteString(String_(id.boundary_.String()));
        }

        ScenarioIdentity_ ReadIdentity(BinaryReader_* r) {
            ScenarioIdentity_ id;
            id.modelDigest_ = r->ReadString();
            id.numeraireCcy_ = r->ReadString();
            id.simGrid_ = r->ReadDateVec();
            id.rngSignature_ = r->ReadString();
            id.pathOffset_ = static_cast<size_t>(r->ReadPod<std::uint64_t>());
            id.pathCount_ = static_cast<size_t>(r->ReadPod<std::uint64_t>());
            id.boundary_ = PaymentBoundary_(r->ReadString());
            return id;
        }

        void WriteNettingSetResult(BinaryWriter_* w, const NettingSetResult_& ns) {
            w->WriteString(ns.nettingSetId_);
            w->WriteString(String_(ns.signConvention_.String()));
            w->WritePod<std::uint8_t>(ns.hasCsa_ ? 1 : 0);
            w->WriteStringVec(ns.tradeIds_);
            w->WriteExactDoubleVec(ns.ee_);
            w->WriteExactDoubleVec(ns.ene_);
            w->WriteExactDoubleVec(ns.discountedEe_);
            w->WriteExactDoubleVec(ns.discountedEne_);
            w->WriteExactDoubleVec(ns.pfe_);
            w->WriteExactDoubleVec(ns.expectedCollateralBalance_);
            w->WriteExactDoubleVec(ns.discountedExpectedCollateralBalance_);
            w->WriteExactDoubleVec(ns.cvaPeriodContributions_);
            w->WriteExactDoubleVec(ns.dvaPeriodContributions_);
            w->WritePod<double>(ns.cva_);
            w->WritePod<double>(ns.cvaStdError_);
            w->WritePod<double>(ns.dva_);
            w->WritePod<double>(ns.dvaStdError_);
            w->WriteExactDoubleVec(ns.tradeCvaAllocation_);
            w->WriteExactDoubleVec(ns.tradeDvaAllocation_);
            w->WritePod<double>(ns.collateralCvaAllocation_);
            w->WritePod<double>(ns.collateralDvaAllocation_);
        }

        NettingSetResult_ ReadNettingSetResult(BinaryReader_* r) {
            NettingSetResult_ ns;
            ns.nettingSetId_ = r->ReadString();
            ns.signConvention_ = XvaSignConvention_(r->ReadString());
            ns.hasCsa_ = r->ReadPod<std::uint8_t>() != 0;
            ns.tradeIds_ = r->ReadStringVec();
            ns.ee_ = r->ReadExactDoubleVec();
            ns.ene_ = r->ReadExactDoubleVec();
            ns.discountedEe_ = r->ReadExactDoubleVec();
            ns.discountedEne_ = r->ReadExactDoubleVec();
            ns.pfe_ = r->ReadExactDoubleVec();
            ns.expectedCollateralBalance_ = r->ReadExactDoubleVec();
            ns.discountedExpectedCollateralBalance_ = r->ReadExactDoubleVec();
            ns.cvaPeriodContributions_ = r->ReadExactDoubleVec();
            ns.dvaPeriodContributions_ = r->ReadExactDoubleVec();
            ns.cva_ = r->ReadPod<double>();
            ns.cvaStdError_ = r->ReadPod<double>();
            ns.dva_ = r->ReadPod<double>();
            ns.dvaStdError_ = r->ReadPod<double>();
            ns.tradeCvaAllocation_ = r->ReadExactDoubleVec();
            ns.tradeDvaAllocation_ = r->ReadExactDoubleVec();
            ns.collateralCvaAllocation_ = r->ReadPod<double>();
            ns.collateralDvaAllocation_ = r->ReadPod<double>();
            return ns;
        }

        void WritePortfolioResultSummary(BinaryWriter_* w, const PortfolioXvaResult_& res) {
            WriteIdentity(w, res.identity_);
            w->WriteString(String_(res.signConvention_.String()));
            w->WriteDateVec(res.observationDates_);
            w->WriteDateVec(res.defaultGrid_);
            w->WritePod<std::uint64_t>(res.nettingSets_.size());
            for (const auto& ns : res.nettingSets_)
                WriteNettingSetResult(w, ns);
            w->WriteExactDoubleVec(res.portfolioEe_);
            w->WriteExactDoubleVec(res.portfolioEne_);
            w->WriteExactDoubleVec(res.portfolioDiscountedEe_);
            w->WriteExactDoubleVec(res.portfolioDiscountedEne_);
            w->WriteExactDoubleVec(res.portfolioPfe_);
            w->WriteExactDoubleVec(res.meanDiscountFactors_);
            w->WritePod<double>(res.totalCva_);
            w->WritePod<double>(res.totalCvaStdError_);
            w->WritePod<double>(res.totalDva_);
            w->WritePod<double>(res.totalDvaStdError_);
            w->WriteStringVec(res.tradeIds_);
        }

        PortfolioXvaResult_ ReadPortfolioResultSummary(BinaryReader_* r) {
            PortfolioXvaResult_ res;
            res.identity_ = ReadIdentity(r);
            res.signConvention_ = XvaSignConvention_(r->ReadString());
            res.observationDates_ = r->ReadDateVec();
            res.defaultGrid_ = r->ReadDateVec();
            const auto nNs = r->ReadPod<std::uint64_t>();
            res.nettingSets_.reserve(static_cast<size_t>(nNs));
            for (std::uint64_t i = 0; i < nNs; ++i)
                res.nettingSets_.push_back(ReadNettingSetResult(r));
            res.portfolioEe_ = r->ReadExactDoubleVec();
            res.portfolioEne_ = r->ReadExactDoubleVec();
            res.portfolioDiscountedEe_ = r->ReadExactDoubleVec();
            res.portfolioDiscountedEne_ = r->ReadExactDoubleVec();
            res.portfolioPfe_ = r->ReadExactDoubleVec();
            res.meanDiscountFactors_ = r->ReadExactDoubleVec();
            res.totalCva_ = r->ReadPod<double>();
            res.totalCvaStdError_ = r->ReadPod<double>();
            res.totalDva_ = r->ReadPod<double>();
            res.totalDvaStdError_ = r->ReadPod<double>();
            res.tradeIds_ = r->ReadStringVec();
            return res;
        }

        void WriteVecOfDoubleVecs(BinaryWriter_* w, const Vector_<Vector_<>>& arr, BinaryPrecisionMode_ prec) {
            w->WritePod<std::uint64_t>(arr.size());
            for (const auto& v : arr)
                w->WriteDoubleVec(v, prec);
        }

        Vector_<Vector_<>> ReadVecOfDoubleVecs(BinaryReader_* r, BinaryPrecisionMode_ prec) {
            const auto n = r->ReadPod<std::uint64_t>();
            Vector_<Vector_<>> out;
            out.reserve(static_cast<size_t>(n));
            for (std::uint64_t i = 0; i < n; ++i)
                out.push_back(r->ReadDoubleVec(prec));
            return out;
        }

        void VerifyAttachedModelDigest(const Handle_<ModelData_>& model, const String_& expectedDigest) {
            REQUIRE(!model.IsEmpty(), "InvalidSnapshotModel: attached model handle cannot be empty");
            if (const auto* gsr1 = dynamic_cast<const GSRModelData_*>(model.get()); gsr1 != nullptr) {
                REQUIRE(ComputeModelDigest(*gsr1) == expectedDigest,
                        "SnapshotModelDigestMismatch: attached 1F GSR model does not match serialized ScenarioIdentity");
                return;
            }
            if (const auto* gsrM = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()); gsrM != nullptr) {
                REQUIRE(ComputeModelDigest(*gsrM) == expectedDigest,
                        "SnapshotModelDigestMismatch: attached MF GSR model does not match serialized ScenarioIdentity");
                return;
            }
            THROW("InvalidSnapshotModel: attached model must be GSRModelData_ or MultiFactorGSRModelData_");
        }

        void WriteBytesToDisk(const String_& filePath, const std::vector<std::uint8_t>& bytes) {
            std::ofstream ofs(filePath.c_str(), std::ios::binary | std::ios::trunc);
            REQUIRE(ofs.is_open(), "XvaBinaryIoError: unable to open output file for writing");
            ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            REQUIRE(ofs.good(), "XvaBinaryIoError: failed writing serialized bytes to file");
        }

        std::vector<std::uint8_t> ReadBytesFromDisk(const String_& filePath) {
            std::ifstream ifs(filePath.c_str(), std::ios::binary | std::ios::ate);
            REQUIRE(ifs.is_open(), "XvaBinaryIoError: unable to open input file for reading");
            const auto endPos = ifs.tellg();
            REQUIRE(endPos > 0, "XvaBinaryIoError: binary file is empty or unreadable");
            std::vector<std::uint8_t> bytes(static_cast<size_t>(endPos));
            ifs.seekg(0, std::ios::beg);
            ifs.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            REQUIRE(ifs.good(), "XvaBinaryIoError: failed reading binary file");
            return bytes;
        }
    } // namespace

    std::vector<std::uint8_t> SerializeTradeExposureChunk(const TradeExposureChunk_& chunk,
                                                          BinaryPrecisionMode_ precision,
                                                          BinarySerializationStats_* stats) {
        chunk.Validate();
        BinaryWriter_ w;
        const size_t elemSz = precision == BinaryPrecisionMode_::Float64Lossless ? sizeof(double) : sizeof(float);
        w.Reserve(1024 + (chunk.mtm_.size() + chunk.marginMtm_.size() + chunk.discountFactors_.size()) * elemSz);
        WriteHeader(&w, PAYLOAD_CHUNK, precision);
        WriteIdentity(&w, chunk.identity_);
        w.WriteStringVec(chunk.tradeIds_);
        w.WriteStringVec(chunk.nettingSetIds_);
        w.WriteDateVec(chunk.observationDates_);
        w.WriteDoubleVec(chunk.mtm_, precision);
        w.WriteDoubleVec(chunk.marginMtm_, precision);
        w.WriteDoubleVec(chunk.discountFactors_, precision);
        w.WritePod<std::uint64_t>(chunk.csaFxRates_.size());
        for (const auto& [nsId, fx] : chunk.csaFxRates_) {
            w.WriteString(nsId);
            w.WriteDoubleVec(fx, precision);
        }
        w.WritePod<std::uint8_t>(chunk.pathwiseCreditWeights_.has_value() ? 1 : 0);
        if (chunk.pathwiseCreditWeights_.has_value()) {
            w.WriteDoubleVec(chunk.pathwiseCreditWeights_->counterpartyIntervalProb_, precision);
            w.WriteDoubleVec(chunk.pathwiseCreditWeights_->ownIntervalProb_, precision);
        }
        return FinalizeWithChecksum(&w, precision, stats);
    }

    TradeExposureChunk_ DeserializeTradeExposureChunk(const std::vector<std::uint8_t>& bytes,
                                                      const ScenarioIdentity_* expectedIdentity) {
        BinaryReader_ r(bytes.data(), bytes.size() - std::min<size_t>(bytes.size(), sizeof(std::uint64_t)));
        const auto prec = ValidateAndReadHeader(bytes, PAYLOAD_CHUNK, &r);
        TradeExposureChunk_ out;
        out.identity_ = ReadIdentity(&r);
        if (expectedIdentity != nullptr) {
            REQUIRE(out.identity_.MatchesForNetting(*expectedIdentity),
                    "XvaChunkIdentityMismatch: deserialized TradeExposureChunk does not match expected ScenarioIdentity");
        }
        out.tradeIds_ = r.ReadStringVec();
        out.nettingSetIds_ = r.ReadStringVec();
        out.observationDates_ = r.ReadDateVec();
        out.mtm_ = r.ReadDoubleVec(prec);
        out.marginMtm_ = r.ReadDoubleVec(prec);
        out.discountFactors_ = r.ReadDoubleVec(prec);
        const auto nFx = r.ReadPod<std::uint64_t>();
        for (std::uint64_t i = 0; i < nFx; ++i) {
            const auto nsId = r.ReadString();
            out.csaFxRates_[nsId] = r.ReadDoubleVec(prec);
        }
        if (r.ReadPod<std::uint8_t>() != 0) {
            PathwiseCreditWeights_ pw;
            pw.counterpartyIntervalProb_ = r.ReadDoubleVec(prec);
            pw.ownIntervalProb_ = r.ReadDoubleVec(prec);
            out.pathwiseCreditWeights_ = std::move(pw);
        }
        out.Validate();
        return out;
    }

    void SaveTradeExposureChunkToFile(const TradeExposureChunk_& chunk,
                                      const String_& filePath,
                                      BinaryPrecisionMode_ precision,
                                      BinarySerializationStats_* stats) {
        WriteBytesToDisk(filePath, SerializeTradeExposureChunk(chunk, precision, stats));
    }

    TradeExposureChunk_ LoadTradeExposureChunkFromFile(const String_& filePath, const ScenarioIdentity_* expectedIdentity) {
        return DeserializeTradeExposureChunk(ReadBytesFromDisk(filePath), expectedIdentity);
    }

    std::vector<std::uint8_t> SerializeNettingSetSnapshot(const NettingSetSnapshot_& snapshot,
                                                          BinaryPrecisionMode_ precision,
                                                          BinarySerializationStats_* stats) {
        REQUIRE(!snapshot.Empty(), "InvalidNettingSetSnapshot: cannot serialize an empty snapshot");
        BinaryWriter_ w;
        const size_t approx =
            snapshot.MemoryBytes() / (precision == BinaryPrecisionMode_::Float32Compact ? 2 : 1) + 1024 * 1024;
        w.Reserve(approx);
        WriteHeader(&w, PAYLOAD_SNAPSHOT, precision);
        WriteIdentity(&w, snapshot.identity_);
        WritePortfolioResultSummary(&w, snapshot.baseResult_);
        w.WriteDateVec(snapshot.simDates_);
        w.WriteDateVec(snapshot.observationDates_);
        w.WritePod<std::uint64_t>(snapshot.numPaths_);
        w.WritePod<std::uint64_t>(snapshot.numFactors_);
        w.WriteDoubleVec(snapshot.pathStates_, precision);
        w.WriteDoubleVec(snapshot.pathLogNumeraire_, precision);
        w.WriteDoubleVec(snapshot.obsDiscountFactors_, precision);
        w.WriteStringVec(snapshot.nettingSetIds_);
        w.WritePod<std::uint64_t>(snapshot.nettingSetFinalMaturity_.size());
        for (const auto& om : snapshot.nettingSetFinalMaturity_)
            w.WriteOptDate(om);
        WriteVecOfDoubleVecs(&w, snapshot.baseNsCloseoutMtm_, precision);
        WriteVecOfDoubleVecs(&w, snapshot.baseNsMarginMtm_, precision);
        WriteVecOfDoubleVecs(&w, snapshot.baseNsCsaFx_, precision);
        WriteVecOfDoubleVecs(&w, snapshot.baseNsPosExp_, precision);
        WriteVecOfDoubleVecs(&w, snapshot.baseNsNegExp_, precision);
        w.WriteDoubleVec(snapshot.basePortPathCva_, precision);
        w.WriteDoubleVec(snapshot.basePortPathDva_, precision);
        WriteVecOfDoubleVecs(&w, snapshot.baseNsPathCva_, precision);
        WriteVecOfDoubleVecs(&w, snapshot.baseNsPathDva_, precision);
        w.WriteDoubleVec(snapshot.basePortPosExp_, precision);
        w.WriteDoubleVec(snapshot.basePortNegExp_, precision);
        return FinalizeWithChecksum(&w, precision, stats);
    }

    NettingSetSnapshot_ DeserializeNettingSetSnapshot(const std::vector<std::uint8_t>& bytes,
                                                      const Handle_<ModelData_>& model,
                                                      const XvaEvaluationConfig_& config,
                                                      bool verifyModelDigest) {
        config.Validate();
        BinaryReader_ r(bytes.data(), bytes.size() - std::min<size_t>(bytes.size(), sizeof(std::uint64_t)));
        const auto prec = ValidateAndReadHeader(bytes, PAYLOAD_SNAPSHOT, &r);
        NettingSetSnapshot_ out;
        out.identity_ = ReadIdentity(&r);
        if (verifyModelDigest)
            VerifyAttachedModelDigest(model, out.identity_.modelDigest_);
        out.config_ = config;
        out.model_ = model;
        out.baseResult_ = ReadPortfolioResultSummary(&r);
        out.simDates_ = r.ReadDateVec();
        out.observationDates_ = r.ReadDateVec();
        out.numPaths_ = static_cast<size_t>(r.ReadPod<std::uint64_t>());
        out.numFactors_ = static_cast<size_t>(r.ReadPod<std::uint64_t>());
        out.pathStates_ = r.ReadDoubleVec(prec);
        out.pathLogNumeraire_ = r.ReadDoubleVec(prec);
        out.obsDiscountFactors_ = r.ReadDoubleVec(prec);
        out.nettingSetIds_ = r.ReadStringVec();
        for (size_t i = 0; i < out.nettingSetIds_.size(); ++i)
            out.nettingSetIndex_[out.nettingSetIds_[i]] = i;
        const auto nMat = r.ReadPod<std::uint64_t>();
        out.nettingSetFinalMaturity_.reserve(static_cast<size_t>(nMat));
        for (std::uint64_t i = 0; i < nMat; ++i)
            out.nettingSetFinalMaturity_.push_back(r.ReadOptDate());
        out.baseNsCloseoutMtm_ = ReadVecOfDoubleVecs(&r, prec);
        out.baseNsMarginMtm_ = ReadVecOfDoubleVecs(&r, prec);
        out.baseNsCsaFx_ = ReadVecOfDoubleVecs(&r, prec);
        out.baseNsPosExp_ = ReadVecOfDoubleVecs(&r, prec);
        out.baseNsNegExp_ = ReadVecOfDoubleVecs(&r, prec);
        out.basePortPathCva_ = r.ReadDoubleVec(prec);
        out.basePortPathDva_ = r.ReadDoubleVec(prec);
        out.baseNsPathCva_ = ReadVecOfDoubleVecs(&r, prec);
        out.baseNsPathDva_ = ReadVecOfDoubleVecs(&r, prec);
        out.basePortPosExp_ = r.ReadDoubleVec(prec);
        out.basePortNegExp_ = r.ReadDoubleVec(prec);
        REQUIRE(!out.Empty(), "CorruptXvaBinary: deserialized snapshot is empty");
        return out;
    }

    void SaveNettingSetSnapshotToFile(const NettingSetSnapshot_& snapshot,
                                      const String_& filePath,
                                      BinaryPrecisionMode_ precision,
                                      BinarySerializationStats_* stats) {
        WriteBytesToDisk(filePath, SerializeNettingSetSnapshot(snapshot, precision, stats));
    }

    NettingSetSnapshot_ LoadNettingSetSnapshotFromFile(const String_& filePath,
                                                       const Handle_<ModelData_>& model,
                                                       const XvaEvaluationConfig_& config,
                                                       bool verifyModelDigest) {
        return DeserializeNettingSetSnapshot(ReadBytesFromDisk(filePath), model, config, verifyModelDigest);
    }
} // namespace Dal::Xva
