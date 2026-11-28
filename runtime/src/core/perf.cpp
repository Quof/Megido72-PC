#include "core/perf.h"

namespace m72::perf {

Counters& counters() {
    static Counters c;
    return c;
}

}  // namespace m72::perf
