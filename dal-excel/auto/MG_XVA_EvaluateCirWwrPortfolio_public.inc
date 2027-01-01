

extern "C" __declspec(dllexport) OPER_* xl_XVA_EvaluateCirWwrPortfolio
    (const OPER_* xl_model, const OPER_* xl_trades, const OPER_* xl_observationDates, const OPER_* xl_cirSettings, const OPER_* xl_settings)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_EvaluateCirWwrPortfolio");        
        argName = "model (input #1)";
        const Handle_<ModelData_> model = Excel::ToHandle<ModelData_>(_env, xl_model);
        argName = "trades (input #2)";
        const Vector_<Handle_<Storable_>> trades = Excel::ToHandleBaseVector(_env, xl_trades);
        argName = "observationDates (input #3)";
        const Vector_<Date_> observationDates = Excel::ToDateVector(xl_observationDates);
        argName = "cirSettings (input #4)";
        const Matrix_<Cell_> cirSettings = Excel::ToCellMatrix(xl_cirSettings, true);
        argName = "settings (input #5)";
        const Matrix_<Cell_> settings = Excel::ToCellMatrix(xl_settings, true);
        argName = 0;
		Handle_<StorableXvaPortfolioResult_> result;
        XVA_EvaluateCirWwrPortfolio(model, trades, observationDates, cirSettings, settings, &result);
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

struct XlRegister_XVA_EvaluateCirWwrPortfolio_
{
    XlRegister_XVA_EvaluateCirWwrPortfolio_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Single- or multi-factor GSR model");
        argHelp.push_back("XVA trade handles");
        argHelp.push_back("Observation grid dates starting on valuation date");
        argHelp.push_back("Key/value rows: y0, kappa, theta, xi, rhoMkt0, recovery, maxStepYears, calibrateEmpirical");
        argHelp.push_back("Key/value xVA configuration rows");
        Excel::Register("Base", "xl_XVA_EvaluateCirWwrPortfolio", "XVA.EVALUATECIRWWRPORTFOLIO", "Evaluate portfolio xVA under stochastic CIR++ wrong-way-risk credit dynamics", "QQQQQQ", "model,trades,observationDates,[cirSettings],[settings]", argHelp, false);
    }
};
static XlRegister_XVA_EvaluateCirWwrPortfolio_ The_XVA_EvaluateCirWwrPortfolio_XlRegisterer;
