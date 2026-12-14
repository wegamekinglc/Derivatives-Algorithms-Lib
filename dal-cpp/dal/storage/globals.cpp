//
// Created by wegam on 2022/4/3.
//

#include <dal/math/cell.hpp>
#include <dal/math/cellutils.hpp>
#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/matrix/matrixutils.hpp>
#include <dal/platform/host.hpp>
#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/storage/globals.hpp>
#include <dal/time/dateutils.hpp>
#include <dal/utilities/exceptions.hpp>

#include <map>
#include <mutex>

namespace Dal {

    namespace {
        // this needs to be a Meyers singleton, not a file-scope static, because we will initialize it with a file-scope
        // static
        std::unique_ptr<Global::Store_>& XTheDateStore() { RETURN_STATIC(std::unique_ptr<Global::Store_>); }

        static std::mutex TheStoreMutex; // locks all the stores there are
#define LOCK_STORES std::lock_guard<std::mutex> l(TheStoreMutex)

        std::recursive_mutex& TheValuationMutationBarrier() {
            static std::recursive_mutex barrier;
            return barrier;
        }

        // utility functions to store a date by name
        Date_ GetGlobalDate(const String_& which) {
            LOCK_STORES;
            const Matrix_<Cell_>& stored = Global::TheDateStore().Get(which);
            if (stored.Empty() || Cell::IsEmpty(stored(0, 0))) {
                // no global date set; initialize to system date
                Date_ retval = Date::Today();
                Global::TheDateStore().Set(which, Matrix::M1x1(Cell_(retval)));
                return retval;
            }
            return Cell::ToDate(stored(0, 0));
        }

        void SetGlobalDate(const String_& which, const Date_& when) {
            LOCK_STORES;
            Global::TheDateStore().Set(which, Matrix::M1x1(Cell_(when)));
        }

        // names for the global dates (these will be visible in the repository, so make them comprehensible)
        const String_& ACCOUNTING() {
            static String_ accounting("AccountingDate");
            return accounting;
        }
        const String_& EVALUATION() {
            static String_ evaluation("EvaluationDate");
            return evaluation;
        }
    } // namespace

    XGLOBAL::ValuationMutationGuard_::ValuationMutationGuard_() : lock_(TheValuationMutationBarrier()) {}

    XGLOBAL::ValuationMutationGuard_::ValuationMutationGuard_(std::try_to_lock_t) : lock_(TheValuationMutationBarrier(), std::try_to_lock) {}

    Global::Store_& Global::TheDateStore() { return *XTheDateStore(); }

    void Global::SetTheDateStore(Global::Store_* orphan) { XTheDateStore().reset(orphan); }

    Date_ Global::Dates_::AccountingDate() { return GetGlobalDate(ACCOUNTING()); }
    Date_ Global::Dates_::EvaluationDate() { return GetGlobalDate(EVALUATION()); }
    void Global::Dates_::SetAccountingDate(const Date_& date) { XGLOBAL::SetAccountingDate(date); }
    void Global::Dates_::SetEvaluationDate(const Date_& date) { XGLOBAL::SetEvaluationDate(date); }

    void XGLOBAL::SetAccountingDate(const Date_& when) { SetGlobalDate(ACCOUNTING(), when); }

    void XGLOBAL::SetEvaluationDate(const Date_& when) {
        ValuationMutationGuard_ barrier;
        SetGlobalDate(EVALUATION(), when);
    }

    XGLOBAL::ScopedOverride_<Date_> XGLOBAL::SetAccountingDateInScope(const Date_& dt) {
        ScopedOverride_<Date_> ret_val(SetAccountingDate, GetGlobalDate(ACCOUNTING()));
        SetAccountingDate(dt);
        return ret_val;
    }

    XGLOBAL::ScopedOverride_<Date_> XGLOBAL::SetEvaluationDateInScope(const Date_& dt) {
        ValuationMutationGuard_ barrier;
        ScopedOverride_<Date_> ret_val(SetEvaluationDate, GetGlobalDate(EVALUATION()), std::move(barrier));
        SetGlobalDate(EVALUATION(), dt);
        return ret_val;
    }

    // fixings history store looks very much like date store

    namespace {
        std::unique_ptr<Global::Store_>& XTheFixingsStore() { RETURN_STATIC(std::unique_ptr<Global::Store_>); }
        const String_ FIX_PREFIX("FixingsFor:");

        FixHistory_ ReadFixingsLocked(const String_& index) {
            const Matrix_<Cell_>& stored = Global::TheFixingsStore().Get(FIX_PREFIX + index);
            FixHistory_ retval;
            if (stored.Empty())
                return retval;
            REQUIRE(stored.Cols() == 2, "Fixings store must have 2 columns (date, value)");
            REQUIRE(AllOf(stored.Col(0), Cell::TypeCheck_<DateTime_>()), "Fixings store column 0 must hold dates");
            REQUIRE(AllOf(stored.Col(1), Cell::TypeCheck_<double>()), "Fixings store column 1 must hold values");
            const int n = stored.Rows();
            retval.vals_.Resize(n);
            for (int ii = 0; ii < n; ++ii)
                retval.vals_[ii] = make_pair(Cell::ToDateTime(stored(ii, 0)), Cell::ToDouble(stored(ii, 1)));
            return retval;
        }
    } // namespace

    FixHistory_ Global::Fixings_::History(const String_& index) {
        LOCK_STORES;
        return ReadFixingsLocked(index);
    }

    int XGLOBAL::StoreFixings(const String_& index, const FixHistory_& fixings, bool append) {
        LOCK_STORES;
        std::map<DateTime_, double> all;
        if (append) {
            const FixHistory_ old = ReadFixingsLocked(index);
            for (const auto& d_f : old.vals_)
                all[d_f.first] = d_f.second;
        }
        // now add new fixings, overwriting the old
        for (const auto& d_f : fixings.vals_)
            all[d_f.first] = d_f.second;
        // write results directly into the table for storage
        Matrix_<Cell_> storeMe(static_cast<int>(all.size()), 2);
        int ii = 0;
        for (const auto& d_f : all) {
            storeMe(ii, 0) = d_f.first;
            storeMe(ii, 1) = d_f.second;
            ++ii;
        } // thus stored fixings will always be in chronological order
        Global::TheFixingsStore().Set(FIX_PREFIX + index, storeMe);
        return storeMe.Rows();
    }

    Global::Store_& Global::TheFixingsStore() { return *XTheFixingsStore(); }

    void Global::SetTheFixingsStore(Global::Store_* orphan) { XTheFixingsStore().reset(orphan); }
} // namespace Dal

#include <dal/storage/_repository.cpp>
