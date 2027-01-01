

extern "C" __declspec(dllexport) OPER_* xl_XVA_EvaluatePortfolio
    (const OPER_* xl_model, const OPER_* xl_trades, const OPER_* xl_observationDates, const OPER_* xl_settings)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_EvaluatePortfolio");        
        argName = "model (input #1)";
        const Handle_<ModelData_> model = Excel::ToHandle<ModelData_>(_env, xl_model);
        argName = "trades (input #2)";
        const Vector_<Handle_<Storable_>> trades = Excel::ToHandleBaseVector(_env, xl_trades);
        argName = "observationDates (input #3)";
        const Vector_<Date_> observationDates = Excel::ToDateVector(xl_observationDates);
        argName = "settings (input #4)";
        const Matrix_<Cell_> settings = Excel::ToCellMatrix(xl_settings, true);
        argName = 0;
		Handle_<StorableXvaPortfolioResult_> result;
        XVA_EvaluatePortfolio(model, trades, observationDates, settings, &result);
        Excel::Retval_ retval;
        retval.Load(_env, result);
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

struct XlRegister_XVA_EvaluatePortfolio_
{
    XlRegister_XVA_EvaluatePortfolio_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Single- or multi-factor GSR model");
        argHelp.push_back("XVA trade handles");
        argHelp.push_back("Observation grid dates starting on valuation date");
        argHelp.push_back("Key/value rows: paths, seed, rsg, cptyHazard, cptyRecovery, ownHazard, ownRecovery, csaNettingSet, csaThreshold, csaMta, mporDays");
        Excel::Register("Base", "xl_XVA_EvaluatePortfolio", "XVA.EVALUATEPORTFOLIO", "Evaluate portfolio EE, ENE, PFE, CVA, and DVA under a GSR model", "QQQQQ", "model,trades,observationDates,[settings]", argHelp, false);
    }
};
static XlRegister_XVA_EvaluatePortfolio_ The_XVA_EvaluatePortfolio_XlRegisterer;
