

extern "C" __declspec(dllexport) OPER_* xl_MarketIvEarlyExercisePdeQuoteRiskRequest_New
    (const OPER_* xl_name, const OPER_* xl_contract, const OPER_* xl_snapshot, const OPER_* xl_grid, const OPER_* xl_quote_steps, const OPER_* xl_budget, const OPER_* xl_dates, const OPER_* xl_settings)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvEarlyExercisePdeQuoteRiskRequest_New");        
        argName = "name (input #1)";
        const String_ name = Excel::ToString(xl_name);
        argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdeQuoteRiskRequest_New; name"); const Excel::ScriptSettingsInput_ normalized_contract(xl_contract); xl_contract = normalized_contract.Get(); argName = "contract"; Excel::ValidateEarlyExercisePdeRange(xl_contract, "contract"); const Excel::ScriptSettingsInput_ normalized_dates(xl_dates); xl_dates = normalized_dates.Get(); argName = "dates"; Excel::ValidateEarlyExercisePdeRange(xl_dates, "dates"); const Excel::ScriptSettingsInput_ normalized_quote_steps(xl_quote_steps); xl_quote_steps = normalized_quote_steps.Get(); argName = "quote_steps"; Excel::ValidateEarlyExercisePdeRange(xl_quote_steps, "quote_steps"); const Excel::ScriptSettingsInput_ normalized_budget(xl_budget); xl_budget = normalized_budget.Get(); argName = "budget"; Excel::ValidateEarlyExercisePdeRange(xl_budget, "budget"); xl_settings = Excel::ScriptScalarInput(xl_settings);
        argName = "contract (input #2)";
        const Matrix_<Cell_> contract = Excel::ToCellMatrix(xl_contract, false, true);
        argName = "snapshot (input #3)";
        const Handle_<StorableMarketIvCalibrationSnapshot_> snapshot = Excel::ToHandle<StorableMarketIvCalibrationSnapshot_>(_env, xl_snapshot);
        argName = "grid (input #4)";
        const Handle_<StorableMarketIvDupireRequest_> grid = Excel::ToHandle<StorableMarketIvDupireRequest_>(_env, xl_grid);
        argName = "quote_steps (input #5)";
        const Matrix_<Cell_> quote_steps = Excel::ToCellMatrix(xl_quote_steps, false, true);
        argName = "budget (input #6)";
        const Matrix_<Cell_> budget = Excel::ToCellMatrix(xl_budget, false, true);
        argName = "dates (input #7)";
        const Matrix_<Cell_> dates = Excel::ToCellMatrix(xl_dates, true, true);
        argName = "settings (input #8)";
        const Handle_<StorableEarlyExercisePdeSettings_> settings = Excel::ToHandle<StorableEarlyExercisePdeSettings_>(_env, xl_settings, true);
        argName = 0;
		Handle_<StorableMarketIvEarlyExercisePdeQuoteRiskRequest_> request;
        MarketIvEarlyExercisePdeQuoteRiskRequest_New(name, contract, snapshot, grid, quote_steps, budget, dates, settings, &request);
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

struct XlRegister_MarketIvEarlyExercisePdeQuoteRiskRequest_New_
{
    XlRegister_MarketIvEarlyExercisePdeQuoteRiskRequest_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Object name");
        argHelp.push_back("Evaluation and maturity dates, strike, option type and exercise style");
        argHelp.push_back("Certified market IV snapshot");
        argHelp.push_back("Dupire grid axes and settings");
        argHelp.push_back("Quote ID and bump in decimal IV or premium, without a header");
        argHelp.push_back("Five required positive work limits as key and value rows");
        argHelp.push_back("Integer Excel exercise dates");
        argHelp.push_back("Optional PDE settings");
        Excel::Register("Base", "xl_MarketIvEarlyExercisePdeQuoteRiskRequest_New", "MARKETIVEARLYEXERCISEPDEQUOTERISKREQUEST.NEW", "Create an owning market local volatility early exercise quote risk request", "QQQQQQQQQ", "name,contract,snapshot,grid,quote_steps,budget,[dates],[settings]", argHelp, false);
    }
};
static XlRegister_MarketIvEarlyExercisePdeQuoteRiskRequest_New_ The_MarketIvEarlyExercisePdeQuoteRiskRequest_New_XlRegisterer;
