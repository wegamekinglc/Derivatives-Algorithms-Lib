

extern "C" __declspec(dllexport) OPER_* xl_PricingRequest_New
    (const OPER_* xl_contract, const OPER_* xl_model, const OPER_* xl_evaluationDate, const OPER_* xl_riskOrder, const OPER_* xl_paths, const OPER_* xl_pde)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("PricingRequest_New");        
        argName = "contract (input #1)";
        const Handle_<Storable_> contract = Excel::ToHandle<Storable_>(_env, xl_contract);
        argName = "model (input #2)";
        const Handle_<ModelData_> model = Excel::ToHandle<ModelData_>(_env, xl_model);
        argName = "evaluationDate (input #3)";
        const Date_ evaluationDate = Excel::ToDate(xl_evaluationDate);
        argName = "riskOrder (input #4)";
        const Cell_ riskOrder = Excel::ToCell(xl_riskOrder, true);
        argName = "paths (input #5)";
        const Cell_ paths = Excel::ToCell(xl_paths, true);
        argName = "pde (input #6)";
        const Handle_<StorableEarlyExercisePdeSettings_> pde = Excel::ToHandle<StorableEarlyExercisePdeSettings_>(_env, xl_pde, true);
        argName = 0;
		Handle_<StorablePricingRequest_> request;
        PricingRequest_New(contract, model, evaluationDate, riskOrder, paths, pde, &request);
        Excel::Retval_ retval;
        retval.Load(_env, request);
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

struct XlRegister_PricingRequest_New_
{
    XlRegister_PricingRequest_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("EquityVanilla or script product with EXERCISE INTO");
        argHelp.push_back("Black-Scholes or GSR model");
        argHelp.push_back("Valuation date");
        argHelp.push_back("Derivative order 0, 1 or 2, default 0");
        argHelp.push_back("Monte Carlo pricing paths, default 65536");
        argHelp.push_back("Early exercise PDE settings");
        Excel::Register("Base", "xl_PricingRequest_New", "PRICINGREQUEST.NEW", "Bind an equity or physical exercise contract to its pricing inputs", "QQQQQQQ", "contract,model,evaluationDate,[riskOrder],[paths],[pde]", argHelp, false);
    }
};
static XlRegister_PricingRequest_New_ The_PricingRequest_New_XlRegisterer;
