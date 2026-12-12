

extern "C" __declspec(dllexport) OPER_* xl_XccyFxSpotRefitDeltaBatch_Spill
    (const OPER_* xl_trades, const OPER_* xl_base, const OPER_* xl_step)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XccyFxSpotRefitDeltaBatch_Spill");        
        argName = "trades (input #1)";
        const Vector_<Handle_<Storable_>> trades = Excel::ToHandleBaseVector_orXccyFxSpotDelta(_env, xl_trades, true);
        argName = "base (input #2)";
        const Handle_<StorableCrossCurrencyCalibrationResult_> base = Excel::ToHandle<StorableCrossCurrencyCalibrationResult_>(_env, xl_base);
        argName = "step (input #3)";
        const double step = Excel::ToDouble(xl_step);
        argName = 0;
		Matrix_<Cell_> spill;
        XccyFxSpotRefitDeltaBatch_Spill(trades, base, step, &spill);
        Excel::Retval_ retval;
        retval.Load(spill);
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

struct XlRegister_XccyFxSpotRefitDeltaBatch_Spill_
{
    XlRegister_XccyFxSpotRefitDeltaBatch_Spill_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Row or column of rate trade handles with optional trailing blanks");
        argHelp.push_back("Staged EXACT result from CALIBRATE.XCCYMARKET");
        argHelp.push_back("Positive absolute domestic-per-foreign spot step smaller than spot");
        Excel::Register("Base", "xl_XccyFxSpotRefitDeltaBatch_Spill", "XCCYFXSPOTREFITDELTABATCH.SPILL", "Fixed-curve and staged EXACT basis-refitted FX spot deltas in input order", "QQQQ", "trades,base,step", argHelp, false);
    }
};
static XlRegister_XccyFxSpotRefitDeltaBatch_Spill_ The_XccyFxSpotRefitDeltaBatch_Spill_XlRegisterer;
