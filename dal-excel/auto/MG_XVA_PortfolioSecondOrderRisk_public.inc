

extern "C" __declspec(dllexport) OPER_* xl_XVA_PortfolioSecondOrderRisk
    (const OPER_* xl_model, const OPER_* xl_trades, const OPER_* xl_observationDates, const OPER_* xl_settings, const OPER_* xl_secondOrderSettings)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_PortfolioSecondOrderRisk");        
        argName = "model (input #1)";
        const Handle_<ModelData_> model = Excel::ToHandle<ModelData_>(_env, xl_model);
        argName = "trades (input #2)";
        const Vector_<Handle_<Storable_>> trades = Excel::ToHandleBaseVector(_env, xl_trades);
        argName = "observationDates (input #3)";
        const Vector_<Date_> observationDates = Excel::ToDateVector(xl_observationDates);
        argName = "settings (input #4)";
        const Matrix_<Cell_> settings = Excel::ToCellMatrix(xl_settings, true);
        argName = "secondOrderSettings (input #5)";
        const Matrix_<Cell_> secondOrderSettings = Excel::ToCellMatrix(xl_secondOrderSettings, true);
        argName = 0;
		Handle_<StorableXvaSecondOrderRiskResult_> result;
        XVA_PortfolioSecondOrderRisk(model, trades, observationDates, settings, secondOrderSettings, &result);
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

struct XlRegister_XVA_PortfolioSecondOrderRisk_
{
    XlRegister_XVA_PortfolioSecondOrderRisk_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Single- or multi-factor GSR model");
        argHelp.push_back("XVA trade handles");
        argHelp.push_back("Observation grid dates");
        argHelp.push_back("Key/value xVA configuration rows");
        argHelp.push_back("Key/value rows: smoothEpsilon, csaSmoothEpsilon, computeDva, verifyWithFiniteDiff, fdBump");
        Excel::Register("Base", "xl_XVA_PortfolioSecondOrderRisk", "XVA.PORTFOLIOSECONDORDERRISK", "Compute 2nd-order Forward-over-Reverse cross-Gamma via BuildTangentGraph", "QQQQQQ", "model,trades,observationDates,[settings],[secondOrderSettings]", argHelp, false);
    }
};
static XlRegister_XVA_PortfolioSecondOrderRisk_ The_XVA_PortfolioSecondOrderRisk_XlRegisterer;
