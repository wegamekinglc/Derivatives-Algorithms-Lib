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

        Json_ ArchiveJson(const XccyRfrSwap_& trade) {
            REQUIRE(!trade.domestic_.boundaries_.empty(), "Missing RFR contract start");
            // The source includes settled payments and is independent of the valuation snapshot.
            const XccyRfrInternal::Plan_ plan(trade, DateTime_(trade.domestic_.boundaries_.front()), MarketFixingSnapshot_());
            const auto source = [&](const auto& p) { return Obj({{"date", Str(Date::ToString(p.date_))}, {"event", Str(Statement(plan, p))}}); };
            return Obj({{"rule", Str("dal.xccy-rfr/1")},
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
        }

        Vector_<Date_> Dates(const Json_& j, const char* key) {
            const auto& dates = Field(j, key);
            CheckArray(dates, key);
            Vector_<Date_> result;
            for (const auto& d : dates.array_)
                result.push_back(ParseDate(ReadString(d, key), "InvalidCalibrationArchive", key));
            return result;
        }

        XccyRfrLeg_ ReadLeg(const Json_& j, const String_& path) {
            Fields(j, path, {"currency", "notional", "index", "hour", "minute", "basis", "calendar", "boundaries", "payment_lag"});
            const auto text = [&](const char* key) { return ReadString(Field(j, key), path + "/" + key); };
            const auto integer = [&](const char* key) {
                const double n = ReadNumber(Field(j, key), path + "/" + key);
                REQUIRE(n >= 0. && n <= INT_MAX && std::trunc(n) == n, "Expected nonnegative integer at " + path + "/" + key);
                return static_cast<int>(n);
            };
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
        Fields(j, "",
               {"rule", "collateral_currency", "agreement", "domestic", "foreign", "spread", "spread_on_foreign", "pay_spread", "initial_exchange",
                "final_exchange", "source"});
        REQUIRE(Bytes(ReadString(Field(j, "rule"), "/rule")) == "dal.xccy-rfr/1", "Unsupported RFR swap rule");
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
        REQUIRE(Jcs(j) == Jcs(ArchiveJson(trade)), "Expected canonical RFR terms and matching script cashflows");
        return trade;
    }
} // namespace Dal::Script
