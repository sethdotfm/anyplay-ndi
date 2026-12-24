#pragma once

#include <memory>

#include "runtime.h"

// The control pipe, from the hello to `bye` or the end of stdin. `runtime` is null when the NDI
// runtime is missing. Returns the exit code.
int run_helper(std::unique_ptr<Runtime> runtime);
