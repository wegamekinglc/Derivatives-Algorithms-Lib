#pragma once

#include <dal/curve/xccyrfr.hpp>
#include <dal/math/aad/recording.hpp>

namespace Dal {
    struct XccyRfrCalibrationSpec_ {
        DateTime_ valuation_;
        double fxSpot_ = 0.;
        Vector_<std::pair<XccyCashCollateral_, Handle_<DiscountCurve_>>> domesticDiscounts_;
        std::map<String_, Handle_<DiscountCurve_>> projections_;
        Vector_<XccyRfrSwap_> instruments_;
        Handle_<MarketFixingSnapshot_> fixings_;
        double lowerForward_ = -.5, upperForward_ = .5;
    };

    class XccyRfrRecordedMarket_ {
        struct Data_;
        std::shared_ptr<const Data_> data_;
        explicit XccyRfrRecordedMarket_(std::shared_ptr<const Data_> data) : data_(std::move(data)) {}
        friend class XccyRfrCalibrationResult_;

    public:
        [[nodiscard]] const XccyRfrMarket_<AAD::Number_>& Market() const&;
        const XccyRfrMarket_<AAD::Number_>& Market() const&& = delete;
    };

    class XccyRfrCalibrationResult_ {
        struct Data_;
        std::shared_ptr<const Data_> data_;
        explicit XccyRfrCalibrationResult_(std::shared_ptr<const Data_> data) : data_(std::move(data)) {}
        friend class PreparedXccyRfrCalibration_;

    public:
        [[nodiscard]] XccyRfrRecordedMarket_ Record(AAD::RecordingScope_* recording, const Vector_<AAD::Number_>& quotes) const;
        [[nodiscard]] const Vector_<Date_>& Pillars() const;
        [[nodiscard]] const Vector_<>& Forwards() const;
        [[nodiscard]] const Vector_<>& Quotes() const;
        [[nodiscard]] const Vector_<>& ModelSpreads() const;
        [[nodiscard]] const XccyRfrMarket_<>& Market() const&;
        const XccyRfrMarket_<>& Market() const&& = delete;
    };

    class PreparedXccyRfrCalibration_ {
        struct Data_;
        std::shared_ptr<const Data_> data_;

    public:
        explicit PreparedXccyRfrCalibration_(const XccyRfrCalibrationSpec_& spec);
        [[nodiscard]] XccyRfrCalibrationResult_ Fit() const;
        [[nodiscard]] XccyRfrCalibrationResult_ Fit(const Vector_<>& quotes) const;
    };
} // namespace Dal
