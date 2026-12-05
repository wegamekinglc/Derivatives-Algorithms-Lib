

extern "C" __declspec(dllexport) OPER_* xl_XccyFxSpotDelta_Spill
    (const OPER_* xl_trade, const OPER_* xl_market)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XccyFxSpotDelta_Spill");        
        argName = "trade (input #1)";
        const Handle_<StorableRateTradeDefinition_> trade = Excel::ToHandle<StorableRateTradeDefinition_>(_env, xl_trade);
        argName = "market (input #2)";
        const Handle_<StorableRatePricingMarket_> market = Excel::ToHandle<StorableRatePricingMarket_>(_env, xl_market);
        argName = 0;
		Matrix_<Cell_> spill;
        XccyFxSpotDelta_Spill(trade, market, &spill);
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

struct XlRegister_XccyFxSpotDelta_Spill_
{
    XlRegister_XccyFxSpotDelta_Spill_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Rate trade handle created with RATEXCCYTRADE.NEW");
        argHelp.push_back("Shared rate pricing market with a domestic-per-foreign FX spot");
        Excel::Register("Base", "xl_XccyFxSpotDelta_Spill", "XCCYFXSPOTDELTA.SPILL", "Fixed-curve FX spot delta of a cross-currency rate trade", "QQQ", "trade,market", argHelp, false);
    }
};
static XlRegister_XccyFxSpotDelta_Spill_ The_XccyFxSpotDelta_Spill_XlRegisterer;
