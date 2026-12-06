# ACES — Almost-Sorted Optimization Sorting Library

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![C++17](https://img.shields.io/badge/C%2B%2B-17%2B-blue.svg)]()
[![Header-only](https://img.shields.io/badge/header--only-yes-brightgreen.svg)](aces.h)

A header-only C++ sorting library optimized for **nearly sorted / structured** data, while still holding its own against `std::sort` on fully random data.

- A single header file, [`aces.h`](aces.h); C++17 or later; standard library only, with nothing to compile or link
- The unstable `sort` automatically detects data shape (trend, runs, duplicate density, pipe organ) and selects the best path
- The stable `stable_sort` uses LSD radix sort for integral keys and natural-run merging (ping-pong + galloping) for everything else
- `stable_sort_inplace` has the same semantics but uses only a small buffer of at most 64 KB; pass `0` for fully zero-allocation operation
- **Multithreaded APIs added in 1.23.0**: `parallel_sort` / `parallel_stable_sort` use chunk sorting plus a parallel merge tree. Since 1.24.0, long-run pipe-organ data is handed back to the serial O(n) specialized path at the parallel entry point (the stable API uses parallel run merging only when N ≥ 4M); unstructured integral data uses parallel radix sort
- Also provides `partial_sort` / `nth_element`

Current version **1.24.6**; see [CHANGELOG.md](CHANGELOG.md) for changes.

---

## Table of Contents

- [Quick Start](#quick-start)
- [API](#api)
- [Parallel API](#parallel-api)
- [C API / Shared Library](#c-api--shared-library)
- [sort Routing Strategy](#sort-routing-strategy)
- [stable_sort Routing Strategy](#stable_sort-routing-strategy)
- [Performance](#performance)
- [Project Structure and Build](#project-structure-and-build)
- [Correctness and Usage Limits](#correctness-and-usage-limits)
- [FAQ](#faq)

---

## Quick Start

Copy `aces.h` into your project and include it directly:

```cpp
#include "aces.h"
#include <vector>

std::vector<int> v = {5, 3, 8, 1, 9, 2};

aces::sort(v.begin(), v.end());                    // unstable, optimized for nearly sorted data
aces::stable_sort(v.begin(), v.end());             // stable
aces::sort(v.begin(), v.end(), std::greater<>{});  // custom comparator

aces::parallel_sort(v.begin(), v.end());           // multithreaded, automatic thread count
aces::parallel_stable_sort(v.begin(), v.end());    // multithreaded and stable
```

Compile without linking any library:

```bash
g++ main.cpp -o main -std=c++17 -O2
```

When using the parallel APIs, link pthread on Linux (no extra option is needed on Windows):

```bash
g++ main.cpp -o main -std=c++17 -O2 -pthread
```

See [`examples/basic.cpp`](examples/basic.cpp) for more usage.

### Using CMake

```cmake
# Option 1: add_subdirectory, then link
add_subdirectory(third_party/ACES)
target_link_libraries(your_target PRIVATE ACES::aces)

# Option 2: install, then find_package
#   cmake -B build -DACES_BUILD_EXAMPLES=OFF -DACES_BUILD_TESTS=OFF -DACES_BUILD_BENCHMARK=OFF
#   cmake --install build --prefix <prefix>
find_package(ACES REQUIRED)
target_link_libraries(your_target PRIVATE ACES::aces)
```

`ACES::aces` propagates the thread dependency to consumers through `Threads::Threads`.

---

## API

| API | Stability | Implementation | Notes |
|------|-----------|----------------|-------|
| `aces::sort(first, last [, comp])` | Unstable | Shape detection + merge/quicksort | Primary API; significant speedups on nearly sorted data |
| `aces::stable_sort(first, last [, comp])` | **Stable** | Radix sort / natural-run merge | LSD radix sort for integral keys, merge for everything else |
| `aces::stable_sort_inplace(first, last [, comp [, buffer_bytes]])` | **Stable** | Small-buffer adaptive merge | Up to 64 KB of heap buffer by default; `buffer_bytes = 0` means zero allocation (O(n log²n)) |
| `aces::stable_sort_inplace(first, last, comp, buffer_bytes, mr)` | **Stable** | As above, buffer from `std::pmr::memory_resource*` | Custom memory pool; `mr = nullptr` falls back to `std::stable_sort` |
| `aces::parallel_sort(first, last [, comp [, threads]])` | Unstable | Parallel radix / chunk + merge tree | Multithreaded version; `threads = 0` means automatic |
| `aces::parallel_stable_sort(first, last [, comp [, threads]])` | **Stable** | As above, merge preserves stability | Multithreaded version; element-for-element identical to `stable_sort` |
| `aces::partial_sort(first, mid, last [, comp])` | Unstable | Heap | `[first, mid)` holds the k smallest elements in sorted order |
| `aces::nth_element(first, nth, last [, comp])` | Unstable | Introselect | `nth` holds the n-th smallest element |
| `aces::release_buffer<T>()` | — | — | Releases the temporary buffer cached by this thread for that type |
| `aces::version()` | — | — | Returns the version string |

Every serial API has overloads with and without `comp` (defaulting to `std::less<>`); the parallel APIs also have overloads that take an explicit thread count (see the next section).

**C++20 also provides range overloads with projection support**, with semantics identical to the iterator versions:

```cpp
std::vector<Record> v = ...;
aces::sort(v);                                     // pass a range, no begin/end
aces::stable_sort(v, std::less<>{}, &Record::key); // projection: compare a member directly
aces::stable_sort_inplace(v, std::less<>{}, &Record::key);
aces::stable_sort_inplace(v, std::size_t{0});      // range + buffer budget
```

The projection argument accepts a pointer to member data, a pointer to member function, or any callable (internally invoked with `std::invoke`). `partial_sort` / `nth_element` have no range overloads because they need an extra `mid` / `nth` iterator; the parallel APIs currently provide iterator overloads only.

**`std::pmr`**: the small buffer used by `stable_sort_inplace` can be allocated from a `memory_resource` you supply:

```cpp
std::pmr::monotonic_buffer_resource pool;
aces::stable_sort_inplace(v.begin(), v.end(), comp,
                          aces::STABLE_INPLACE_BUFFER_BYTES, &pool);
```

---

## Parallel API

### Usage

```cpp
std::vector<int> v = ...;
aces::parallel_sort(v.begin(), v.end());                  // automatic thread count
aces::parallel_sort(v.begin(), v.end(), std::greater<>{});// custom comparator
aces::parallel_sort(v.begin(), v.end(), std::less<>{}, 8); // explicitly 8 threads

aces::parallel_stable_sort(v.begin(), v.end());           // stable, automatic thread count
aces::parallel_stable_sort(v.begin(), v.end(), comp, 4);  // stable, 4 threads
```

`threads = 0` (the default) means automatic: start from `std::thread::hardware_concurrency()`, then converge using `PARALLEL_MAX_THREADS` (64) and the rule that each thread must get at least `PARALLEL_MIN_CHUNK` (128K) elements. An explicitly supplied thread count is subject to the same two limits.

### Routing

The parallel APIs do not simply split the serial algorithms across threads; they first detect the data shape:

```
Size < PARALLEL_MIN_SIZE (256K) or threads converge to 1 → serial implementation
Already ascending                                        → return immediately
Strictly descending                                      → reverse the whole range
Long-run pipe-organ data (sampling confirms very few runs) → serial O(n) specialized path
                                                           (the stable API uses parallel run merging when N ≥ 4M)
Unstructured + integral + default less                    → parallel LSD radix sort
Everything else (nearly sorted / non-integral / custom comparator) → serial chunk sort + parallel merge tree
```

**Parallel radix sort.** Each pass has three steps: each thread counts the buckets in its own chunk; each thread's bucket start offsets are aggregated (global start + sum of preceding chunks); each thread scatters its chunk into the destination array. Scattering proceeds left-to-right within a thread and chunks are ordered across threads, so equal-key elements keep their original relative order and stability matches the serial radix sort. When the value domain is very narrow (many duplicates), the high-order passes are identity transforms and the serial version needs only one pass at memory-bandwidth saturation; in that case the parallel version cannot recoup thread overhead and automatically hands the work back to serial.

**Chunking + merge tree.** Split the range into p segments, sort each with the best serial path (pdqsort / natural-run merge), then perform ⌈log₂p⌉ rounds of pairwise adjacent merges. Within a round, the read/write ranges of each merge pair do not overlap, so no locks are needed. Source and destination ping-pong between the array and the buffer, costing only 2n memory accesses per round.

**Long-run data is handed back to serial (faster in practice).** A pipe organ has only two very long runs; the serial `sort_impl` / `stable_sort_impl` already has a specialized O(n) path that reverses the whole range and then merges in place. Splitting it in parallel requires first allocating an n-element buffer and then dividing that merge across threads; scheduling and data movement do not pay off: the parallel run merge in 1.24.0 reached only 0.59x of serial for `parallel_sort` at N=1e7. Therefore `parallel_sort` calls the serial implementation directly for this shape; `parallel_stable_sort` keeps the parallel run merge only for N ≥ 4,000,000 (where it is about 1.1–1.2x faster than serial) and falls back to serial below that.

The preliminary decision uses **sampled run counting**: check direction changes once every 256 elements, so n/256 accesses distinguish "2 long runs" from "fragmented runs of a perturbed pipe organ". Perturbed data has far more runs than the threshold and still goes through chunking + merge tree (measured 2.2–3.5x faster than serial), so it will not be misrouted to serial.

### Stability and Consistency

- `parallel_stable_sort` is **element-for-element identical** to `stable_sort` (and equally stable)
- `parallel_sort` only guarantees sortedness (unstable). For integral data with default `less` and no structure it uses radix sort, making it an order of magnitude faster than the serial `sort`'s pdqsort

### Memory

- Radix path: one n-element buffer
- Merge-tree path: one n-element buffer, plus a `thread_local` buffer of at most n/p per worker thread
- Natural-run path: one n-element merge buffer
- Worker threads are created temporarily and reclaimed when the call ends; no thread pool persists. Parallelism is never nested (workers run the serial implementation)

### Exceptions and Fallbacks

| Situation | Behavior |
|-----------|----------|
| Non-contiguous range (e.g. `std::deque`), length > `INT_MAX`, re-entry from a comparator | Fall back to `std::sort` / `std::stable_sort` |
| O(n) buffer allocation failure | Silently fall back to the serial implementation; no exception is thrown to the caller |
| Comparator throws in a worker thread | The exception is caught and rethrown in the calling thread; the element multiset is unchanged |
| Thread creation failure (e.g. thread limit exhausted) | Unstarted chunks are completed sequentially by the main thread; the result is correct, only parallelism is reduced |
| aces API called again from within a comparator | The inner call falls back to the std implementation and does not reuse the outer buffer |

### Performance

The parallel APIs should only be compared with **parallel implementations**. The reference below is GCC's GNU parallel mode (`__gnu_parallel::sort` / `__gnu_parallel::stable_sort`, OpenMP, 20 threads), at N=1e7 with `int` and `-O3`, measured alternately in the same process. `vs reference` = reference parallel time / ACES parallel time; greater than 1 means ACES is faster.

| Scenario | ACES `parallel_sort` | GNU parallel sort | vs reference | ACES `parallel_stable_sort` | GNU parallel stable | vs reference |
|------|----------------------|-------------------|---------|-----------------------------|---------------------|---------|
| Fully random | **39.6 ms** | 115.8 ms | **2.92x** | **37.4 ms** | 111.8 ms | **2.99x** |
| Fully sorted | **2.5 ms** | 20.6 ms | **8.11x** | **2.5 ms** | 23.2 ms | **9.16x** |
| Nearly sorted (1% swaps) | **54.6 ms** | 57.7 ms | 1.06x | 45.7 ms | **29.1 ms** | 0.64x |
| Highly sorted (0.1% swaps) | **41.3 ms** | 64.7 ms | 1.57x | 34.2 ms | **27.8 ms** | 0.81x |
| Fully reversed | **4.2 ms** | 18.8 ms | **4.47x** | **3.6 ms** | 23.9 ms | **6.61x** |
| Many duplicates (100 values) | **22.3 ms** | 48.0 ms | 2.15x | **22.7 ms** | 60.1 ms | 2.65x |
| Few duplicates (10 values) | **16.9 ms** | 32.7 ms | 1.94x | **18.7 ms** | 44.5 ms | 2.38x |
| Sawtooth (period=4) | **18.3 ms** | 33.4 ms | 1.82x | **20.0 ms** | 39.1 ms | 1.95x |
| pipe organ | **9.7 ms** | 20.4 ms | **2.10x** | **11.7 ms** | 24.1 ms | **2.07x** |
| Perturbed pipe organ (0.1%) | **42.6 ms** | 60.0 ms | 1.41x | 42.9 ms | **28.7 ms** | 0.67x |
| Perturbed pipe organ (1%) | **45.3 ms** | 54.8 ms | 1.21x | 43.2 ms | **32.7 ms** | 0.76x |

Key points:

- **ACES clearly leads on unstructured data**: `parallel_sort` is 1.8–2.9x faster on random, duplicate-heavy and sawtooth data (parallel LSD radix sort avoids comparisons), and `parallel_stable_sort` is 1.9–3.0x faster
- **Even larger leads on sorted / reversed data (4.5–9.2x)**: ACES uses an O(n) scan to return immediately or reverse the whole range, while the reference still runs the full parallel merge pipeline
- **About 2.1x faster on pipe organ**: this long-run shape is handed to the serial O(n) specialized path (reverse the whole range + in-place merge), matching ACES serial time (9.7 ms vs 9.6 ms) but still far faster than GNU's parallel merge. The parallel run merge was only 0.27x of serial at N=5e5; this was fixed in 1.24.5
- **The stable group still trails on nearly sorted and perturbed pipe-organ data (0.64–0.81x)**: GNU parallel mode uses parallel **multi-way** merging, so long-run data needs only a few passes; ACES's chunk + binary merge tree needs ⌈log₂p⌉ full passes at 2n accesses each, which dominates on structured data
- Relative to the ACES **serial** APIs, `parallel_sort` is about 19x faster on random data and 5–9x on duplicate-heavy data; `parallel_stable_sort` is about 3x on random and nearly sorted data (same 20-thread machine)
- These are single-machine, single-compiler, 20-thread results; thread count, memory bandwidth and compiler implementation all change the magnitudes. In particular, ratios near 1 such as "nearly sorted" should not be quoted across environments

> The ACES numbers in the table come from one run, with the reference implementation measured alternately in the same process. The benchmark can be reproduced on any machine; compilers without GNU parallel mode fall back to the chunked parallel merge in `benchmark/reference_sorts.h` as the reference.

---

## C API / Shared Library

In addition to including the header directly, ACES can be built as a shared library for C, C#, Python (ctypes), Rust and other callers. C++ projects are still encouraged to use `aces.h`: templates are inlined at the call site and comparators do not degrade to indirect calls, which is usually faster.

### Build

```bash
cmake -B build -DACES_BUILD_DLL=ON -DACES_BUILD_EXAMPLES=OFF \
      -DACES_BUILD_TESTS=OFF -DACES_BUILD_BENCHMARK=OFF
cmake --build build --config Release
```

The output is `aces.dll` plus an import library (MinGW generates `libaces.dll.a`; MSVC needs a `.lib`). Without CMake:

```bash
g++ -O3 -std=c++17 -DACES_DLL_EXPORTS -shared -static-libgcc -static-libstdc++ \
    -I. dll/aces_dll.cpp -o aces.dll -Wl,--out-implib,libaces.dll.a
```

### API

[`dll/aces_dll.h`](dll/aces_dll.h) exports C functions for four types via explicit instantiation, named `aces_<operation>_<type>` with type suffixes `i32` / `i64` / `f32` / `f64`:

| Operation | Description |
|------|------|
| `aces_sort_*` | Unstable sort, optimized for nearly sorted data |
| `aces_stable_sort_*` | Stable sort |
| `aces_stable_sort_inplace_*` | Stable, small-buffer in-place merge (zero allocation when `buffer_bytes = 0`) |
| `aces_partial_sort_*` | `[0, k)` holds the k smallest elements in sorted order |
| `aces_nth_element_*` | Places the n-th smallest element at `nth` |
| `aces_release_buffer_*` | Releases the per-thread buffer for that type |
| `aces_version()` | Version string |

```c
#include "aces_dll.h"

int32_t v[] = {5, 3, 9, 1};
aces_sort_i32(v, 4, NULL);             /* NULL = ascending */
aces_stable_sort_i32(v, 4, my_cmp);    /* custom comparator: return nonzero for a < b */
```

### Limits

- Only contiguous pointer ranges are accepted; iterators and non-contiguous containers are not supported
- Invalid arguments (`data == NULL`, `n < 2`, `k == 0` or `k > n`, `nth >= n`) return safely and leave the array unchanged; this API does not return error codes
- C++ exceptions never cross the `extern "C"` boundary: exceptions thrown by a comparator are swallowed and the array may be left partially sorted
- Comparators are C function pointers and cannot be inlined, so this is somewhat slower than the header-only version
- Only the four types listed above are exported; for other types, use `aces.h` directly
- The parallel APIs are not exported to the C API (thread counts and exception semantics do not cross language boundaries cleanly)
- When statically linking `dll/aces_dll.cpp`, define `ACES_DLL_STATIC` to drop dllimport/dllexport decorations; CMake's `aces_c_api_tests` target uses this approach for regression testing

---

## sort Routing Strategy

`aces::sort` is not one-size-fits-all; it first samples the data to determine its shape:

```
detect_trend sample (first 200 elements)
├─ Strongly descending → reverse the whole range, then continue as strongly ascending
├─ Highly ordered → HIGH_ORDER path
│   ├─ pipe-organ structure detected → reverse the second half, force merge
│   └─ run counting (single O(n) pass)
│       ├─ runs == 1 → already sorted, return immediately
│       ├─ runs ≤ n/1000 or a very long run exists → natural merge
│       └─ runs too fragmented → fall back to pdqsort
└─ Other → pdqsort, with the partition scheme chosen by duplicate density
    ├─ Many duplicates → three_way_partition (DNF three-way)
    └─ Few duplicates → two-way partition (with already_partitioned early exit)
```

Several key design points:

**Merging uses ping-pong.** Adjacent rounds alternate between the original array and a temporary buffer, costing only 2n accesses per round; only the final round, if it lands in the buffer, copies everything back once. This is about 40% faster than the traditional "copy back into place every round" approach with 3n accesses.

**pdqsort has two partition schemes, selected by data characteristics.** DNF three-way partitioning excels on duplicate-heavy data, but it cannot report that a range is already partitioned around the pivot, so nearly sorted data recurses fully at every level. Two-way partitioning can return `already_partitioned`, which, combined with `partial_insertion_sort`, enables substantial early exits on nearly sorted data. Measured at N=1e7 with highly ordered data: two-way 51.9 ms, DNF 205.2 ms. Therefore a 64-point sample counting adjacent equal pairs routes to DNF only when duplicates are dense.

**A very long run is a strong signal to merge.** Looking only at the run count misclassifies perturbed pipe organs: their run structure is almost the same as highly ordered data (about 20,000 fragmented runs), but after reversing the second half, the two halves' value ranges completely overlap and two-way quicksort produces pathological partitions (316 ms vs 113 ms for merge). The router therefore accepts both "a run of at least n/16 exists" and "pipe-organ structure detected" as merge conditions.

---

## stable_sort Routing Strategy

`aces::stable_sort` likewise detects the shape first, then chooses between comparison-based merging and integral radix sort:

```
Already ascending → return immediately
Sample the first 1024 adjacent pairs to estimate the descent ratio
├─ All sampled pairs descending → full strictly-descending check → reverse the whole range
└─ Everything else
    ├─ Integral + default less, and (size ≤ 65536 or unstructured) → LSD radix sort (stable)
    └─ Everything else (large but structured / custom comparator / non-integral) → natural-run merge + ping-pong
         └─ Buffer allocation failure → stable_sort_inplace (try the 64 KB small buffer, then zero-allocation fallback)
```

**Radix sort is stable and applies only to integral keys.** LSD radix sort scatters from left to right, so equal-key elements preserve their original relative order and stability comes for free. It is enabled when the value type is integral and the comparator is exactly the default `std::less`:

- 11 bits per pass, so a 32-bit key needs only 3 passes (8-bit digits would need 4)
- One read pass gathers bucket counts for all passes, eliminating separate counting reads in later passes
- If all keys fall into a single bucket in a pass (very narrow domain, e.g. only 10 distinct values), that pass is an identity transform and is skipped

**Merging is cheaper on structured data.** Radix sort has a fixed number of passes and its cost is independent of data shape; merging can move ordered segments wholesale instead of comparing element by element on nearly sorted data or data containing long monotone runs (pipe organ). A 1024-point sample estimates the ratio of descending adjacent pairs and detects a long monotone prefix at the start: unstructured data (random, duplicate-heavy, sawtooth) uses radix sort, structured data uses merging.

**Galloping is enabled only when it is worth it.** Galloping uses one binary search to move an entire run of consecutive elements taken from the same side at once, which helps a lot on structured data; however, it maintains a count and a branch for every element. Whether a merge pass enables galloping is decided by two cheap signals:

- Sampled descending-adjacent-pair ratio < 0.30 (nearly sorted or clustered duplicates such as sawtooth)
- Detected run count ≤ n/24 (long-run data such as pipe organ and its perturbed forms)

When neither holds (random, uniformly repeated values), the pass uses plain element-by-element merging without counting.

**The in-place version, `stable_sort_inplace`.** Same stable semantics, but it uses at most one small buffer capped at **64 KB** (`STABLE_INPLACE_BUFFER_BYTES`): when merging after divide-and-conquer, if either side fits entirely in the buffer, it is copied there and merged linearly; if both sides exceed the buffer, split the longer side in half, binary-search the split point in the other, rotate and recurse. Passing `buffer_bytes = 0` explicitly performs no allocation at all and degrades to the pure-rotation version (O(n log²n), with only the call stack as extra space). It is also the fallback path for `stable_sort`.

**Insertion sort uses `std::upper_bound`.** Using `lower_bound` for binary insertion would place a new element before equal elements and immediately break stability (a bug fixed in 1.17.0).

---

## Performance

The following are cross-comparisons of the **serial APIs**. N = 10,000,000, `int`, GCC `-O3`. Each value is the fastest of several runs; data copying is excluded from timing, and correctness checks run outside the timed region. Raw output is in microseconds; the tables below convert to milliseconds.

### sort (unstable, four-algorithm comparison)

| Scenario | ACES | std::sort | pdqsort | timsort | vs std | vs pdq |
|------|------|-----------|---------|---------|--------|--------|
| Fully random | 528.6 ms | 539.9 ms | **528.3 ms** | 741.6 ms | 1.02x | 1.00x |
| Fully sorted | **2.04 ms** | 71.1 ms | 46.9 ms | 5.38 ms | **34.8x** | **23.0x** |
| Nearly sorted (1% swaps) | 72.1 ms | 85.4 ms | **66.8 ms** | 98.3 ms | 1.18x | 0.93x |
| Highly sorted (0.1% swaps) | 53.5 ms | 73.4 ms | **49.7 ms** | 64.9 ms | 1.37x | 0.93x |
| Fully reversed | **3.20 ms** | 45.7 ms | 50.3 ms | 6.75 ms | **14.3x** | **15.7x** |
| Many duplicates (100 values) | **149.6 ms** | 202.1 ms | 152.3 ms | 390.8 ms | 1.35x | 1.02x |
| Few duplicates (10 values) | **82.1 ms** | 129.5 ms | 88.2 ms | 292.8 ms | 1.58x | 1.07x |
| Sawtooth (period=4) | **44.9 ms** | 104.2 ms | 70.3 ms | 236.4 ms | 2.32x | 1.56x |
| pipe organ | **7.96 ms** | 450.5 ms | 141.0 ms | 9.75 ms | **56.6x** | **17.7x** |
| Perturbed pipe organ (0.1%) | 70.3 ms | 281.3 ms | 141.8 ms | **65.6 ms** | 4.00x | 2.02x |
| Perturbed pipe organ (1%) | **98.2 ms** | 280.9 ms | 174.8 ms | 101.7 ms | 2.86x | 1.78x |

Key points:

- All 11 cases are no slower than `std::sort`; pipe organ reaches 56x and fully sorted 35x, which are order-of-magnitude differences
- Fully random is on par with pdqsort (1.00x) and 2% faster than `std::sort`
- "Nearly sorted / highly sorted" trails pdqsort by about 7%, due to the fixed overhead of shape detection and duplicate-density sampling

### stable_sort (stable)

| Scenario | ACES | std::stable_sort | timsort | vs std | vs tim |
|------|------|------------------|---------|--------|--------|
| Fully random | **106.1 ms** | 850.0 ms | 1006.6 ms | **8.01x** | 9.49x |
| Fully sorted | **2.59 ms** | 73.1 ms | 6.94 ms | **28.17x** | 2.67x |
| Nearly sorted (1% swaps) | 148.7 ms | **112.6 ms** | 137.3 ms | 0.76x | 0.92x |
| Highly sorted (0.1% swaps) | 54.0 ms | 94.7 ms | 88.0 ms | **1.75x** | 1.63x |
| Fully reversed | **4.47 ms** | 103.4 ms | 7.96 ms | **23.15x** | 1.78x |
| Many duplicates (100 values) | **19.5 ms** | 405.0 ms | 529.0 ms | **20.82x** | 27.20x |
| Few duplicates (10 values) | **17.5 ms** | 285.4 ms | 392.3 ms | **16.27x** | 22.37x |
| Sawtooth (period=4) | **18.8 ms** | 223.2 ms | 331.0 ms | **11.84x** | 17.56x |
| pipe organ | 12.5 ms | 94.5 ms | **12.2 ms** | **7.56x** | 0.97x |
| Perturbed pipe organ (0.1%) | **53.5 ms** | 109.8 ms | 86.9 ms | **2.05x** | **1.63x** |
| Perturbed pipe organ (1%) | 146.4 ms | **127.5 ms** | 141.5 ms | 0.87x | 0.97x |

> The table above is for `int` + default `std::less`, where the radix path is used. With a custom comparator or a non-integral value type, `stable_sort` uses natural-run merging: strongly structured data still leads, while random and uniformly repeated values are close to `std::stable_sort`.

### stable_sort_inplace (stable, small-buffer in-place merge)

The result is element-for-element identical to `stable_sort`, but only one small buffer capped at **64 KB** is allocated. Measured at N=1e7 with `int` (single run, with concurrent load on the machine; consider only the ratios):

| Scenario | 64 KB buffer | vs std | Zero allocation (0) | vs std |
|------|-----------|--------|-----------|--------|
| Fully random | **957 ms** | 0.88x | 3016 ms | 0.28x |
| Fully sorted | **2.6 ms** | **29.6x** | 2.6 ms | **29.6x** |
| Nearly sorted (1% swaps) | **134 ms** | 0.82x | 249 ms | 0.44x |
| Highly sorted (0.1% swaps) | **90.7 ms** | 1.03x | 132 ms | 0.71x |
| Fully reversed | **4.3 ms** | **23.9x** | 3.6 ms | **28.6x** |
| Many duplicates (100 values) | **468 ms** | 0.84x | 1380 ms | 0.28x |
| Few duplicates (10 values) | **323 ms** | 0.85x | 828 ms | 0.33x |
| Sawtooth (period=4) | **241 ms** | 0.93x | 495 ms | 0.45x |
| pipe organ | **68.7 ms** | 1.36x | 180 ms | 0.52x |
| Perturbed pipe organ (0.1%) | **119 ms** | 0.89x | 248 ms | 0.43x |
| Perturbed pipe organ (1%) | **146 ms** | 0.85x | 354 ms | 0.35x |

- The default path has essentially caught up with `std::stable_sort`: 9 of 11 cases fall in 0.82x–1.03x, and pipe organ is 36% faster
- Buffer benefit saturates after 16 KB, hence the 64 KB default
- The already-sorted and strictly-descending fast paths still give over 20x on those shapes, independent of the buffer budget

### partial_sort / nth_element

`partial_sort` (select the smallest 0.1%) is essentially on par with `std::partial_sort`: except for "nearly sorted" at 0.83x, the other 10 cases are between 0.93x and 1.06x. Both implementations are heap-based.

`nth_element` (select the median) is 5–8x faster on the structured pipe-organ family (10.7 ms vs 83.4 ms) and 8%–12% faster on fully random and sawtooth data; it is 10%–31% slower on highly sorted and duplicate-heavy data.

### Value Types and Comparators

The two groups above use `int` + default `std::less`. With other value types the radix path is unavailable and comparison sorting is used instead. Measured at N=1e5 (microseconds):

| Type / comparator | Scenario | ACES sort | std sort | ACES stable | std stable |
|---|---|---|---|---|---|
| `long long` / less | Fully random | 8737 | **6917** | **1826** | 8323 |
| `double` / less | Fully random | **8734** | 9127 | **9576** | 9770 |
| `std::string` / less | Fully random | **30494** | 31596 | **32890** | 33383 |
| `Record` / by key | Fully random | 7757 | **7416** | **9797** | 8433 |
| `int` / `greater<>` | Fully random | **6735** | 7426 | 9860 | **9231** |
| `int` / by low 8 bits | Fully random | **4343** | 5167 | 7336 | **6305** |
| `std::string` / less | pipe organ | **2144** | 48020 | **14552** | 17623 |
| `Record` / by key | Fully sorted | **41** | 1231 | **42** | 810 |

Bold marks only the smaller number in that run; it is **not** a cross-environment conclusion:

- **The advantage on structured data is independent of value type**: `std::string` pipe organ is still more than an order of magnitude faster
- **On fully random data, `sort` vs `std::sort` has no stable direction**: across configurations the ratio swings between 0.98x and 1.14x
- **The non-integral path of `stable_sort` is close to `std::stable_sort`**, landing in the inconclusive 0.8x–1.2x band
- **Only the radix path has a stable advantage**: for `int` + default `std::less` on unstructured data, every configuration is more than 10x faster

### antiqsort Adversarial Inputs

Constructed following McIlroy's "A Killer Adversary for Quicksort": the data is not generated in advance; instead, unfixed elements are assigned values at comparison time so that the comparison sequence is the worst case for the algorithm under test. n=20000:

| Algorithm | Time | Comparisons | Multiple of n·log₂n |
|---|---|---|---|
| naive_qsort (no bad-partition detection, reference) | 280.4 ms | 199 990 000 | 700x (= n²/2) |
| **ACES `sort`** | **1.51 ms** | **481 389** | **1.7x** |
| `std::sort` | 2.14 ms | 879 334 | 3.1x |
| **ACES `stable_sort`** | **0.34 ms** | **270 173** | **0.9x** |
| `std::stable_sort` | 0.48 ms | 276 533 | 1.0x |

The naive quicksort is driven precisely to n²/2 comparisons, showing the adversary is effective; ACES's bad-partition counter (fall back to heapsort after 3) brings it solidly back to O(n log n). The test asserts an upper bound of `30·n·log₂n` to prevent future changes from reintroducing quadratic behavior.

### Adversarial Data Targeting Routing Heuristics

antiqsort attacks the whole class of comparison sorts, whereas ACES complexity mainly comes from sampling in the routing heuristics. Since sampling covers only a small fraction of the data, tiny modifications can trick the algorithm onto the wrong path. `benchmark/adversarial.cpp` constructs each of these inputs and reports both the adversarial data and a control with the adversarial feature removed, measured in the same process. "Cost" = adversarial time / control time.

sort, N=1e6 (two runs; ratios reproducible):

| Scenario | Heuristic attacked | ACES (us) | pdqsort | std (us) | vs pdq | vs std | Cost |
|---|---|---|---|---|---|---|---|
| pipe-organ misclassification | >0.6 descending pairs after midpoint → forced fragmented-run merge (descending segment 300 / 150) | 86633~89333 / 84232~86706 | 60180~62124 | 61832~66585 | **0.68x~0.74x** | 0.69x~0.79x | **1.37x~1.49x** |
| Duplicate-sampling spoof → DNF | 40 sampled points with equal neighbors ⇒ "duplicate-heavy" | 11448 / 11596 | 9443 / 10751 | 12674 / 12374 | **0.82x~0.93x** | 1.07x~1.11x | **1.90x~2.03x** |
| Trend-sampling spoof | `detect_trend` only looks at the first 200 pairs | 61789 / 63078 | 57464 / 60003 | 62600 / 64427 | 0.93x~0.95x | 1.01x~1.02x | 1.07x~1.08x |
| Descending-prefix spoof | First 200 descending → reverse whole range, then re-enter high-order path | 65916 / 67825 | 61903 / 66111 | 65094 / 67182 | 0.91x~1.00x | 0.99x | 1.02x~1.10x |
| Fragmented runs exactly at threshold | run count = n/1000 triggers natural merge | 42775 / 41725 | 42573 / 43682 | 49765 / 49514 | 1.00x~1.05x | 1.16x~1.19x | 0.89x~0.90x (**heuristic correct**) |

stable_sort, N=4e6 (timsort as the like-for-like reference):

| Scenario | Heuristic attacked | ACES (us) | vs tim | vs std | Cost |
|---|---|---|---|---|---|
| 8192 monotone prefix | Old heuristic `has_long_monotone_prefix` had a fixed 8192 cap | 25078 / 20202 | 15.5x / 19.3x | 12.8x / 15.7x | 1.01x / 0.95x |
| 4096 monotone prefix | Prefix halved to test margin | 22723 / 20747 | 17.3x / 18.6x | 13.9x / 15.3x | 1.05x / 0.77x |
| 1024 sampled pairs fixed | Fix each of 1024 equally spaced adjacent pairs to ascending order | 23423 / 22980 | 16.9x / 17.1x | 13.7x / 13.9x | 1.05x / 1.09x |
| 2048 sampled pairs fixed | More sampling points modified | 22059 / 20644 | 17.9x / 18.8x | 14.6x / 15.4x | 0.99x / 0.90x |
| 16384 sampled pairs fixed | 16x sampling points, approaching a full scan | 21846 / 20928 | 18.0x / 18.6x | 14.4x / 15.2x | 0.93x / 1.04x |

Three conclusions:

1. **The sampling heuristics of `stable_sort` are no longer a weakness**: `run_structure_gate` makes sampling a candidate filter only, with the real run count as the final decision; `near_sorted_verified` uses prefix-wise early exit to reduce the verification scan to a few hundred elements. Adversarial cost drops to 0.77x–1.09x (noise level), while still achieving 13x–19x over `std::stable_sort`.
2. **The pipe-organ detection and duplicate-density sampling of `sort` can still be spoofed**; once misled, it loses to pdqsort (cost 1.37x–1.49x / 1.90x–2.03x). The `sort` side has not yet been tightened.
3. **Trend sampling and the run-count threshold are not weaknesses**: misleading them costs only 4%–8%, and when the run count exactly reaches the threshold, merging is actually 0%–2% faster than pdqsort.

All adversarial data passes correctness checks (sortedness plus element-for-element comparison with a pre-sorted reference); here the issue is "slower", not "sorting incorrectly".

### Measurement Environment and Variance

**These numbers describe one machine and one compiler only.** The machine was Windows + GCC 16.1.0 (MSYS2 UCRT64), `-O3`; the parallel APIs were measured on 20 hardware threads. Changing compilers, optimization levels or CPUs will change magnitudes and may even flip directions for small differences.

**Statistical method.** Each case is warmed up twice, sampled three times, and the **median** is reported. A timing unit consists of multiple copies; the total memory budget is 16 MB (8 MB for the type matrix), and copying and correctness checks are outside the timed region. The old method discarded samples below one quarter of the median and then took the minimum, which was systematically low; it has been replaced by the median. Correctness checks verify both sortedness and the element multiset, so "make elements smaller and then sort" cannot slip through.

The same comparison code was run twice under each of four configurations (`-O2`, `-O3`, each with and without `-march=native`), at N=1e5:

| Combination | Ratio range | Conclusion? |
|---|---|---|
| `sort`: `int` fully random | 0.98x ~ 1.10x | No; direction flips |
| `sort`: `long long` fully random | 1.01x ~ 1.14x | No; magnitude unstable |
| `sort`: `Record` fully random | 0.97x ~ 1.12x | No; direction flips |
| `sort`: `int` + `greater<>` fully random | 0.99x ~ 1.12x | No; direction flips |
| `sort`: `int` + comparison by low 8 bits | 1.19x ~ 1.26x | Yes; stable lead of about 20% |
| `stable_sort`: `int` nearly sorted 1% | 0.72x ~ 0.99x | Direction consistent, magnitude not quotable |
| `stable_sort`: `int` + `greater<>` fully random | 0.78x ~ 0.96x | Direction consistent, magnitude not quotable |
| `stable_sort`: `int` with 10 repeated values | 13.3x ~ 16.3x | Yes; order-of-magnitude lead |

**Concurrent load matters more than the compiler.** With the same code and configuration, `sort` on fully random data took 706 ms with background tasks running and 527 ms on an idle machine, a 34% difference. The parallel APIs are even more sensitive to load (available cores directly affect chunking).

Interpretation rule: **do not draw conclusions when the ratio is between 0.8x and 1.2x**; only order-of-magnitude differences, or differences with a structural cause (radix sort avoids comparisons, shape detection skips an already-sorted region), can be considered cross-environment conclusions. The stable conclusions retained are:

1. For `int` + default `std::less` on unstructured data, `stable_sort` uses radix sort and is more than an order of magnitude faster
2. On structured data such as nearly sorted and pipe-organ inputs, `sort` is several times to tens of times faster than `std::sort`
3. Under antiqsort adversarial input, ACES stays at O(n log n)
4. The speedups of the multithreaded APIs on random / duplicate-heavy data are order-of-magnitude (radix sort + chunking) and are not affected by ratio noise

---

## Project Structure and Build

```
ACES/
├── aces.h                  # The library itself, a single header
├── CMakeLists.txt          # Optional: CMake integration, examples and tests
├── .github/workflows/
│   └── ci.yml              # Linux GCC/Clang × C++17/20 + ASan/UBSan
├── examples/
│   └── basic.cpp           # Usage examples
├── tests/
│   └── test_aces.cpp       # Assertion-based tests: shape × type × size matrix for every route + robustness
├── benchmark/
│   ├── benchmark.cpp       # Comparison benchmark (6 sorting APIs + value types/comparators + antiqsort)
│   ├── reference_sorts.h   # Reference implementations: pdqsort / timsort / naive_qsort / chunked parallel merge
│   ├── antiqsort.h         # Adversarial input generator (tests/benchmark only)
│   └── adversarial.cpp     # Benchmark of adversarial data targeting routing heuristics
├── CHANGELOG.md
├── LICENSE
└── README.md
```

### CMake Build

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build

ctest --test-dir build --output-on-failure   # run tests
./build/aces_example                         # run the example
./build/aces_benchmark                       # run the benchmark
```

Unneeded targets can be disabled with `-DACES_BUILD_EXAMPLES=OFF -DACES_BUILD_TESTS=OFF -DACES_BUILD_BENCHMARK=OFF`.

Strict warnings are enabled by default for tests, benchmarks and examples (`-Wall -Wextra -Wpedantic -Wshadow`, `/W4` on MSVC) and can be disabled with `-DACES_WARNINGS=OFF`; warning options apply only to this repository's development targets and are not propagated to consumers. On GCC/Clang you can additionally build an ASan+UBSan version with `-DACES_ENABLE_SANITIZERS=ON`:

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug -DACES_ENABLE_SANITIZERS=ON -DACES_BUILD_BENCHMARK=OFF
cmake --build build -j && ctest --test-dir build --output-on-failure
```

The repository includes `.github/workflows/ci.yml`: four build/test combinations on Linux (GCC/Clang × C++17/C++20), plus one Clang ASan+UBSan job.

### Direct Compilation (No CMake)

```bash
g++ examples/basic.cpp   -I. -o basic   -std=c++17 -O2
g++ tests/test_aces.cpp  -I. -o tests   -std=c++17 -O2 -pthread && ./tests
g++ benchmark/benchmark.cpp -I. -o bench -std=c++17 -O3 -pthread \
    -fopenmp -DACES_HAVE_GNU_PARALLEL && ./bench
g++ benchmark/adversarial.cpp -I. -o adv -std=c++17 -O2 && ./adv
```

`-fopenmp -DACES_HAVE_GNU_PARALLEL` makes the benchmark use GNU parallel mode as the parallel reference; without it, the chunked parallel merge in `reference_sorts.h` is used instead.

All main table groups in `benchmark/benchmark.cpp` run the full 11 shapes (random / sorted / nearly sorted / highly sorted / reversed / two duplicate-value shapes / sawtooth / pipe organ / two perturbed pipe-organ shapes); parameter-sweep groups use five representative shapes. Every group includes correctness checks outside the timed region:

| Group | compared with | Description |
|------|----------|------|
| `[sort]` | `std::sort` / pdqsort / timsort | Four unstable full-sorting algorithms compared side by side |
| `[stable_sort]` | `std::stable_sort` / timsort | Stable full sorting, with timsort as the like-for-like reference |
| `[stable_sort_inplace]` | `std::stable_sort` | In-place stable sort with the default 64 KB small buffer |
| `[stable_sort_inplace buffer budget]` | `std::stable_sort` | 0 bytes (pure rotation) / 4 KB / 64 KB / whole array |
| `[parallel_sort]` | GNU parallel sort (or chunked parallel merge if unavailable) | Multithreaded unstable sort, parallel against parallel |
| `[parallel_stable_sort]` | GNU parallel stable_sort (same fallback) | Multithreaded stable sort, parallel against parallel |
| `[parallel types and comparators]` | Serial reference | Parallel API matrix of 7 types/comparators × 11 shapes |
| `[thread scaling]` | 1-thread baseline | Timings for 1/2/4/8 threads and the 8/1 speedup |
| `[partial_sort]` | `std::partial_sort` | Select the k smallest (k = n/1000) |
| `[partial_sort k sweep]` | `std::partial_sort` | k = 1 / 0.1% / 1% / 50% |
| `[nth_element]` | `std::nth_element` | Locate the median |
| `[nth_element position sweep]` | `std::nth_element` | Position = 0 / n/4 / n/2 / 3n/4 / n-1 |
| `[routes]` | Equivalent custom comparator | Radix vs comparison path of `stable_sort`; `sort` as a negative control |
| `[types and comparators]` | `std::sort` / `std::stable_sort` | 7 types/comparators × 11 shapes |
| `[full matrix]` | Corresponding `std::*` APIs | 4 value types × 3 comparators × 11 shapes × 5 core APIs, with time, comparison count, peak memory and three ratio sets per cell (the `stable_sort` buffer is released before being counted in memory) |
| `[antiqsort]` | naive_qsort / `std::sort` | Adversarial comparison sequences (McIlroy adversary) |

Timing characteristics:

- Unit: **microseconds**, using the monotonic `steady_clock`
- Data copying is outside the timed region; only the algorithm itself is measured
- Each group takes the fastest of several runs to resist scheduling jitter
- Correctness checks run separately outside timing; failures print `!! result wrong`

The `-DSPECIAL` argument runs only the single N=1e7 scale.

---

## Correctness and Usage Limits

**Value-type requirements** (enforced at compile time):

```cpp
static_assert(std::is_base_of_v<std::random_access_iterator_tag, IteratorCategory>);
static_assert(std::is_nothrow_move_constructible_v<T>);
static_assert(std::is_nothrow_move_assignable_v<T>);
// sort / nth_element / parallel_sort additionally require:
static_assert(std::is_copy_constructible_v<T> && std::is_copy_assignable_v<T>);
static_assert(std::is_default_constructible_v<T>);
// stable_sort / stable_sort_inplace / parallel_stable_sort additionally require:
static_assert(std::is_default_constructible_v<T>);
```

Move operations must be `noexcept` (the same contract as the STL sorting algorithms). `three_way_partition` copies elements for pivot sampling and stores 9 samples in a `T samples[9]` array, so `sort` / `nth_element` / `parallel_sort` additionally require copy construction, copy assignment and default construction; the temporary buffers of the stable sorts require default construction.

**Entry fallbacks**: the internal implementation assumes "contiguous memory + `int` counters". In the following cases the entry point hands the work to `std::sort` / `std::stable_sort`, making behavior identical to the STL:

- Adjacent element addresses are not contiguous (e.g. `std::deque`)
- The range length exceeds `INT_MAX`
- Re-entry into aces from inside a comparator (the inner call would reuse the `thread_local` buffer and invalidate pointers held by the outer call)
- Proxy iterators such as `std::vector<bool>::iterator`, where `*it` is an rvalue proxy rather than `T&`

Therefore the "zero allocation" promise of `stable_sort_inplace` only applies to ordinary calls satisfying the above preconditions. Do not call `aces::release_buffer<T>()` from inside a comparator: that would actively free the buffer the outer call is using.

**Additional contracts of the parallel APIs**:

- Workers never nest parallelism; re-entry into aces from a comparator makes the inner call fall back to the std implementation
- Thread creation failure does not affect correctness; it only degrades to partial serial execution
- Exceptions thrown by a comparator in a worker are caught and rethrown in the calling thread
- The parallel APIs hold one n-element buffer; use `stable_sort_inplace` when memory is constrained

**Exception safety**: temporary buffer allocation failures (`std::bad_alloc` / `std::length_error`) do not propagate to the caller; the library silently degrades — `sort` falls back to in-place pdqsort, `stable_sort` to `stable_sort_inplace`, and the parallel APIs to the corresponding serial implementations. Exceptions from a user comparator propagate unchanged; the element multiset is unchanged (only the order is unknown), and no element-level strong exception guarantee is provided.

**Memory**: `sort` / `stable_sort` require an O(n) thread-local temporary buffer that grows but never shrinks. To release memory after sorting a very large array:

```cpp
aces::release_buffer<int>();
```

`stable_sort_inplace` allocates only one buffer of at most 64 KB (`STABLE_INPLACE_BUFFER_BYTES`); passing `buffer_bytes = 0` performs no allocation at all. Parallel API buffers are released when the call ends (worker `thread_local` buffers are reclaimed when the threads are destroyed).

**Thread safety**: serial API buffers are `thread_local` and therefore unique per thread; parallel APIs only read/write disjoint chunks and use no shared mutable state.

**Iterators**: random-access iterators are required (`std::vector`, `std::array`, raw pointers, etc.).

**Not a good fit**: `nth_element` relies on DNF partitioning with extremely many duplicates; `partial_sort` is heap-based and is not optimized for nearly sorted data; the parallel APIs are equivalent to serial for n < 256K, so do not use them on small arrays.

---

## FAQ

**Q: Can it be used as a drop-in replacement for `std::sort`?**

Yes. The API shape is the same and no extra linking is required. `sort` is unstable; if your code depends on the order of equal elements, use `stable_sort` instead.

**Q: Is `parallel_sort` always faster?**

No. It only wins when "the data is large enough and suitable": random or duplicate-heavy integral data uses parallel radix sort and gains an order of magnitude over serial; nearly sorted and perturbed pipe-organ data gains 2–5x. Shapes such as pipe organ that need only one or two passes, and small arrays with n < 256K, incur extra probing or thread overhead and are automatically handed back to serial (about 0.7–1.0x). For latency-sensitive cases with modest data sizes, use the serial APIs directly.

**Q: Why did memory not drop after sorting 100 million elements?**

Buffers are cached per thread and grow but never shrink, avoiding reallocation cost. Call `aces::release_buffer<T>()` to release them explicitly.

**Q: How do I choose between `stable_sort_inplace` and `stable_sort`?**

Use `stable_sort` by default; it also has an internal radix path and run merging and is faster by an order of magnitude to several times. Use `stable_sort_inplace` when memory is constrained: the result is completely identical (equally stable and element-for-element the same), it uses only a 64 KB small buffer by default, and on random data it is about 0.88x of `std::stable_sort`; if even that buffer cannot be allocated, pass `0` for the pure-rotation version.

**Q: How is the thread count of the parallel APIs determined?**

Just pass `0` and let it converge automatically: the upper bound is `hardware_concurrency()`, subject to the 64-thread cap and the "at least 128K elements per thread" rule. Only explicitly pass a smaller thread count when you know the machine's load (for example, other services are running on the same host).

**Q: What must my custom type satisfy?**

Move construction and move assignment must be `noexcept`. `sort` / `nth_element` / `parallel_sort` additionally require copy construction, copy assignment and default construction; the stable sorts require default construction. If your type is move-only and not copyable, use `std::sort`, or call only `stable_sort_inplace(..., 0)`.

**Q: Is it meaningful to use this on fully random data?**

Serial `sort` gains little on fully random data (about 1.04x). ACES's value is concentrated on nearly sorted data, data with long ordered segments, many duplicates, pipe organ and other structured shapes; `stable_sort` is the exception (radix sort for integral keys, about 9x faster). When multithreading is needed, `parallel_sort` can be an order of magnitude faster on random integral data.

---

## License

[MIT](LICENSE) © 2026 Luyuhan
