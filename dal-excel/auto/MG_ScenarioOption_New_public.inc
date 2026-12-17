

extern "C" __declspec(dllexport) OPER_* xl_ScenarioOption_New
    (const OPER_* xl_optionId, const OPER_* xl_currency, const OPER_* xl_contract, const OPER_* xl_model)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("ScenarioOption_New");        
        argName = "optionId (input #1)";
        const String_ optionId = Excel::ToString(xl_optionId);
        argName = "currency (input #2)";
        const String_ currency = Excel::ToString(xl_currency);
        argName = "contract (input #3)";
        const Handle_<StorableEquityVanilla_> contract = Excel::ToHandle<StorableEquityVanilla_>(_env, xl_contract);
        argName = "model (input #4)";
        const Handle_<ModelData_> model = Excel::ToHandle<ModelData_>(_env, xl_model);
        argName = 0;
		Handle_<StorableScenarioOption_> option;
        ScenarioOption_New(optionId, currency, contract, model, &option);
        Excel::Retval_ retval;
        retval.Load(_env, option);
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

struct XlRegister_ScenarioOption_New_
{
    XlRegister_ScenarioOption_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Unique trade identifier");
        argHelp.push_back("Reporting currency of the trade");
        argHelp.push_back("Single exercise date contract");
        argHelp.push_back("Black-Scholes model");
        Excel::Register("Base", "xl_ScenarioOption_New", "SCENARIOOPTION.NEW", "Identify a European equity option for portfolio shocks", "QQQQQ", "optionId,currency,contract,model", argHelp, false);
    }
};
static XlRegister_ScenarioOption_New_ The_ScenarioOption_New_XlRegisterer;
