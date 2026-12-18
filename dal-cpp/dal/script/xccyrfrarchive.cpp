#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

#include <climits>
#include <cmath>

#include <dal/curve/compoundedois_internal.hpp>
#include <dal/curve/xccyrfr_internal.hpp>
#include <dal/script/xccyrfr.hpp>

namespace Dal::Script {
    namespace {
        using namespace CalibrationInternal;

        Json_ LegJson(const XccyRfrLeg_& leg) {
            return Obj({{"currency", Str(leg.currency_.String())},
                        {"notional", Num(leg.notional_)},
                        {"index", Str(leg.fixing_.indexName_)},
                        {"hour", Num(leg.fixing_.fixingHour_)},
                        {"minute", Num(leg.fixing_.fixingMinute_)},
                        {"basis", Str(leg.basis_.String())},
                        {"calendar", CompoundedOisInternal::CalendarJson(leg.calendar_)},
                        {"boundaries", Array(leg.boundaries_, [](const Date_& d) { return Str(Date::ToString(d)); })},
                        {"payment_lag", Num(leg.paymentLag_)}});
        }

        bool Extended(const XccyRfrSwap_& trade) {
            const auto ordinary = CompoundedOisObservationMode_::Value_::None;
            return trade.notionalMode_ != XccyNotionalMode_::Value_::FIXED || trade.domestic_.observation_.mode_ != ordinary ||
                   trade.foreign_.observation_.mode_ != ordinary;
        }

        Json_ ArchiveJson(const XccyRfrSwap_& trade) {
            REQUIRE(!trade.domestic_.boundaries_.empty(), "Missing RFR contract start");
            // The source includes settled payments and is independent of the valuation snapshot.
            const XccyRfrInternal::Plan_ plan(trade, DateTime::Minimum(), MarketFixingSnapshot_());
            const auto source = [&](const auto& p) { return Obj({{"date", Str(Date::ToString(p.date_))}, {"event", Str(Statement(plan, p))}}); };
            const bool extended = Extended(trade);
            auto j = Obj({{"rule", Str(extended ? "dal.xccy-rfr/2" : "dal.xccy-rfr/1")},
                          {"collateral_currency", Str(trade.collateral_.Currency().String())},
                          {"agreement", Str(trade.collateral_.Agreement())},
                          {"domestic", LegJson(trade.domestic_)},
                          {"foreign", LegJson(trade.foreign_)},
                          {"spread", Num(trade.spread_)},
                          {"spread_on_foreign", Bool(trade.spreadOnForeignLeg_)},
                          {"pay_spread", Bool(trade.receiveNonSpreadPaySpread_)},
                          {"initial_exchange", Bool(trade.initialNotionalExchange_)},
                          {"final_exchange", Bool(trade.finalNotionalExchange_)},
                          {"source", Array(plan.payments_, source)}});
            if (extended) {
                j.object_.emplace("notional_mode", Str(trade.notionalMode_.String()));
                j.object_.emplace("fx_fixings", Array(trade.fxFixingTimes_, [](const DateTime_& t) {
                                      return Obj({{"date", Str(Date::ToString(t.Date()))}, {"fraction", Num(t.Frac())}});
                                  }));
                j.object_.emplace("domestic_observation", CompoundedOisInternal::ConventionJson(trade.domestic_.observation_));
                j.object_.emplace("foreign_observation", CompoundedOisInternal::ConventionJson(trade.foreign_.observation_));
            }
            return j;
        }

        Vector_<Date_> Dates(const Json_& j, const char* key) {
            const auto& dates = Field(j, key);
            CheckArray(dates, key);
            Vector_<Date_> result;
            for (const auto& d : dates.array_)
                result.push_back(ParseDate(ReadString(d, key), "InvalidCalibrationArchive", key));
            return result;
        }

        Vector_<DateTime_> ReadFxTimes(const Json_& j) {
            const auto& rows = Field(j, "fx_fixings");
            CheckArray(rows, "/fx_fixings");
            Vector_<DateTime_> times;
            for (const auto& row : rows.array_) {
                Fields(row, "/fx_fixings", {"date", "fraction"});
                const auto date = ParseDate(ReadString(Field(row, "date"), "/fx_fixings/date"), "InvalidCalibrationArchive", "/fx_fixings/date");
                times.emplace_back(date, ReadNumber(Field(row, "fraction"), "/fx_fixings/fraction"));
            }
            return times;
        }

        int Integer(const Json_& j, const char* key, const String_& path) {
            const double n = ReadNumber(Field(j, key), path + "/" + key);
            REQUIRE(n >= 0. && n <= INT_MAX && std::trunc(n) == n, "Expected nonnegative integer at " + path + "/" + key);
            return static_cast<int>(n);
        }

        CompoundedOisObservationConvention_ ReadObservation(const Json_& j, const char* key) {
            const auto& v = Field(j, key);
            Fields(v, key, {"mode", "lookback_business_days", "lockout_business_days"});
            return {CompoundedOisObservationMode_(ReadString(Field(v, "mode"), key)), Integer(v, "lookback_business_days", key),
                    Integer(v, "lockout_business_days", key)};
        }

        XccyRfrLeg_ ReadLeg(const Json_& j, const String_& path) {
            Fields(j, path, {"currency", "notional", "index", "hour", "minute", "basis", "calendar", "boundaries", "payment_lag"});
            const auto text = [&](const char* key) { return ReadString(Field(j, key), path + "/" + key); };
            const auto integer = [&](const char* key) { return Integer(j, key, path); };
            const auto& calendar = Field(j, "calendar");
            Fields(calendar, path + "/calendar", {"id", "holidays", "work_weekends"});
            return {Ccy_(text("currency")),
                    ReadNumber(Field(j, "notional"), path + "/notional"),
                    {text("index"), integer("hour"), integer("minute")},
                    DayBasis_(text("basis")),
                    {ReadString(Field(calendar, "id"), path + "/calendar/id"), Dates(calendar, "holidays"), Dates(calendar, "work_weekends")},
                    Dates(j, "boundaries"),
                    integer("payment_lag")};
        }
    } // namespace

    String_ DumpXccyRfrScriptJson(const XccyRfrSwap_& trade) { return String_(Jcs(ArchiveJson(trade))); }

    XccyRfrSwap_ LoadXccyRfrScriptJson(const String_& json) {
        const auto j = Parse(json);
        REQUIRE(j.object_.count("rule"), "Missing RFR swap rule");
        const auto rule = Bytes(ReadString(Field(j, "rule"), "/rule"));
        REQUIRE(rule == "dal.xccy-rfr/1" || rule == "dal.xccy-rfr/2", "Unsupported RFR swap rule");
        if (rule == "dal.xccy-rfr/1")
            Fields(j, "",
                   {"rule", "collateral_currency", "agreement", "domestic", "foreign", "spread", "spread_on_foreign", "pay_spread",
                    "initial_exchange", "final_exchange", "source"});
        else
            Fields(j, "",
                   {"rule", "collateral_currency", "agreement", "domestic", "foreign", "spread", "spread_on_foreign", "pay_spread",
                    "initial_exchange", "final_exchange", "source", "domestic_observation", "foreign_observation", "notional_mode", "fx_fixings"});
        const auto flag = [&](const char* key) { return ReadBool(Field(j, key), key); };
        const Ccy_ currency(ReadString(Field(j, "collateral_currency"), "/collateral_currency"));
        XccyRfrSwap_ trade{XccyCashCollateral_::FromRoute(currency, ReadString(Field(j, "agreement"), "/agreement")),
                           ReadLeg(Field(j, "domestic"), "/domestic"),
                           ReadLeg(Field(j, "foreign"), "/foreign"),
                           ReadNumber(Field(j, "spread"), "/spread"),
                           flag("spread_on_foreign"),
                           flag("pay_spread"),
                           flag("initial_exchange"),
                           flag("final_exchange")};
        if (rule == "dal.xccy-rfr/2") {
            trade.notionalMode_ = XccyNotionalMode_(ReadString(Field(j, "notional_mode"), "/notional_mode"));
            trade.fxFixingTimes_ = ReadFxTimes(j);
            trade.domestic_.observation_ = ReadObservation(j, "domestic_observation");
            trade.foreign_.observation_ = ReadObservation(j, "foreign_observation");
        }
        REQUIRE(Jcs(j) == Jcs(ArchiveJson(trade)), "Expected canonical RFR terms and matching script cashflows");
        return trade;
    }
} // namespace Dal::Script
