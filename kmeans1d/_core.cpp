#include <Python.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <numeric>
#include <unordered_map>
#include <vector>

using namespace std;

/*
 *  Internal implementation of the SMAWK algorithm.
 */
template <typename T>
void _smawk(
        const vector<size_t>& rows,
        const vector<size_t>& cols,
        const function<T(size_t, size_t)>& lookup,
        vector<size_t>* result) {
    // Recursion base case
    if (rows.size() == 0) return;

    // ********************************
    // * REDUCE
    // ********************************

    vector<size_t> _cols;  // Stack of surviving columns
    for (size_t col : cols) {
        while (true) {
            if (_cols.size() == 0) break;
            size_t row = rows[_cols.size() - 1];
            if (lookup(row, col) >= lookup(row, _cols.back()))
                break;
            _cols.pop_back();
        }
        if (_cols.size() < rows.size())
            _cols.push_back(col);
    }

    // Call recursively on odd-indexed rows
    vector<size_t> odd_rows;
    for (size_t i = 1; i < rows.size(); i += 2) {
        odd_rows.push_back(rows[i]);
    }
    _smawk(odd_rows, _cols, lookup, result);

    unordered_map<size_t, size_t> col_idx_lookup;
    for (size_t idx = 0; idx < _cols.size(); ++idx) {
        col_idx_lookup[_cols[idx]] = idx;
    }

    // ********************************
    // * INTERPOLATE
    // ********************************

    // Fill-in even-indexed rows
    size_t start = 0;
    for (size_t r = 0; r < rows.size(); r += 2) {
        size_t row = rows[r];
        size_t stop = _cols.size() - 1;
        if (r < rows.size() - 1)
            stop = col_idx_lookup[(*result)[rows[r + 1]]];
        size_t argmin = _cols[start];
        T min = lookup(row, argmin);
        for (size_t c = start + 1; c <= stop; ++c) {
            T value = lookup(row, _cols[c]);
            if (c == start || value < min) {
                argmin = _cols[c];
                min = value;
            }
        }
        (*result)[row] = argmin;
        start = stop;
    }
}

/*
 *  Interface for the SMAWK algorithm, for finding the minimum value in each row
 *  of an implicitly-defined totally monotone matrix.
 */
template <typename T>
vector<size_t> smawk(
        const size_t num_rows,
        const size_t num_cols,
        const function<T(size_t, size_t)>& lookup) {
    vector<size_t> result;
    result.resize(num_rows);
    vector<size_t> rows(num_rows);
    iota(begin(rows), end(rows), 0);
    vector<size_t> cols(num_cols);
    iota(begin(cols), end(cols), 0);
    _smawk<T>(rows, cols, lookup, &result);
    return result;
}

/*
 *  Calculates cluster costs in O(1) using prefix sum arrays.
 */
class CostCalculator {
    vector<double> cumsum;
    vector<double> cumsum2;

  public:
    CostCalculator(const vector<double>& vec, size_t n) {
        cumsum.push_back(0.0);
        cumsum2.push_back(0.0);
        for (size_t i = 0; i < n; ++i) {
            double x = vec[i];
            cumsum.push_back(x + cumsum[i]);
            cumsum2.push_back(x * x + cumsum2[i]);
        }
    }

    double calc(size_t i, size_t j) {
        if (j < i) return 0.0;
        double mu = (cumsum[j + 1] - cumsum[i]) / (j - i + 1);
        double result = cumsum2[j + 1] - cumsum2[i];
        result += (j - i + 1) * (mu * mu);
        result -= (2 * mu) * (cumsum[j + 1] - cumsum[i]);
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

    inline T get(size_t i, size_t j) {
        return data[i * num_cols + j];
    }

    inline void set(size_t i, size_t j, T value) {
        data[i * num_cols + j] = value;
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
    vector<size_t> undo_sort_lookup(n);
    vector<double> sorted_array(n);
    for (size_t i = 0; i < n; ++i) {
        sorted_array[i] = array[sort_idxs[i]];
        undo_sort_lookup[sort_idxs[i]] = i;
    }

    // ***************************************************
    // * Set D and T using dynamic programming algorithm
    // ***************************************************

    // Algorithm as presented in section 2.2 of (Gronlund et al., 2017).

    // Center the data, so the prefix sums stay small. Centroids still use sorted_array.
    // A running mean avoids overflow for values near the largest double (rare, but correct and
    // costs relatively little).
    // WARN: Centering only removes a shared offset. Data with small clusters far apart (e.g., some
    //       values around -1e9 and others around +1e9) still loses precision, because the prefix
    //       sums stay large.
    double mean = 0.0;
    for (size_t i = 0; i < n; ++i) {
        mean += (sorted_array[i] - mean) / (i + 1);
    }
    vector<double> centered(n);
    for (size_t i = 0; i < n; ++i) {
        centered[i] = sorted_array[i] - mean;
    }

    CostCalculator cost_calculator(centered, n);
    Matrix<double> D(k, n);
    Matrix<size_t> T(k, n);

    for (size_t i = 0; i < n; ++i) {
        D.set(0, i, cost_calculator.calc(0, i));
        T.set(0, i, 0);
    }

    for (size_t k_ = 1; k_ < k; ++k_) {
        auto C = [&D, &k_, &cost_calculator](size_t i, size_t j) -> double {
            size_t col = i < j - 1 ? i : j - 1;
            return D.get(k_ - 1, col) + cost_calculator.calc(j, i);
        };
        vector<size_t> row_argmins = smawk<double>(n, n, C);
        for (size_t i = 0; i < row_argmins.size(); ++i) {
            size_t argmin = row_argmins[i];
            double min = C(i, argmin);
            D.set(k_, i, min);
            T.set(k_, i, argmin);
        }
    }

    // ***************************************************
    // * Extract cluster assignments by backtracking
    // ***************************************************

    // TODO: This step requires O(kn) memory usage due to saving the entire
    //       T matrix. However, it can be modified so that the memory usage is O(n).
    //       D and T would not need to be retained in full (D already doesn't need
    //       to be fully retained, although it currently is).
    //       Details are in section 3 of (Grønlund et al., 2017).

    vector<size_t> sorted_clusters(n);

    size_t t = n;
    size_t k_ = k - 1;
    size_t n_ = n - 1;
    // The do/while loop was used in place of:
    //   for (k_ = k - 1; k_ >= 0; --k_)
    // to avoid wraparound of an unsigned type.
    do {
        size_t t_ = t;
        t = T.get(k_, n_);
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
        clusters[i] = relabel[sorted_clusters[undo_sort_lookup[i]]];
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
