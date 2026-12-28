// SPDX-License-Identifier: GPL-3.0-or-later
// A large stack for a short time. A task that seldom does something deep (a TLS handshake, a
// settings document) keeps a small stack and runs that part here.
#pragma once

#include <cstdint>
#include <functional>

namespace cuf::net {

// Runs `job` on a new task with the caller's priority and returns when it is done. False: no
// memory for the stack; `job` has not run.
bool run_errand(const char *name, std::uint32_t stackBytes, const std::function<void()> &job);

}  // namespace cuf::net
