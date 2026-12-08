#pragma once

#include "config.h"

namespace wk {

// Starts a local mock pool, connects the miner to it and verifies that a share
// is found, submitted and accepted. Requires no network access.
int runSelfTest(const Config& base);

} // namespace wk
