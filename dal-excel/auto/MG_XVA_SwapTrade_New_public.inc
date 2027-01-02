

extern "C" __declspec(dllexport) OPER_* xl_XVA_SwapTrade_New
    (const OPER_* xl_tradeId, const OPER_* xl_nettingSetId, const OPER_* xl_startDate, const OPER_* xl_numPeriods, const OPER_* xl_periodDays, const OPER_* xl_notional, const OPER_* xl_fixedRate, const OPER_* xl_payFixed)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_SwapTrade_New");        
        argName = "tradeId (input #1)";
        const String_ tradeId = Excel::ToString(xl_tradeId);
        argName = "nettingSetId (input #2)";
        const String_ nettingSetId = Excel::ToString(xl_nettingSetId);
        argName = "startDate (input #3)";
        const Date_ startDate = Excel::ToDate(xl_startDate);
        argName = "numPeriods (input #4)";
        const int numPeriods = Excel::ToInt(xl_numPeriods);
        argName = "periodDays (input #5)";
        const int periodDays = Excel::ToInt(xl_periodDays);
        argName = "notional (input #6)";
        const double notional = Excel::ToDouble(xl_notional);
        argName = "fixedRate (input #7)";
        const double fixedRate = Excel::ToDouble(xl_fixedRate);
        argName = "payFixed (input #8)";
        const bool payFixed = Excel::ToBool(xl_payFixed);
        argName = 0;
		Handle_<StorableXvaTrade_> trade;
        XVA_SwapTrade_New(tradeId, nettingSetId, startDate, numPeriods, periodDays, notional, fixedRate, payFixed, &trade);
        Excel::Retval_ retval;
        retval.Load(_env, trade);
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

struct XlRegister_XVA_SwapTrade_New_
{
    XlRegister_XVA_SwapTrade_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Unique trade identifier");
        argHelp.push_back("Netting set identifier");
        argHelp.push_back("First accrual start date");
        argHelp.push_back("Number of accrual periods");
        argHelp.push_back("Days per accrual period (e.g. 180 or 365)");
        argHelp.push_back("Notional amount");
        argHelp.push_back("Fixed coupon rate (decimal)");
        argHelp.push_back("True to pay fixed and receive floating, false to receive fixed");
        Excel::Register("Base", "xl_XVA_SwapTrade_New", "XVA.SWAPTRADE.NEW", "Create a vanilla interest-rate swap trade for xVA portfolio simulation", "QQQQQQQQQ", "tradeId,nettingSetId,startDate,numPeriods,periodDays,notional,fixedRate,payFixed", argHelp, false);
    }
};
static XlRegister_XVA_SwapTrade_New_ The_XVA_SwapTrade_New_XlRegisterer;
