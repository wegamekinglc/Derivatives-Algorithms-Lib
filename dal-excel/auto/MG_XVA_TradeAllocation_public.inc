

extern "C" __declspec(dllexport) OPER_* xl_XVA_TradeAllocation
    (const OPER_* xl_model, const OPER_* xl_trades, const OPER_* xl_observationDates, const OPER_* xl_settings, const OPER_* xl_method)	
{
    Excel::InitializeSessionIfNeeded();
ENV_SEED_TYPE(ObjectAccess_);
    const char* argName = 0;
    try
    {	
        Logging::Write("XVA_TradeAllocation");        
        argName = "model (input #1)";
        const Handle_<ModelData_> model = Excel::ToHandle<ModelData_>(_env, xl_model);
        argName = "trades (input #2)";
        const Vector_<Handle_<Storable_>> trades = Excel::ToHandleBaseVector(_env, xl_trades);
        argName = "observationDates (input #3)";
        const Vector_<Date_> observationDates = Excel::ToDateVector(xl_observationDates);
        argName = "settings (input #4)";
        const Matrix_<Cell_> settings = Excel::ToCellMatrix(xl_settings, true);
        argName = "method (input #5)";
        const String_ method = Excel::ToString(xl_method, true).value_or("AumannShapley");
        argName = 0;
		Handle_<StorableXvaAllocationResult_> result;
        XVA_TradeAllocation(model, trades, observationDates, settings, method, &result);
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

struct XlRegister_XVA_TradeAllocation_
{
    XlRegister_XVA_TradeAllocation_()
    {
        Vector_<String_> argHelp;        
        argHelp.push_back("Single- or multi-factor GSR model");
        argHelp.push_back("XVA trade handles");
        argHelp.push_back("Observation grid dates");
        argHelp.push_back("Key/value xVA configuration rows");
        argHelp.push_back("Allocation method: AumannShapley or Euler");
        Excel::Register("Base", "xl_XVA_TradeAllocation", "XVA.TRADEALLOCATION", "Allocate netting-set CVA/DVA to trades via Euler or Aumann-Shapley", "QQQQQQ", "model,trades,observationDates,[settings],[method]", argHelp, false);
    }
};
static XlRegister_XVA_TradeAllocation_ The_XVA_TradeAllocation_XlRegisterer;
