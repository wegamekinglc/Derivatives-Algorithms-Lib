

extern "C" __declspec(dllexport) OPER_* xl_MarketIvEarlyExercisePdeRequest_New
    (const OPER_* xl_name, const OPER_* xl_contract, const OPER_* xl_grid, const OPER_* xl_exercise_dates, const OPER_* xl_settings, const OPER_* xl_max_coefficient_evaluations)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvEarlyExercisePdeRequest_New");        
        argName = "name (input #1)";
        const String_ name = Excel::ToString(xl_name);
        argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdeRequest_New; name"); const Excel::ScriptSettingsInput_ normalized_contract(xl_contract); xl_contract = normalized_contract.Get(); argName = "contract"; Excel::ValidateEarlyExercisePdeRange(xl_contract, "contract"); const Excel::ScriptSettingsInput_ normalized_exercise_dates(xl_exercise_dates); xl_exercise_dates = normalized_exercise_dates.Get(); argName = "exercise_dates"; Excel::ValidateEarlyExercisePdeRange(xl_exercise_dates, "exercise_dates"); xl_settings = Excel::ScriptScalarInput(xl_settings); xl_max_coefficient_evaluations = Excel::ScriptScalarInput(xl_max_coefficient_evaluations);
        argName = "contract (input #2)";
        const Matrix_<Cell_> contract = Excel::ToCellMatrix(xl_contract, false, true);
        argName = "grid (input #3)";
        const Handle_<StorableMarketIvDupireResult_> grid = Excel::ToHandle<StorableMarketIvDupireResult_>(_env, xl_grid);
        argName = "exercise_dates (input #4)";
        const Matrix_<Cell_> exercise_dates = Excel::ToCellMatrix(xl_exercise_dates, true, true);
        argName = "settings (input #5)";
        const Handle_<StorableEarlyExercisePdeSettings_> settings = Excel::ToHandle<StorableEarlyExercisePdeSettings_>(_env, xl_settings, true);
        argName = "max_coefficient_evaluations (input #6)";
        const Cell_ max_coefficient_evaluations = Excel::ToCell(xl_max_coefficient_evaluations, true);
        argName = 0;
		Handle_<StorableMarketIvEarlyExercisePdeRequest_> request;
        MarketIvEarlyExercisePdeRequest_New(name, contract, grid, exercise_dates, settings, max_coefficient_evaluations, &request);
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

struct XlRegister_MarketIvEarlyExercisePdeRequest_New_
{
    XlRegister_MarketIvEarlyExercisePdeRequest_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Object name");
        argHelp.push_back("Evaluation and maturity dates, strike, option type and exercise style");
        argHelp.push_back("Certified Dupire market grid");
        argHelp.push_back("Integer Excel date serials; required for Bermudan; blank for American");
        argHelp.push_back("Optional settings handle");
        argHelp.push_back("Maximum interior-node operator evaluations; blank uses default");
        Excel::Register("Base", "xl_MarketIvEarlyExercisePdeRequest_New", "MARKETIVEARLYEXERCISEPDEREQUEST.NEW", "Create an owning market local volatility early exercise request", "QQQQQQQ", "name,contract,grid,[exercise_dates],[settings],[max_coefficient_evaluations]", argHelp, false);
    }
};
static XlRegister_MarketIvEarlyExercisePdeRequest_New_ The_MarketIvEarlyExercisePdeRequest_New_XlRegisterer;
