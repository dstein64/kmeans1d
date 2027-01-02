#include <Python.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <vector>

using namespace std;

/*
 *  Internal implementation of the SMAWK algorithm.
 *
 *  Rows are represented as the arithmetic progression
 *    row_start + r * row_stride  for 0 <= r < num_rows.
 *  Surviving columns are stored in the caller-provided scratch buffer
 *  `scratch_cols` (which needs < 2 * n elements across all recursion depths),
 *  and `scratch_vals` (size n) caches top-of-stack lookup values during REDUCE.
 */
template <typename T, typename Lookup>
void _smawk(
        const size_t row_start,
        const size_t row_stride,
        const size_t num_rows,
        const size_t* cols,
        const size_t num_cols,
        const Lookup& lookup,
        size_t* result_argmins,
        T* result_mins,
        size_t* scratch_cols,
        T* scratch_vals) {
    // Recursion base cases
    if (num_rows == 0) return;

    if (num_rows == 1) {
        size_t argmin = cols[0];
        T min_val = lookup(row_start, argmin);
        for (size_t c = 1; c < num_cols; ++c) {
            size_t col = cols[c];
            T val = lookup(row_start, col);
            if (val < min_val) {
                argmin = col;
                min_val = val;
            }
        }
        result_argmins[row_start] = argmin;
        if (result_mins != nullptr) result_mins[row_start] = min_val;
        return;
    }

    // ********************************
    // * REDUCE
    // ********************************
    // Only needed when there are more columns than rows.
    const size_t* active_cols = cols;
    size_t active_num_cols = num_cols;
    size_t* next_scratch_cols = scratch_cols;

    if (num_cols > num_rows) {
        size_t* reduced = scratch_cols;
        size_t m = 0;
        bool top_cached = false;
        for (size_t c = 0; c < num_cols; ++c) {
            const size_t col = cols[c];
            bool popped = false;
            T last_val = T();
            while (m > 0) {
                const size_t row = row_start + (m - 1) * row_stride;
                if (!top_cached) {
                    scratch_vals[m - 1] = lookup(row, reduced[m - 1]);
                    top_cached = true;
                }
                const T val = lookup(row, col);
                if (val >= scratch_vals[m - 1])
                    break;
                last_val = val;
                popped = true;
                --m;
            }
            if (m < num_rows) {
                reduced[m] = col;
                if (popped) {
                    scratch_vals[m] = last_val;
                    top_cached = true;
                } else {
                    top_cached = false;
                }
                ++m;
            }
        }
        active_cols = reduced;
        active_num_cols = m;
        next_scratch_cols = scratch_cols + m;
    }

    // Call recursively on odd-indexed rows
    _smawk<T>(
        row_start + row_stride,
        row_stride * 2,
        num_rows / 2,
        active_cols,
        active_num_cols,
        lookup,
        result_argmins,
        result_mins,
        next_scratch_cols,
        scratch_vals);

    // ********************************
    // * INTERPOLATE
    // ********************************

    // Fill-in even-indexed rows. active_cols is strictly increasing, so advance
    // the upper bound monotonically and fall back to binary search if needed.
    size_t start = 0;
    for (size_t r = 0; r < num_rows; r += 2) {
        const size_t row = row_start + r * row_stride;
        size_t stop = active_num_cols - 1;
        if (r + 1 < num_rows) {
            const size_t target = result_argmins[row + row_stride];
            if (target >= active_cols[start]) {
                stop = start;
                while (stop + 1 < active_num_cols && active_cols[stop] < target) {
                    ++stop;
                }
            } else {
                stop = static_cast<size_t>(
                    lower_bound(active_cols, active_cols + active_num_cols, target) - active_cols);
            }
        }
        size_t argmin = active_cols[start];
        T min_val = lookup(row, argmin);
        for (size_t c = start + 1; c <= stop; ++c) {
            const size_t col = active_cols[c];
            const T val = lookup(row, col);
            if (val < min_val) {
                argmin = col;
                min_val = val;
            }
        }
        result_argmins[row] = argmin;
        if (result_mins != nullptr) result_mins[row] = min_val;
        start = stop;
    }
}

/*
 *  Interface for the SMAWK algorithm, for finding the minimum value in each row
 *  of an implicitly-defined totally monotone matrix.
 *
 *  `scratch_cols` must have length >= 3 * n, with [0, n) initialized to 0..n-1.
 *  `scratch_vals` must have length >= n.
 */
template <typename T, typename Lookup>
void smawk(
        const size_t n,
        const Lookup& lookup,
        size_t* result_argmins,
        T* result_mins,
        size_t* scratch_cols,
        T* scratch_vals) {
    _smawk<T>(0, 1, n, scratch_cols, n, lookup, result_argmins, result_mins, scratch_cols + n, scratch_vals);
}

/*
 *  Calculates cluster costs in O(1) using prefix sum arrays.
 */
class CostCalculator {
    vector<double> cumsum;
    vector<double> cumsum2;

  public:
    CostCalculator(const vector<double>& vec, size_t n) {
        // Center the data, so the prefix sums stay small. Cluster costs don't change when every
        // value is shifted by the same amount.
        // A running mean avoids overflow for values near the largest double (rare, but correct and
        // costs relatively little).
        // WARN: Centering only removes a shared offset. Data with small clusters far apart
        //       (e.g., some values around -1e9 and others around +1e9) still loses precision,
        //       because the prefix sums stay large.
        double mean = 0.0;
        for (size_t i = 0; i < n; ++i) {
            mean += (vec[i] - mean) / (i + 1);
        }
        cumsum.resize(n + 1);
        cumsum2.resize(n + 1);
        cumsum[0] = 0.0;
        cumsum2[0] = 0.0;
        double acc = 0.0;
        double acc2 = 0.0;
        for (size_t i = 0; i < n; ++i) {
            double x = vec[i] - mean;
            acc = x + acc;
            acc2 = x * x + acc2;
            cumsum[i + 1] = acc;
            cumsum2[i + 1] = acc2;
        }
    }

    inline double calc(size_t i, size_t j) const {
        if (j < i) return 0.0;
        double sum = cumsum[j + 1] - cumsum[i];
        double count = static_cast<double>(j - i + 1);
        double mu = sum / count;
        double result = cumsum2[j + 1] - cumsum2[i];
        result += count * (mu * mu);
        result -= (2.0 * mu) * sum;
        return result;
    }
};

template <typename T>
class Matrix {
    vector<T> data;
    size_t num_rows;
    size_t num_cols;

  public:
    Matrix(size_t num_rows, size_t num_cols) {
        this->num_rows = num_rows;
        this->num_cols = num_cols;
        data.resize(num_rows * num_cols);
    }

    inline T get(size_t i, size_t j) const {
        return data[i * num_cols + j];
    }

    inline void set(size_t i, size_t j, T value) {
        data[i * num_cols + j] = value;
    }

    inline T* row_ptr(size_t i) {
        return data.data() + i * num_cols;
    }
};

extern "C" {
// "__declspec(dllexport)" causes the function to be exported when compiling on Windows.
// Otherwise, the function is not exported and the code raises
//   "AttributeError: function 'cluster' not found".
// Exporting is a Windows platform requirement, not just a Visual Studio requirement
// (https://stackoverflow.com/a/22288874/1509433). The _WIN32 macro covers the Visual
// Studio compiler (MSVC) and MinGW. The __CYGWIN__ macro covers gcc and clang under
// Cygwin.
#if defined(_WIN32) || defined(__CYGWIN__)
__declspec(dllexport)
#endif
// k_inout is in/out:
// - On input, it's the number of clusters to find, and also the length of the centroids array input.
// - On output, it's the number of clusters found, which is less than k when there are fewer
//   distinct values.
void cluster(
        double* array,
        size_t n,
        size_t* k_inout,
        size_t* clusters,
        double* centroids) {
    size_t k = *k_inout;

    // Python checks these first. Checking here stops a bad direct call from corrupting memory.
    // D and T need k * n entries, so we need k * n <= SIZE_MAX. Computing k * n could overflow,
    // so check the equivalent k <= SIZE_MAX / n instead. Integer division rounds down by less
    // than 1, and there's no whole number in that gap, so the check still accepts exactly the
    // values of k that fit.
    if (k > n) k = n;
    if (n == 0 || k == 0 || k > SIZE_MAX / n) { *k_inout = 0; return; }

    // ***************************************************
    // * Sort input array and save info for de-sorting
    // ***************************************************

    vector<size_t> sort_idxs(n);
    iota(sort_idxs.begin(), sort_idxs.end(), 0);
    sort(
        sort_idxs.begin(),
        sort_idxs.end(),
        [&array](size_t a, size_t b) {return array[a] < array[b];});
    vector<double> sorted_array(n);
    for (size_t i = 0; i < n; ++i) {
        sorted_array[i] = array[sort_idxs[i]];
    }

    if (k == 1) {
        double centroid = 0.0;
        for (size_t i = 0; i < n; ++i) {
            centroid += (sorted_array[i] - centroid) / (i + 1);
            clusters[i] = 0;
        }
        centroids[0] = centroid;
        *k_inout = 1;
        return;
    }

    // ***************************************************
    // * Set D and T using dynamic programming algorithm
    // ***************************************************

    // Algorithm as presented in section 2.2 of (Gronlund et al., 2017).

    CostCalculator cost_calculator(sorted_array, n);
    vector<double> prev_D(n);
    vector<double> curr_D(n);
    // Row 0 of T is always 0, and row k - 1 only needs entry n - 1 for backtracking.
    Matrix<size_t> T(k > 2 ? k - 2 : 0, n);

    for (size_t i = 0; i < n; ++i) {
        prev_D[i] = cost_calculator.calc(0, i);
    }

    if (k > 2) {
        vector<size_t> scratch_cols(3 * n);
        iota(scratch_cols.begin(), scratch_cols.begin() + n, 0);
        vector<double> scratch_vals(n);

        for (size_t k_ = 1; k_ < k - 1; ++k_) {
            const vector<double>& prev_row = prev_D;
            auto C = [&prev_row, &cost_calculator](size_t i, size_t j) -> double {
                if (j > i) return prev_row[i];
                size_t col = j == 0 ? i : j - 1;
                return prev_row[col] + cost_calculator.calc(j, i);
            };
            smawk<double>(
                n, C, T.row_ptr(k_ - 1), curr_D.data(),
                scratch_cols.data(), scratch_vals.data());
            prev_D.swap(curr_D);
        }
    }

    // For the final row k_ = k - 1, backtracking only reads row n - 1.
    size_t last_split = 0;
    {
        const size_t last_row = n - 1;
        double best_val = prev_D[last_row] + cost_calculator.calc(0, last_row);
        for (size_t j = 1; j < n; ++j) {
            double val = prev_D[j - 1] + cost_calculator.calc(j, last_row);
            if (val < best_val) {
                best_val = val;
                last_split = j;
            }
        }
    }

    // ***************************************************
    // * Extract cluster assignments by backtracking
    // ***************************************************

    // TODO: This step requires O(kn) memory usage due to saving the T matrix
    //       (for rows 1 .. k - 2). However, it can be modified so that the
    //       memory usage is O(n). Details are in section 3 of (Grønlund et al., 2017).

    vector<size_t> sorted_clusters(n);

    size_t t = n;
    size_t k_ = k - 1;
    size_t n_ = n - 1;
    // The do/while loop was used in place of:
    //   for (k_ = k - 1; k_ >= 0; --k_)
    // to avoid wraparound of an unsigned type.
    do {
        size_t t_ = t;
        if (k_ == k - 1) {
            t = last_split;
        } else if (k_ == 0) {
            t = 0;
        } else {
            t = T.get(k_ - 1, n_);
        }
        double centroid = 0.0;
        for (size_t i = t; i < t_; ++i) {
            sorted_clusters[i] = k_;
            centroid += (sorted_array[i] - centroid) / (i - t + 1);
        }
        centroids[k_] = centroid;
        k_ -= 1;
        n_ = t - 1;
    } while (t > 0);

    // ***************************************************
    // * Keep the distinct centroids that have points
    // ***************************************************

    // With fewer distinct values than k, some clusters can be empty or repeat a centroid. Keep
    // the distinct centroids that have points, in order, and renumber the clusters to match.
    vector<char> has_points(k, 0);
    for (size_t i = 0; i < n; ++i) has_points[sorted_clusters[i]] = 1;
    vector<size_t> relabel(k);
    size_t m = 0;
    for (size_t c = 0; c < k; ++c) {
        if (!has_points[c]) continue;
        if (m == 0 || centroids[m - 1] != centroids[c]) centroids[m++] = centroids[c];
        relabel[c] = m - 1;
    }

    // ***************************************************
    // * Order cluster assignments to match de-sorted
    // * ordering
    // ***************************************************

    for (size_t i = 0; i < n; ++i) {
        clusters[sort_idxs[i]] = relabel[sorted_clusters[i]];
    }

    *k_inout = m;
}
} // extern "C"

#ifdef Py_TARGET_ABI3T
// This follows the abi3t migration guide:
//   https://docs.python.org/3/howto/abi3t-migration.html
// PyModuleDef is opaque under abi3t, so the module is defined with slots and
// exported with a PyModExport hook (PEP 793, PEP 803).
// The PySlot_PTR* macros are used instead of the guide's PySlot_*DATA, for
// C++11 (see slots.h, which includes these pointer macros for C++11 and below).

PyABIInfo_VAR(abi_info);

static PySlot module_slots[] = {
    PySlot_PTR_STATIC(Py_mod_abi, &abi_info),
    PySlot_PTR_STATIC(Py_mod_name, "kmeans1d._core"),
    PySlot_PTR(Py_mod_gil, Py_MOD_GIL_NOT_USED),
    PySlot_PTR(Py_mod_multiple_interpreters,
               Py_MOD_PER_INTERPRETER_GIL_SUPPORTED),
    PySlot_END
};

PyMODEXPORT_FUNC PyModExport__core(void) {
    return module_slots;
}

// Workaround for https://github.com/pypa/distutils/issues/387, from
// https://docs.python.org/3/howto/abi3t-migration.html
PyMODINIT_FUNC PyInit__core(void) {
    PyErr_SetString(PyExc_SystemError,
                    "PyInit__core called for module with PyModExport__core");
    return NULL;
}
#elif !defined(Py_LIMITED_API) || Py_LIMITED_API+0 >= 0x030c0000
// This covers builds where Py_mod_multiple_interpreters is available: those
// without the Limited API (free-threaded builds on Python 3.13 and 3.14, or on
// Python 3.15+ with setuptools older than 84.2), and those targeting Python
// 3.12+ (cp312-abi3). cp32-abi3 uses the #else branch.
// Subinterpreters with their own GIL require this slot, which Python prior to
// 3.12 rejects. Slots require PyModuleDef_Init instead of PyModule_Create.
static PyModuleDef_Slot module_slots[] = {
    {Py_mod_multiple_interpreters, Py_MOD_PER_INTERPRETER_GIL_SUPPORTED},
#ifdef Py_GIL_DISABLED
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
#endif
    {0, NULL}
};

static struct PyModuleDef _coremodule = {
    PyModuleDef_HEAD_INIT,  // m_base
    "kmeans1d._core",       // m_name
    NULL,                   // m_doc
    0,                      // m_size
    NULL,                   // m_methods
    module_slots,           // m_slots
    NULL,                   // m_traverse
    NULL,                   // m_clear
    NULL,                   // m_free
};

PyMODINIT_FUNC PyInit__core(void) {
    return PyModuleDef_Init(&_coremodule);
}
#else
static PyMethodDef module_methods[] = {
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef _coremodule = {
    PyModuleDef_HEAD_INIT,  // m_base
    "kmeans1d._core",       // m_name
    NULL,                   // m_doc
    -1,                     // m_size
    module_methods,         // m_methods
    NULL,                   // m_slots
    NULL,                   // m_traverse
    NULL,                   // m_clear
    NULL,                   // m_free
};

PyMODINIT_FUNC PyInit__core(void) {
    return PyModule_Create(&_coremodule);
}
#endif
