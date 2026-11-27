// Force-included into every C++ translation unit (see CMakeLists.txt).
// Third-party code (dynarmic, fmt, mcl) relies on standard headers that older libc++/libstdc++
// pulled in transitively; current toolchains no longer do. Including them up front keeps the
// third-party sources unmodified.
#pragma once
#ifdef __cplusplus
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#endif
