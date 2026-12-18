#pragma once

namespace acrc {
// Controller hot-plug support (see input.cpp). Call once from init.
void input_install();
void input_stop();
}  // namespace acrc
