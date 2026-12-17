

extern "C" __declspec(dllexport) OPER_* xl_ScenarioPortfolio_New
    (const OPER_* xl_market, const OPER_* xl_trades)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("ScenarioPortfolio_New");        
        argName = "market (input #1)";
        const Handle_<StorableRatePricingMarket_> market = Excel::ToHandle<StorableRatePricingMarket_>(_env, xl_market);
        argName = "trades (input #2)";
        const Vector_<Handle_<Storable_>> trades = Excel::ToHandleBaseVector(_env, xl_trades);
        argName = 0;
		Handle_<StorableScenarioPortfolio_> portfolio;
        ScenarioPortfolio_New(market, trades, &portfolio);
        Excel::Retval_ retval;
        retval.Load(_env, portfolio);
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

struct XlRegister_ScenarioPortfolio_New_
{
    XlRegister_ScenarioPortfolio_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Market with valuation time, discount components and fixings");
        argHelp.push_back("IRS trades and scenario options");
        Excel::Register("Base", "xl_ScenarioPortfolio_New", "SCENARIOPORTFOLIO.NEW", "Capture the base market and portfolio for repeated stress tests", "QQQ", "market,trades", argHelp, false);
    }
};
static XlRegister_ScenarioPortfolio_New_ The_ScenarioPortfolio_New_XlRegisterer;
