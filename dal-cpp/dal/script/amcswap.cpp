#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>

#include <dal/platform/platform.hpp>
#include <dal/currency/currencydata.hpp>
#include <dal/protocol/conventions.hpp>
#include <dal/protocol/couponrate.hpp>
#include <dal/script/amcswap.hpp>
#include <dal/time/dateutils.hpp>

namespace Dal::Script {
    namespace {
        String_ TemplateSource(size_t row) { return "; row=" + String_(std::to_string(row)); }

        Date_ SwapDate(const String_& text) {
            const auto date = Date::FromString(text);
            REQUIRE2(date.IsValid() && Date::ToString(date) == text, "expected an ISO YYYY-MM-DD date", ScriptError_);
            return date;
        }

        String_ AccrualText(const SchedulePeriod_& period, const DayBasis_& basis) {
            std::ostringstream out;
            out.imbue(std::locale::classic());
            out << std::fixed << std::setprecision(std::numeric_limits<double>::max_digits10)
                << basis(period.accrualStart_, period.accrualEnd_, period.dayCountContext_.get());
            return String_(out.str());
        }

        Vector_<SchedulePeriod_>
        SwapPeriods(const AmcSwapTemplate_& spec, const RateLegConvention_& convention, int fixingLag, const Holidays_& fixingHolidays) {
            return MakeSchedulePeriods(spec.start_, spec.maturity_, convention.paymentFrequency_, convention.accrualHolidays_, fixingLag,
                                       fixingHolidays, convention.paymentLag_, convention.paymentHolidays_, DateGeneration_("Forward"),
                                       convention.businessDayConvention_, convention.paymentConvention_, convention.endOfMonth_);
        }
    } // namespace

    std::optional<AmcSwapTemplate_> ParseAmcSwapTemplate(const String_& text, size_t sourceRow) {
        std::istringstream input(std::string(text.data(), text.size()));
        std::string keyword, currency, start, maturity, direction, notional, strike, extra;
        input >> keyword;
        if (String_(keyword) != "SWAP")
            return std::nullopt;
        const auto context = TemplateSource(sourceRow);
        REQUIRE2((input >> currency >> start >> maturity >> direction >> notional >> strike) && !(input >> extra),
                 "InvalidAmcSwap: expected SWAP currency start maturity PAYER|RECEIVER notional fixed_rate" + context, ScriptError_);
        REQUIRE2(String_(direction) == "PAYER" || String_(direction) == "RECEIVER", "InvalidAmcSwap: expected PAYER or RECEIVER" + context,
                 ScriptError_);
        try {
            const auto begin = SwapDate(String_(start)), end = SwapDate(String_(maturity));
            REQUIRE2(begin < end, "expected increasing swap dates", ScriptError_);
            return AmcSwapTemplate_{Ccy_(String_(currency)), begin, end, String_(direction) == "PAYER", String_(notional), String_(strike), sourceRow};
        } catch (const Exception_& error) {
            THROW2("InvalidAmcSwap: " + String_(error.what()) + context, ScriptError_);
        }
    }

    Vector_<std::pair<Date_, String_>> AmcSwapCouponRows(const String_& stream, const AmcSwapTemplate_& spec) {
        const auto& fixed = Ccy::Conventions::SwapFixedLeg()(spec.currency_);
        const auto& floating = Ccy::Conventions::SwapFloatLeg()(spec.currency_);
        const auto& index = Ccy::Conventions::SwapFloatIndex()(spec.currency_);
        const auto& floatingIndex = Ccy::Conventions::LiborIndex()(spec.currency_);
        const auto fixedPeriods = SwapPeriods(spec, fixed, 0, Holidays::None());
        const auto floatingPeriods = SwapPeriods(spec, floating, floatingIndex.fixingLag_, floatingIndex.fixingHolidays_);
        Vector_<std::pair<Date_, String_>> rows;
        rows.reserve(fixedPeriods.size() + floatingPeriods.size());
        const auto amount = stream + " PAYS (" + spec.notional_ + ") * ";
        for (const auto& period : fixedPeriods)
            rows.emplace_back(period.paymentDate_, amount + (spec.payFixed_ ? "-" : "") + AccrualText(period, fixed.dayBasis_) + " * (" + spec.strike_ + ")");
        for (const auto& period : floatingPeriods) {
            REQUIRE2(!period.isStub_ && Date::NominalMaturity(period.accrualStart_, index.Period(), spec.currency_) == period.accrualEnd_,
                     "UnsupportedAmcSwap: floating accrual period must match the model's index tenor; use explicit coupon rows" +
                         TemplateSource(spec.sourceRow_),
                     ScriptError_);
            const String_ fixing = "FIX(IR[" + String_(spec.currency_.String()) + "," + String_(index.String()) + "," +
                                   Date::ToString(period.accrualStart_) + "])";
            rows.emplace_back(period.fixingDate_, amount + (spec.payFixed_ ? "" : "-") + AccrualText(period, floating.dayBasis_) + " * " + fixing +
                                                      " ON " + Date::ToString(period.paymentDate_));
        }
        return rows;
    }
} // namespace Dal::Script
