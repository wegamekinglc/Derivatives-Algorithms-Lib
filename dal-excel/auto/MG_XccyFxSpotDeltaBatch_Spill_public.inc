

extern "C" __declspec(dllexport) OPER_* xl_XccyFxSpotDeltaBatch_Spill
    (const OPER_* xl_trades, const OPER_* xl_market)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XccyFxSpotDeltaBatch_Spill");        
        argName = "trades (input #1)";
        const Vector_<Handle_<Storable_>> trades = Excel::ToHandleBaseVector_orXccyFxSpotDelta(_env, xl_trades, true);
        argName = "market (input #2)";
        const Handle_<StorableRatePricingMarket_> market = Excel::ToHandle<StorableRatePricingMarket_>(_env, xl_market);
        argName = 0;
		Matrix_<Cell_> spill;
        XccyFxSpotDeltaBatch_Spill(trades, market, &spill);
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

struct XlRegister_XccyFxSpotDeltaBatch_Spill_
{
    XlRegister_XccyFxSpotDeltaBatch_Spill_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Row or column of rate trade handles followed by any trailing blanks. A blank selection produces the header only.");
        argHelp.push_back("Required shared rate pricing market with a domestic-per-foreign FX spot");
        Excel::Register("Base", "xl_XccyFxSpotDeltaBatch_Spill", "XCCYFXSPOTDELTABATCH.SPILL", "Fixed-curve FX spot deltas of cross-currency rate trades in input order", "QQQ", "trades,market", argHelp, false);
    }
};
static XlRegister_XccyFxSpotDeltaBatch_Spill_ The_XccyFxSpotDeltaBatch_Spill_XlRegisterer;
