

extern "C" __declspec(dllexport) OPER_* xl_ExplainIrsCashflows_Spill
    (const OPER_* xl_trade, const OPER_* xl_market)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("ExplainIrsCashflows_Spill");        
        argName = "trade (input #1)";
        const Handle_<StorableRateTradeDefinition_> trade = Excel::ToHandle<StorableRateTradeDefinition_>(_env, xl_trade);
        argName = "market (input #2)";
        const Handle_<StorableRatePricingMarket_> market = Excel::ToHandle<StorableRatePricingMarket_>(_env, xl_market);
        argName = 0;
		Matrix_<Cell_> spill;
        ExplainIrsCashflows_Spill(trade, market, &spill);
        Excel::Retval_ retval;
        retval.Load(spill);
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

struct XlRegister_ExplainIrsCashflows_Spill_
{
    XlRegister_ExplainIrsCashflows_Spill_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("IRS handle from RATEFIXEDFLOATTRADE.NEW or RATEIRSTRADE.WITHSCHEDULE");
        argHelp.push_back("Pricing market from RATEPRICINGMARKET.NEW");
        Excel::Register("Base", "xl_ExplainIrsCashflows_Spill", "EXPLAINIRSCASHFLOWS.SPILL", "Explain signed IRS cash flows and present values by coupon in trade currency", "QQQ", "trade,market", argHelp, false);
    }
};
static XlRegister_ExplainIrsCashflows_Spill_ The_ExplainIrsCashflows_Spill_XlRegisterer;
