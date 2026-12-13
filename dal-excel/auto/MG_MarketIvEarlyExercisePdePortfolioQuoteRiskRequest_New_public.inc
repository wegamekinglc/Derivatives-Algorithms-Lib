

extern "C" __declspec(dllexport) OPER_* xl_MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New
    (const OPER_* xl_name, const OPER_* xl_trades, const OPER_* xl_snapshot, const OPER_* xl_grid, const OPER_* xl_quote_steps, const OPER_* xl_budget, const OPER_* xl_settings)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New");        
        argName = "name (input #1)";
        const String_ name = Excel::ToString(xl_name);
        argName = "name"; Excel::ValidateRiskRequestText(xl_name, "MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New; name"); const Excel::ScriptSettingsInput_ normalized_trades(xl_trades); xl_trades = normalized_trades.Get(); argName = "trades"; Excel::ValidateEarlyExercisePdeRange(xl_trades, "trades"); const Excel::ScriptSettingsInput_ normalized_quote_steps(xl_quote_steps); xl_quote_steps = normalized_quote_steps.Get(); argName = "quote_steps"; Excel::ValidateEarlyExercisePdeRange(xl_quote_steps, "quote_steps"); const Excel::ScriptSettingsInput_ normalized_budget(xl_budget); xl_budget = normalized_budget.Get(); argName = "budget"; Excel::ValidateEarlyExercisePdeRange(xl_budget, "budget"); xl_settings = Excel::ScriptScalarInput(xl_settings);
        argName = "trades (input #2)";
        const Matrix_<Cell_> trades = Excel::ToCellMatrix(xl_trades, false, true);
        argName = "snapshot (input #3)";
        const Handle_<StorableMarketIvCalibrationSnapshot_> snapshot = Excel::ToHandle<StorableMarketIvCalibrationSnapshot_>(_env, xl_snapshot);
        argName = "grid (input #4)";
        const Handle_<StorableMarketIvDupireRequest_> grid = Excel::ToHandle<StorableMarketIvDupireRequest_>(_env, xl_grid);
        argName = "quote_steps (input #5)";
        const Matrix_<Cell_> quote_steps = Excel::ToCellMatrix(xl_quote_steps, false, true);
        argName = "budget (input #6)";
        const Matrix_<Cell_> budget = Excel::ToCellMatrix(xl_budget, false, true);
        argName = "settings (input #7)";
        const Handle_<StorableEarlyExercisePdeSettings_> settings = Excel::ToHandle<StorableEarlyExercisePdeSettings_>(_env, xl_settings, true);
        argName = 0;
		Handle_<StorableMarketIvEarlyExercisePdePortfolioQuoteRiskRequest_> request;
        MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New(name, trades, snapshot, grid, quote_steps, budget, settings, &request);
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

struct XlRegister_MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New_
{
    XlRegister_MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Object name");
        argHelp.push_back("ID, weight, evaluation and maturity dates, strike, option type, style and exercise dates");
        argHelp.push_back("Certified market IV snapshot");
        argHelp.push_back("Dupire grid axes and settings");
        argHelp.push_back("Quote ID and bump in decimal IV or premium, without a header");
        argHelp.push_back("Five required positive work limits as key and value rows");
        argHelp.push_back("Optional PDE settings");
        Excel::Register("Base", "xl_MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New", "MARKETIVEARLYEXERCISEPDEPORTFOLIOQUOTERISKREQUEST.NEW", "Share quote refits across weighted early exercise contracts", "QQQQQQQQ", "name,trades,snapshot,grid,quote_steps,budget,[settings]", argHelp, false);
    }
};
static XlRegister_MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New_ The_MarketIvEarlyExercisePdePortfolioQuoteRiskRequest_New_XlRegisterer;
