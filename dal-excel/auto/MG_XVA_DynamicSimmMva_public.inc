

extern "C" __declspec(dllexport) OPER_* xl_XVA_DynamicSimmMva
    (const OPER_* xl_model, const OPER_* xl_trades, const OPER_* xl_observationDates, const OPER_* xl_simmSettings, const OPER_* xl_settings)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_DynamicSimmMva");        
        argName = "model (input #1)";
        const Handle_<ModelData_> model = Excel::ToHandle<ModelData_>(_env, xl_model);
        argName = "trades (input #2)";
        const Vector_<Handle_<Storable_>> trades = Excel::ToHandleBaseVector(_env, xl_trades);
        argName = "observationDates (input #3)";
        const Vector_<Date_> observationDates = Excel::ToDateVector(xl_observationDates);
        argName = "simmSettings (input #4)";
        const Matrix_<Cell_> simmSettings = Excel::ToCellMatrix(xl_simmSettings, true);
        argName = "settings (input #5)";
        const Matrix_<Cell_> settings = Excel::ToCellMatrix(xl_settings, true);
        argName = 0;
		Matrix_<Cell_> result;
        XVA_DynamicSimmMva(model, trades, observationDates, simmSettings, settings, &result);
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

struct XlRegister_XVA_DynamicSimmMva_
{
    XlRegister_XVA_DynamicSimmMva_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Single- or multi-factor GSR model");
        argHelp.push_back("XVA trade handles");
        argHelp.push_back("Observation grid dates");
        argHelp.push_back("Key/value rows: mode, imFundingSpread, imThreshold, riskWeightScale, bilateralIm");
        argHelp.push_back("Key/value xVA configuration rows");
        Excel::Register("Base", "xl_XVA_DynamicSimmMva", "XVA.DYNAMICSIMMMVA", "Evaluate pathwise dynamic ISDA SIMM v2.6 initial margin and MVA", "QQQQQQ", "model,trades,observationDates,[simmSettings],[settings]", argHelp, false);
    }
};
static XlRegister_XVA_DynamicSimmMva_ The_XVA_DynamicSimmMva_XlRegisterer;
