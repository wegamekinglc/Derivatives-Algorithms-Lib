//
// Created by wegam on 2026/6/28.
//

#include <dal/platform/platform.hpp>
#include <dal/risk/report.hpp>
#include <dal/platform/strict.hpp>
#include <dal/storage/archive.hpp>
#include <dal/utilities/exceptions.hpp>
#include <dal/utilities/numerics.hpp>

#include <limits>

/*IF--------------------------------------------------------------------------
storable Report
version 1
manual
&members
name is ?string
axis_names is string[]
sizes is integer[]
vals is number[]
header_labels is +string[]
header_values is +cell[][]
&conditions
axis_names.size() == sizes.size()
        Each axis must have a size
header_labels.size() == sizes.size()
        Each axis must have a header
-IF-------------------------------------------------------------------------*/

namespace Dal {
    namespace {
#include <dal/auto/MG_Report_v1_Read.inc>
#include <dal/auto/MG_Report_v1_Write.inc>

        Storable_* Report_v1::Reader_::Build() const {
            const auto n = sizes_.size();
            REQUIRE(axis_names_.size() == n, "Each report axis must have a name");
            REQUIRE(header_labels_.size() == n, "Each report axis must have header labels");
            REQUIRE(header_values_.size() == n, "Each report axis must have header values");
            Vector_<Report::Axis_> axes(n);
            for (auto ii = 0; ii < n; ++ii) {
                axes[ii].size_ = sizes_[ii];
                axes[ii].name_ = axis_names_[ii];
                axes[ii].labels_ = header_labels_[ii];
            }
            std::unique_ptr<Report_> retval(new Report_(name_, axes));

            // write in header values through the public interface
            for (auto jj = 0; jj < n; ++jj) {
                const auto& vals = header_values_[jj];
                Vector_<Cell_> temp(header_labels_[jj].size());
                for (int kr = 0; kr < vals.Rows(); ++kr) {
                    Copy(vals.Row(kr), &temp);
                    retval->AddHeaderRow(axis_names_[jj], kr, temp);
                }
            }
            retval->SetAll(vals_);
            return retval.release();
        }
    } // namespace

    Report_::Report_(const String_& name, const Vector_<Report::Axis_>& axes)
        : Storable_("Report", name), headers_(axes.size()) {
        REQUIRE(!axes.empty(), "Report has no axes");
        constexpr int limit = std::numeric_limits<int>::max();
        int count = 1;
        strides_.Resize(axes.size());
        for (size_t i = axes.size(); i-- > 0;) {
            const int size = axes[i].size_;
            REQUIRE(size > 0 || (size == 0 && i == 0), "Only the first report axis can have zero size");
            REQUIRE(size <= limit / count, "Report dimensions exceed the index range");
            strides_[i] = count;
            count *= size;
        }
        for (const auto& a : axes) {
            NOTICE(a.name_);
            const int which = static_cast<int>(axes_.size());
            const auto inserted = axes_.emplace(a.name_, which);
            REQUIRE(inserted.second, "Duplicate report axis '" + a.name_ + "'");
            REQUIRE(a.labels_.size() <= limit / std::max(1, a.size_), "Report header exceeds the index range");
            headers_[which].labels_ = a.labels_;
            if (a.size_ > 0)
                headers_[which].values_.Resize(a.size_, a.labels_.size()); // grab the space now
        }
        vals_.resize(count);
    }

    void Report_::Write(Archive::Store_& dst) const {
        const int n = static_cast<int>(axes_.size());
        Vector_<int> sizes(n);
        Vector_<String_> names(n);
        for (const auto& [first, second] : axes_) {
            const int which = second;
            names[which] = first;
            sizes[which] = (which > 0 ? strides_[which - 1] : static_cast<int>(vals_.size())) / strides_[which];
        }
        static const auto Labels = [](const Report::Header_& h) { return h.labels_; };
        static const auto Values = [](const Report::Header_& h) { return h.values_; };
        Report_v1::XWrite(dst, name_, names, sizes, Vector_<>(vals_.begin(), vals_.end()), Apply(Labels, headers_),
                          Apply(Values, headers_));
    }

    int Report_::Size(const String_& axis) const {
        REQUIRE(axes_.count(axis), "No axis '" + axis + "'");
        const int which = axes_.find(axis)->second;
        return static_cast<int>(which > 0 ? strides_[which - 1] : vals_.size()) / strides_[which];
    }

    int Report_::CheckedOffset(const Report::Address_& loc) const {
        REQUIRE(loc.axes_ == axes_ && loc.locs_.size() == strides_.size(), "Mismatched report address");
        const int row = loc.locs_[0];
        REQUIRE(row >= 0 && row < std::numeric_limits<int>::max() / strides_[0], "Invalid report row");
        int offset = row * strides_[0];
        for (size_t i = 1; i < strides_.size(); ++i) {
            const int index = loc.locs_[i];
            REQUIRE(index >= 0 && index < strides_[i - 1] / strides_[i], "Invalid report axis index");
            offset += index * strides_[i];
        }
        return offset;
    }

    double& Report_::operator[](const Report::Address_& loc) {
        const int which = CheckedOffset(loc);
        if (which >= vals_.size())
            vals_.resize((loc.locs_[0] + 1) * strides_[0]);
        return vals_[which];
    }

    const double& Report_::operator[](const Report::Address_& loc) const {
        const int which = CheckedOffset(loc);
        REQUIRE(which < vals_.size(), "Invalid index into const report");
        return vals_[which];
    }

    void Report_::SetAll(const Vector_<>& vals) {
        REQUIRE(vals.size() <= std::numeric_limits<int>::max(), "Report values exceed the index range");
        REQUIRE(!strides_.empty(), "Can't set values -- they have no meaning");
        REQUIRE(!(vals.size() % strides_[0]), "Values size is not a multiple of first stride");
        REQUIRE(vals.size() >= vals_.size(), "Value setting loses information");
        vals_.assign(vals.begin(), vals.end());
    }

    namespace {
        int FindAxis(const std::map<String_, int>& axes, const String_& axis) {
            NOTICE(axis);
            const auto pw = axes.find(axis);
            REQUIRE(pw != axes.end(), "No such axis");
            return pw->second;
        }
    } // namespace

    int& Report::Address_::operator[](const String_& axis) {
        const int index = FindAxis(axes_, axis);
        REQUIRE(index >= 0 && static_cast<size_t>(index) < locs_.size(), "Invalid report address axis");
        return locs_[index];
    }

    Report::Address_ Report_::MakeAddress() const { return Report::Address_(axes_); }

    void Report_::AddHeaderRow(const String_& axes, int offset, const Vector_<Cell_>& values) {
        REQUIRE(offset >= 0, "Negative header row offset");
        auto& [labels_, values_] = headers_[FindAxis(axes_, axes)];
        const int nLabels = static_cast<int>(labels_.size());
        REQUIRE(offset < std::numeric_limits<int>::max() / std::max(1, nLabels), "Report header exceeds the index range");
        const int nValues = static_cast<int>(values.size());
        NOTICE(nLabels);
        REQUIRE(nValues == nLabels, "Wrong number (= " + ToString(nValues) + ") of labels (= " + ToString(nLabels) + ")");
        if (offset >= values_.Rows())
            values_.Resize(offset + 1, nLabels);
        auto row = values_.Row(offset);
        Copy(values, &row);
    }

    const Report::Header_& Report_::Header(const String_& axis) const { return headers_[FindAxis(axes_, axis)]; }
} // namespace Dal
