

extern "C" __declspec(dllexport) OPER_* xl_RevaluePortfolio
    (const OPER_* xl_portfolio, const OPER_* xl_shifts)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("RevaluePortfolio");        
        argName = "portfolio (input #1)";
        const Handle_<StorableScenarioPortfolio_> portfolio = Excel::ToHandle<StorableScenarioPortfolio_>(_env, xl_portfolio);
        argName = "shifts (input #2)";
        const Vector_<Handle_<Storable_>> shifts = Excel::ToHandleBaseVector(_env, xl_shifts, true);
        argName = 0;
		Handle_<StorableScenarioReport_> report;
        RevaluePortfolio(portfolio, shifts, &report);
        Excel::Retval_ retval;
        retval.Load(_env, report);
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

struct XlRegister_RevaluePortfolio_
{
    XlRegister_RevaluePortfolio_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Base portfolio");
        argHelp.push_back("Spot and log discount shifts in application order");
        Excel::Register("Base", "xl_RevaluePortfolio", "DA.REVALUEPORTFOLIO", "Reprice the portfolio after ordered market shocks", "QQQ", "portfolio,[shifts]", argHelp, false);
    }
};
static XlRegister_RevaluePortfolio_ The_RevaluePortfolio_XlRegisterer;
