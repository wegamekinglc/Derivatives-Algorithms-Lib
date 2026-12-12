

extern "C" __declspec(dllexport) OPER_* xl_RateIrsTrade_WithSchedule
    (const OPER_* xl_trade, const OPER_* xl_generation, const OPER_* xl_endOfMonth, const OPER_* xl_paymentLag)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("RateIrsTrade_WithSchedule");        
        argName = "trade (input #1)";
        const Handle_<StorableRateTradeDefinition_> trade = Excel::ToHandle<StorableRateTradeDefinition_>(_env, xl_trade);
        argName = "generation (input #2)";
        const String_ generation = Excel::ToString(xl_generation);
        argName = "endOfMonth (input #3)";
        const bool endOfMonth = Excel::ToBool(xl_endOfMonth);
        argName = "paymentLag (input #4)";
        const int paymentLag = Excel::ToInt(xl_paymentLag);
        argName = 0;
		Handle_<StorableRateTradeDefinition_> scheduled;
        RateIrsTrade_WithSchedule(trade, generation, endOfMonth, paymentLag, &scheduled);
        Excel::Retval_ retval;
        retval.Load(_env, scheduled);
        return retval.ToXloper();
    }
    catch (std::exception& e)
    {
        return Excel::Error(e.what(), argName);
    }
    catch (...)
    {
        return Excel::Error("Unknown error", argName);
    }
}

struct XlRegister_RateIrsTrade_WithSchedule_
{
    XlRegister_RateIrsTrade_WithSchedule_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("IRS handle from RATEFIXEDFLOATTRADE.NEW");
        argHelp.push_back("Forward from start or Backward from maturity");
        argHelp.push_back("Preserve a month-end anchor");
        argHelp.push_back("Payment lag in business days");
        Excel::Register("Base", "xl_RateIrsTrade_WithSchedule", "RATEIRSTRADE.WITHSCHEDULE", "Copy an IRS trade with explicit schedule settings on both legs", "QQQQQ", "trade,generation,endOfMonth,paymentLag", argHelp, false);
    }
};
static XlRegister_RateIrsTrade_WithSchedule_ The_RateIrsTrade_WithSchedule_XlRegisterer;
