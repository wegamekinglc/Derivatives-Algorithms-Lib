

extern "C" __declspec(dllexport) OPER_* xl_XVA_EvaluateCorrelatedBilateral
    (const OPER_* xl_model, const OPER_* xl_trades, const OPER_* xl_observationDates, const OPER_* xl_commonShockFraction, const OPER_* xl_convention, const OPER_* xl_settings)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_EvaluateCorrelatedBilateral");        
        argName = "model (input #1)";
        const Handle_<ModelData_> model = Excel::ToHandle<ModelData_>(_env, xl_model);
        argName = "trades (input #2)";
        const Vector_<Handle_<Storable_>> trades = Excel::ToHandleBaseVector(_env, xl_trades);
        argName = "observationDates (input #3)";
        const Vector_<Date_> observationDates = Excel::ToDateVector(xl_observationDates);
        argName = "commonShockFraction (input #4)";
        const double commonShockFraction = Excel::ToDouble(xl_commonShockFraction);
        argName = "convention (input #5)";
        const String_ convention = Excel::ToString(xl_convention, true);
        argName = "settings (input #6)";
        const Matrix_<Cell_> settings = Excel::ToCellMatrix(xl_settings, true);
        argName = 0;
		Matrix_<Cell_> result;
        XVA_EvaluateCorrelatedBilateral(model, trades, observationDates, commonShockFraction, convention, settings, &result);
        Excel::Retval_ retval;
        retval.Load(result);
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

struct XlRegister_XVA_EvaluateCorrelatedBilateral_
{
    XlRegister_XVA_EvaluateCorrelatedBilateral_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Single- or multi-factor GSR model");
        argHelp.push_back("XVA trade handles");
        argHelp.push_back("Observation grid dates");
        argHelp.push_back("Common-shock coupling fraction in [0, 1]");
        argHelp.push_back("Simultaneous default rule: Proportional (default when omitted), CounterpartyFirst, OwnFirst, or NoCloseoutLoss");
        argHelp.push_back("Key/value xVA configuration rows");
        Excel::Register("Base", "xl_XVA_EvaluateCorrelatedBilateral", "XVA.EVALUATECORRELATEDBILATERAL", "Evaluate Marshall-Olkin correlated common-shock bilateral CVA and DVA", "QQQQQQQ", "model,trades,observationDates,commonShockFraction,[convention],[settings]", argHelp, false);
    }
};
static XlRegister_XVA_EvaluateCorrelatedBilateral_ The_XVA_EvaluateCorrelatedBilateral_XlRegisterer;
