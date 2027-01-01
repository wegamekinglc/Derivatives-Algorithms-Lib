#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <sstream>

#include <dal/risk/xva/provenance.hpp>

namespace Dal {
#include <dal/auto/MG_CubeRetentionPolicy_enum.inc>
#include <dal/auto/MG_PaymentBoundary_enum.inc>
#include <dal/auto/MG_XvaSignConvention_enum.inc>

    namespace Xva {
        namespace {
            class DigestBuilder_ {
                std::uint64_t hash_ = 14695981039346656037ULL;

                void MixBytes(const void* data, size_t size) {
                    const auto* bytes = static_cast<const unsigned char*>(data);
                    for (size_t i = 0; i < size; ++i) {
                        hash_ ^= static_cast<std::uint64_t>(bytes[i]);
                        hash_ *= 1099511628211ULL;
                    }
                }

            public:
                void AddUInt64(std::uint64_t value) { MixBytes(&value, sizeof(value)); }

                void AddDouble(double value) {
                    // Canonicalize -0.0 to +0.0 so equivalent curves produce identical digests.
                    const double canonical = value == 0.0 ? 0.0 : value;
                    std::uint64_t bits = 0;
                    std::memcpy(&bits, &canonical, sizeof(bits));
                    AddUInt64(bits);
                }

                void AddString(const String_& text) {
                    AddUInt64(text.size());
                    if (!text.empty())
                        MixBytes(text.data(), text.size());
                }

                void AddDate(const Date_& date) { AddUInt64(static_cast<std::uint64_t>(date - Date::Minimum())); }

                void AddDates(const Vector_<Date_>& dates) {
                    AddUInt64(dates.size());
                    for (const auto& d : dates)
                        AddDate(d);
                }

                void AddDoubles(const Vector_<>& values) {
                    AddUInt64(values.size());
                    for (const double v : values)
                        AddDouble(v);
                }

                void AddMatrix(const Matrix_<>& values) {
                    AddUInt64(static_cast<std::uint64_t>(values.Rows()));
                    AddUInt64(static_cast<std::uint64_t>(values.Cols()));
                    for (int r = 0; r < values.Rows(); ++r)
                        for (int c = 0; c < values.Cols(); ++c)
                            AddDouble(values(r, c));
                }

                [[nodiscard]] String_ Hex() const {
                    std::ostringstream os;
                    os << std::hex << std::setfill('0') << std::setw(16) << hash_;
                    return String_(os.str());
                }
            };

            void HashCurve(const GSRCurveData_& curve, DigestBuilder_* builder) {
                builder->AddString(curve.currency_);
                builder->AddDate(curve.evaluationDate_);
                builder->AddDates(curve.nodeDates_);
                builder->AddDoubles(curve.discountLogDF_);
                builder->AddUInt64(curve.projectionTenors_.size());
                for (const auto& tenor : curve.projectionTenors_)
                    builder->AddString(tenor);
                builder->AddMatrix(curve.projectionLogDF_);
            }

            bool DatesStrictlyIncreasing(const Vector_<Date_>& dates, const Date_& lowerBound) {
                if (dates.empty())
                    return false;
                for (size_t i = 0; i < dates.size(); ++i) {
                    if (!dates[i].IsValid() || dates[i] < lowerBound)
                        return false;
                    if (i > 0 && !(dates[i] > dates[i - 1]))
                        return false;
                }
                return true;
            }
            bool MatchesModelAndGrid(const ScenarioIdentity_& lhs, const ScenarioIdentity_& rhs) noexcept {
                return lhs.modelDigest_ == rhs.modelDigest_ && lhs.numeraireCcy_ == rhs.numeraireCcy_ && lhs.simGrid_ == rhs.simGrid_;
            }

            bool MatchesRngAndPaths(const ScenarioIdentity_& lhs, const ScenarioIdentity_& rhs) noexcept {
                return lhs.rngSignature_ == rhs.rngSignature_ && lhs.pathOffset_ == rhs.pathOffset_ && lhs.pathCount_ == rhs.pathCount_ &&
                       lhs.boundary_ == rhs.boundary_;
            }
        } // namespace

        bool ScenarioIdentity_::IsValid() const noexcept {
            return !modelDigest_.empty() && !numeraireCcy_.empty() && !simGrid_.empty() && !rngSignature_.empty() && pathCount_ > 0 &&
                   boundary_ != PaymentBoundary_::Value_::_NOT_SET;
        }

        bool ScenarioIdentity_::MatchesForNetting(const ScenarioIdentity_& rhs) const noexcept {
            return IsValid() && rhs.IsValid() && MatchesModelAndGrid(*this, rhs) && MatchesRngAndPaths(*this, rhs);
        }

        String_ ScenarioIdentity_::CanonicalSummary() const {
            REQUIRE(IsValid(), "InvalidScenarioIdentity: identity fields are incomplete");
            std::ostringstream os;
            os << "model=" << modelDigest_ << "|ccy=" << numeraireCcy_ << "|grid=" << simGrid_.size() << ":" << Date::ToString(simGrid_.front())
               << ".." << Date::ToString(simGrid_.back()) << "|rng=" << rngSignature_ << "|paths=" << pathOffset_ << "+" << pathCount_
               << "|boundary=" << boundary_.String();
            return String_(os.str());
        }

        void ExposureClockGrid_::Validate() const {
            REQUIRE(valuationDate_.IsValid(), "InvalidExposureClockGrid: invalid valuation date");
            REQUIRE(DatesStrictlyIncreasing(observationDates_, valuationDate_),
                    "InvalidExposureClockGrid: observation dates must be valid, strictly increasing, and on or after valuation date");
            if (!marginCallDates_.empty()) {
                REQUIRE(DatesStrictlyIncreasing(marginCallDates_, valuationDate_),
                        "InvalidExposureClockGrid: margin call dates must be valid, strictly increasing, and on or after valuation date");
                for (const auto& callDate : marginCallDates_)
                    REQUIRE(std::binary_search(observationDates_.begin(), observationDates_.end(), callDate),
                            "InvalidExposureClockGrid: every margin call date must belong to observation dates");
            }
            REQUIRE(DatesStrictlyIncreasing(defaultGrid_, valuationDate_),
                    "InvalidExposureClockGrid: default grid must be valid, strictly increasing, and on or after valuation date");
            REQUIRE(closeoutDateIndex_.size() == defaultGrid_.size(),
                    "InvalidExposureClockGrid: closeout index count must match default grid size");
            for (size_t i = 0; i < defaultGrid_.size(); ++i) {
                REQUIRE(closeoutDateIndex_[i] < observationDates_.size(), "InvalidExposureClockGrid: closeout index out of range");
                REQUIRE(observationDates_[closeoutDateIndex_[i]] >= defaultGrid_[i],
                        "InvalidExposureClockGrid: closeout date precedes default date");
            }
        }

        ExposureClockGrid_ ExposureClockGrid_::Uniform(const Date_& valuationDate, const Vector_<Date_>& observationDates) {
            ExposureClockGrid_ grid;
            grid.valuationDate_ = valuationDate;
            grid.observationDates_ = observationDates;
            grid.defaultGrid_ = observationDates;
            grid.closeoutDateIndex_.Resize(observationDates.size());
            for (size_t i = 0; i < observationDates.size(); ++i)
                grid.closeoutDateIndex_[i] = i;
            grid.Validate();
            return grid;
        }

        ExposureClockGrid_ ExposureClockGrid_::WithMpor(const Date_& valuationDate,
                                                        const Vector_<Date_>& defaultGrid,
                                                        int mporDays,
                                                        const Vector_<Date_>& extraMarginCallDates) {
            REQUIRE(valuationDate.IsValid(), "InvalidExposureClockGrid: invalid valuation date");
            REQUIRE(mporDays >= 0, "InvalidExposureClockGrid: mporDays must be non-negative");
            REQUIRE(DatesStrictlyIncreasing(defaultGrid, valuationDate),
                    "InvalidExposureClockGrid: default grid must be valid, strictly increasing, and on or after valuation date");

            Vector_<Date_> obsDates;
            obsDates.reserve(defaultGrid.size() * 2 + extraMarginCallDates.size());
            Vector_<Date_> callDates;
            callDates.reserve(defaultGrid.size() + extraMarginCallDates.size());

            for (const auto& d : defaultGrid) {
                obsDates.push_back(d);
                obsDates.push_back(d.AddDays(mporDays));
                callDates.push_back(d);
            }
            for (const auto& d : extraMarginCallDates) {
                REQUIRE(d.IsValid() && d >= valuationDate, "InvalidExposureClockGrid: margin call date precedes valuation date");
                obsDates.push_back(d);
                callDates.push_back(d);
            }

            std::sort(obsDates.begin(), obsDates.end());
            obsDates.erase(std::unique(obsDates.begin(), obsDates.end()), obsDates.end());
            std::sort(callDates.begin(), callDates.end());
            callDates.erase(std::unique(callDates.begin(), callDates.end()), callDates.end());

            ExposureClockGrid_ grid;
            grid.valuationDate_ = valuationDate;
            grid.observationDates_ = std::move(obsDates);
            grid.marginCallDates_ = std::move(callDates);
            grid.defaultGrid_ = defaultGrid;
            grid.closeoutDateIndex_.Resize(defaultGrid.size());
            for (size_t i = 0; i < defaultGrid.size(); ++i) {
                const Date_ closeout = defaultGrid[i].AddDays(mporDays);
                const auto it = std::lower_bound(grid.observationDates_.begin(), grid.observationDates_.end(), closeout);
                REQUIRE(it != grid.observationDates_.end() && *it == closeout, "InvalidExposureClockGrid: missing closeout date");
                grid.closeoutDateIndex_[i] = static_cast<size_t>(it - grid.observationDates_.begin());
            }
            grid.Validate();
            return grid;
        }

        String_ ComputeModelDigest(const GSRModelData_& model) {
            REQUIRE(model.curve_ && model.vol_, "InvalidGSRModelData: missing curve or vol");
            DigestBuilder_ builder;
            builder.AddString("GSR1F");
            HashCurve(*model.curve_, &builder);
            builder.AddDates(model.vol_->gKnotDates_);
            builder.AddDoubles(model.vol_->gValues_);
            builder.AddDates(model.vol_->hKnotDates_);
            builder.AddDoubles(model.vol_->hValues_);
            return "gsr1f:" + builder.Hex();
        }

        String_ ComputeModelDigest(const MultiFactorGSRModelData_& model) {
            REQUIRE(model.curve_ && model.vol_, "InvalidMultiFactorGSRModelData: missing curve or vol");
            DigestBuilder_ builder;
            builder.AddString("GSRMF");
            HashCurve(*model.curve_, &builder);
            builder.AddUInt64(model.vol_->factorNames_.size());
            for (const auto& name : model.vol_->factorNames_)
                builder.AddString(name);
            builder.AddDates(model.vol_->gKnotDates_);
            builder.AddMatrix(model.vol_->gValues_);
            builder.AddDates(model.vol_->hKnotDates_);
            builder.AddMatrix(model.vol_->hValues_);
            builder.AddMatrix(model.vol_->correlations_);
            return "gsrmf:" + builder.Hex();
        }
    } // namespace Xva
} // namespace Dal
