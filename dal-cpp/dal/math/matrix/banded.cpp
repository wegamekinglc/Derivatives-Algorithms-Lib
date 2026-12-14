//
// Created by wegam on 2021/2/22.
//

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/math/matrix/banded.hpp>
#include <dal/math/matrix/squarematrix.hpp>
#include <dal/utilities/algorithms.hpp>
#include <dal/utilities/numerics.hpp>

namespace Dal {
    namespace {
        const double ZERO = 0.0;

        void TriMultiply(
            const Vector_<>& x, const Vector_<>& diag, const Vector_<>& above, const Vector_<>& below, Vector_<>* r) {
            REQUIRE(x.size() == diag.size(), "");
            r->Resize(x.size());
            // Pass 1 (vectorizable elementwise, identical to the unfused Transform) seeds r = diag * x.
            Transform(x, diag, std::multiplies<>(), r);
            // Pass 2 fuses the two strided neighbour corrections into one sweep:
            //   r[i] += above[i] * x[i+1]  (superdiagonal, i = 0..n-2)
            //   r[i] += below[i-1] * x[i-1] (subdiagonal, i = 1..n-1)
            // The accumulator order (above term first, then below) matches the unfused code so
            // -ffp-contract=fast forms the same FMAs.
            const int n = static_cast<int>(x.size());
            if (n < 2)
                return;
            auto xNext = x.begin() + 1; // x[i+1], walks with i
            auto xPrev = x.begin();     // x[i-1], lags by one; valid for i >= 1
            auto rIt = r->begin();
            auto aboveIt = above.begin();
            auto belowPrev = below.begin(); // below[i-1], lags by one; valid for i >= 1
            // i = 0: superdiagonal only (below has no i-1 term yet).
            *rIt += *aboveIt * *xNext;
            ++rIt;
            ++aboveIt;
            ++xNext;
            for (int ii = 1; ii < n - 1; ++ii, ++rIt, ++aboveIt, ++belowPrev, ++xNext, ++xPrev) {
                *rIt += *aboveIt * *xNext;
                *rIt += *belowPrev * *xPrev;
            }
            // i = n-1: subdiagonal only (above has no term at the last row).
            *rIt += *belowPrev * *xPrev;
        }

        Vector_<> TridagBetaInverse(const Vector_<>& diag, const Vector_<>& above, const Vector_<>& below) {
            const int n = static_cast<int>(diag.size());
            Vector_<> ret_val(n);
            double gammaA = 0.0;
            for (int j = 0;; ++j) {
                const double beta = diag[j] - gammaA;
                REQUIRE(!IsZero(beta), "Tri-diagonal decomposition failed");
                ret_val[j] = 1.0 / beta;
                if (j == n - 1)
                    return ret_val;
                gammaA = above[j] * ret_val[j] * below[j];
            }
        }

        void TriSolve(const Vector_<>& b,
                      const Vector_<>& diag,
                      const Vector_<>& above,
                      const Vector_<>& below,
                      const Vector_<>& beta_inv,
                      Vector_<>* x) {
            const int n = static_cast<int>(diag.size());
            REQUIRE(b.size() == n, "Size must be compatible");
            x->Resize(n);
            (*x)[0] = b[0] * beta_inv[0];
            for (int j = 1; j < n; ++j)
                (*x)[j] = (b[j] - above[j - 1] * (*x)[j - 1]) * beta_inv[j];
            for (int j = n - 1; j > 0; --j)
                (*x)[j - 1] -= below[j - 1] * beta_inv[j - 1] * (*x)[j];
        }

        struct TriDecomp_ : SquareMatrixDecomposition_ {
            Vector_<> diag_, above_, below_;
            Vector_<> betaInv_;

            TriDecomp_(const Vector_<>& diag, const Vector_<>& above, const Vector_<>& below)
                : diag_(diag), above_(above), below_(below), betaInv_(TridagBetaInverse(diag, above, below)) {}

            [[nodiscard]] int Size() const override { return static_cast<int>(diag_.size()); }
            void XMultiplyLeft_af(const Vector_<>& x, Vector_<>* b) const override {
                REQUIRE(x.size() == Size(), "Size should be compatible with x and the matrix");
                TriMultiply(x, diag_, above_, below_, b);
            }
            void XMultiplyRight_af(const Vector_<>& x, Vector_<>* b) const override {
                REQUIRE(x.size() == Size(), "Size should be compatible with x and the matrix");
                TriMultiply(x, diag_, below_, above_, b);
            }
            void XSolveLeft_af(const Vector_<>& b, Vector_<>* x) const override {
                REQUIRE(b.size() == Size(), "Size should be compatible with b and the matrix");
                TriSolve(b, diag_, below_, above_, betaInv_, x);
            }
            void XSolveRight_af(const Vector_<>& b, Vector_<>* x) const override {
                REQUIRE(b.size() == Size(), "Size should be compatible with b and the matrix");
                TriSolve(b, diag_, above_, below_, betaInv_, x);
            }
        };

        // Simplified version for symmetric case
        struct TriDecompSymm_ : Sparse::SymmetricDecomposition_ {
            Vector_<> diag_, above_;
            Vector_<> betaInv_;

            TriDecompSymm_(const Vector_<>& diag, const Vector_<>& above)
                : diag_(diag), above_(above), betaInv_(TridagBetaInverse(diag, above, above)) {}

            [[nodiscard]] int Size() const override { return static_cast<int>(diag_.size()); }
            void XMultiply_af(const Vector_<>& x, Vector_<>* b) const override {
                REQUIRE(x.size() == Size(), "Size should be compatible with x and the matrix");
                TriMultiply(x, diag_, above_, above_, b);
            }
            void XSolve_af(const Vector_<>& b, Vector_<>* x) const override {
                REQUIRE(b.size() == Size(), "Size should be compatible with b and the matrix");
                TriSolve(b, diag_, above_, above_, betaInv_, x);
            }
            Vector_<>::const_iterator MakeCorrelated(Vector_<>::const_iterator iidBegin,
                                                     Vector_<>* correlated) const override {
                THROW("Tri-diagonal correlation matrices are not supported");
            }
        };

        template <class V_> auto TridiagAt(V_& diag, V_& above, V_& below, int iRow, int jCol) -> decltype(&diag[0]) {
            if (std::abs(iRow - jCol) > 1)
                return nullptr;
            if (iRow == jCol)
                return &diag[iRow];
            return iRow > jCol ? &below[jCol] : &above[iRow];
        }

        /*
         * more general band diagonals
         * band diagonals are stored as in Numerical Recipes: columns below diagonal, then diagonal, then above diagonal
         */
        struct BandElements_ {
            Matrix_<> store_;
            const Matrix_<>& view_;
            int nBelow_;

            BandElements_(int size, int nAbove, int nBelow)
                : store_(size, 1 + nBelow + nAbove), view_(store_), nBelow_(nBelow) {
                store_.Fill(0.0);
            }

            // also can borrow an existing matrix in which case store_ will be empty
            BandElements_(const Matrix_<>& val, int nBelow) : view_(val), nBelow_(nBelow) {}

            const double& operator()(int row, int col) const {
                const int myCol = (col - row) + nBelow_;
                if (myCol >= 0 && myCol < view_.Cols())
                    return view_(row, myCol);
                return ZERO;
            }

            double& At(int row, int col) {
                REQUIRE(!store_.Empty(), "Can't write to view-only band elements");
                const int myCol = (col - row) + nBelow_;
                REQUIRE(myCol >= 0 && myCol < view_.Cols(), "Index outside diagonal band");
                return store_(row, myCol);
            }
        };

        // first some free functions supporting implementation

        // left-multiplication
        template <bool transpose> void BandedMultiply(const BandElements_& val, const Vector_<>& x, Vector_<>* b) {
            REQUIRE(b != &x, "no aliasing here");
            const int n = static_cast<int>(x.size());
            REQUIRE(val.view_.Rows() == n, "Size should be compatible with x and the matrix");
            b->Resize(n);
            b->Fill(0.0);
            for (int ii = 0; ii < n; ++ii) {
                const int jStop = min(n, ii + val.view_.Cols() - val.nBelow_);
                for (int jj = max(0, ii - val.nBelow_); jj < jStop; ++jj) {
                    (*b)[transpose ? jj : ii] += x[transpose ? ii : jj] * val(ii, jj);
                }
            }
        }

        // this works even if x == &b
        void BandedLSolve(const BandElements_& val, const Vector_<>& b, Vector_<>* x) {
            REQUIRE(val.view_.Cols() == val.nBelow_ + 1, "nBelow and cols are not matched");
            const int n = static_cast<int>(b.size());
            REQUIRE(val.view_.Rows() == n, "Size should be compatible with b and the matrix");
            x->Resize(n);
            for (int ii = 0; ii < n; ++ii) {
                double residual = b[ii];
                for (int jj = max(0, ii - val.nBelow_); jj < ii; ++jj)
                    residual -= (*x)[jj] * val(ii, jj);
                REQUIRE(!IsZero(val(ii, ii)), "Overflow in banded L-solve");
                (*x)[ii] = residual / val(ii, ii);
            }
        }

        // this works even if x == &b
        void BandedLTransposeSolve(const BandElements_& val, const Vector_<>& b, Vector_<>* x) {
            REQUIRE(val.view_.Cols() == val.nBelow_ + 1, "nBelow and cols are not matched");
            const int n = static_cast<int>(b.size());
            REQUIRE(val.view_.Rows() == n, "Size should be compatible with b and the matrix");
            x->Resize(n);
            for (int ii = n - 1; ii >= 0; --ii) {
                double residual = b[ii];
                for (int jj = min(n - 1, ii + val.nBelow_); jj > ii; --jj)
                    residual -= (*x)[jj] * val(jj, ii);
                REQUIRE(!IsZero(val(ii, ii)), "Overflow in banded L-solve");
                (*x)[ii] = residual / val(ii, ii);
            }
        }

        // decomposition
        class BandedCholesky_ : public Sparse::SymmetricDecomposition_ {
            BandElements_ val_;

        public:
            explicit BandedCholesky_(const BandElements_& llt) : val_(llt.view_.Rows(), 0, llt.nBelow_) {
                static const double SMALL = 1.0e-11;
                REQUIRE(llt.view_.Cols() == 2 * llt.nBelow_ + 1, "Cols should be 2 * nBelow + 1");
                const int n = llt.view_.Rows();
                for (int ii = 0; ii < n; ++ii) {
                    const int iMin = max(0, ii - llt.nBelow_);
                    for (int jj = iMin; jj <= ii; ++jj) {
                        double residual = llt(ii, jj);
                        for (int kk = iMin; kk < jj; ++kk)
                            residual -= val_(ii, kk) * val_(jj, kk);
                        if (jj < ii) {
                            if (IsZero(residual))
                                val_.At(ii, jj) = 0.0;
                            else {
                                REQUIRE(!IsZero(val_(jj, jj)), "Overflow");
                                val_.At(ii, jj) = residual / val_(jj, jj);
                            }
                        } else {
                            REQUIRE(residual > -SMALL, "Non-positive-definite matrix");
                            val_.At(ii, ii) = std::sqrt(max(0.0, residual));
                        }
                    }
                }
            }

            int Size() const override { return val_.view_.Rows(); }

            void XMultiply_af(const Vector_<>& x, Vector_<>* b) const override {
                Vector_<> temp;
                BandedMultiply<true>(val_, x, &temp);
                BandedMultiply<false>(val_, temp, b);
            }

            void XSolve_af(const Vector_<>& b, Vector_<>* x) const override {
                BandedLSolve(val_, b, x);
                BandedLTransposeSolve(val_, *x, x);
            }

            Vector_<>::const_iterator MakeCorrelated(Vector_<>::const_iterator iidBegin,
                                                     Vector_<>* correlated) const override {
                const int n = Size();
                correlated->Resize(n);
                correlated->Fill(0.0);
                for (int ii = 0; ii < n; ++ii, ++iidBegin) {
                    for (int jj = min(n - 1, ii + val_.nBelow_); jj >= ii; --jj)
                        (*correlated)[jj] += val_(jj, ii) * (*iidBegin);
                }

                return iidBegin;
            }

            void QForm(const Matrix_<>& j_mat, SquareMatrix_<>* form) const override {
                REQUIRE(j_mat.Cols() == Size(), "j_mat size should match with this matrix's size");
                Vector_<Vector_<>> temp(j_mat.Rows());

                for (int ii = 0; ii < j_mat.Rows(); ++ii) {
                    temp[ii].Resize(Size());
                    Copy(j_mat[ii], &temp[ii]);
                    BandedLSolve(val_, temp[ii], &temp[ii]);
                }

                form->Resize(j_mat.Rows());
                for (int io = 0; io < j_mat.Rows(); ++io)
                    for (int k = 0; k <= io; ++k)
                        (*form)(io, k) = (*form)(k, io) = InnerProduct(temp[io], temp[k]);
            }
        };

        class Banded_ : public Sparse::Square_ {
            BandElements_ val_;

        public:
            Banded_(int size, int nAbove, int nBelow) : val_(size, nAbove, nBelow) {}

            [[nodiscard]] int Size() const override { return val_.view_.Rows(); }
            void MultiplyLeft(const Vector_<>& x, Vector_<>* b) const override { BandedMultiply<false>(val_, x, b); }
            void MultiplyRight(const Vector_<>& x, Vector_<>* b) const override { BandedMultiply<true>(val_, x, b); }

            [[nodiscard]] bool IsSymmetric() const override {
                const int n = Size();
                const int width = max(val_.nBelow_, val_.view_.Cols() - val_.nBelow_ - 1);
                for (int ii = 0; ii < n; ++ii) {
                    for (int jj = max(0, ii - width); jj <= min(n - 1, ii + width); ++jj)
                        if (!IsZero(val_(ii, jj) - val_(jj, ii)))
                            return false;
                }
                return true;
            }
            [[nodiscard]] std::unique_ptr<SquareMatrixDecomposition_> Decompose() const override {
                REQUIRE(IsSymmetric(), "Cholesky decomposition requires a symmetric matrix");
                return std::make_unique<BandedCholesky_>(val_);
            }

            const double& operator()(int row, int col) const override { return val_(row, col); }
            void Set(int row, int col, double val) override { val_.At(row, col) = val; }
            void Add(int row, int col, double val) override { val_.At(row, col) += val; }
        };
    } // namespace

    namespace Sparse {

        double* TriDiagonal_::At(int iRow, int jCol) {
            return TridiagAt(diag_, above_, below_, iRow, jCol);
        }

        const double& TriDiagonal_::operator()(int iRow, int jCol) const {
            const double* temp = TridiagAt(diag_, above_, below_, iRow, jCol);
            if (temp)
                return *temp;
            else
                return ZERO;
        }
        void TriDiagonal_::MultiplyLeft(const Vector_<>& x, Vector_<>* b) const {
            TriMultiply(x, diag_, above_, below_, b);
        }
        void TriDiagonal_::MultiplyRight(const Vector_<>& x, Vector_<>* b) const {
            TriMultiply(x, diag_, below_, above_, b);
        }
        std::unique_ptr<SquareMatrixDecomposition_> TriDiagonal_::Decompose() const {
            if (IsSymmetric())
                return std::make_unique<TriDecompSymm_>(diag_, above_);
            return std::make_unique<TriDecomp_>(diag_, above_, below_);
        }

        std::unique_ptr<Square_> NewBandDiagonal(int size, int nAbove, int nBelow) {
            REQUIRE(size > 0, "size should be larger than 0");
            if (nAbove <= 1 && nBelow <= 1)
                return std::make_unique<TriDiagonal_>(size);
            return std::make_unique<Banded_>(size, nAbove, nBelow);
        }
    } // namespace Sparse

    namespace {
        Vector_<> PadAtFront(const Vector_<>& src, int size) {
            REQUIRE(src.size() <= size, "Vector for pad's size should not be greater than target size");
            if (src.size() == size)
                return src;
            return Concatenate(Vector_<>(size - src.size(), 0.0), src);
        }
    } // namespace

    LowerBandAccumulator_::LowerBandAccumulator_(int size, int nBelow) : val_(size, nBelow + 1) { val_.Fill(0.0); }

    void LowerBandAccumulator_::Add(const Vector_<>& v_in, int offset) {
        REQUIRE(v_in.size() <= val_.Cols(), "Too many nonzero elements in v");
        int iRow = static_cast<int>(v_in.size()) + offset;
        REQUIRE(iRow < val_.Rows(), "V is too large");

        Vector_<> v = v_in;
        while (iRow >= 0) {
            auto row = val_.Row(iRow);
            if (AllOf(row, IsZero<double>)) {
                std::copy(v.begin(), v.end(), row.end() - v.size());
                break;
            }
            if (AllOf(v, IsZero<double>))
                break;
            if (v.empty())
                v = PadAtFront(v_in, min(iRow + 1, val_.Cols()));
            const double r = std::sqrt(Square(v.back()) + Square(row.back()));
            const double c = row.back() / r;
            const double s = v.back() / r;

            auto pr = row.begin() + static_cast<int>(row.size() - v.size());
            for (auto pv = v.begin(); pv != v.end(); ++pv, ++pr) {
                // rotation
                const double save = *pv;
                *pv = c * (*pv) - s * (*pr);
                *pr = c * (*pr) + s * save;
            }
            ASSURE(IsZero(v.back()), "Back of v should be zero");
            --iRow;
            if (iRow >= v.size())
                std::rotate(v.begin(), v.end() - 1, v.end());
            else
                v.pop_back();
        }
    }

    void LowerBandAccumulator_::SolveLeft(const Vector_<>& b, Vector_<>* x) const {
        BandedLSolve(BandElements_(val_, val_.Cols() - 1), b, x);
    }

    void LowerBandAccumulator_::SolveRight(const Vector_<>& b, Vector_<>* x) const {
        BandedLTransposeSolve(BandElements_(val_, val_.Cols() - 1), b, x);
    }
} // namespace Dal
