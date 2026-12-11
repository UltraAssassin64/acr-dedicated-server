#pragma once
#include <cstdint>
#include <string>

namespace acrc {
// Downloads url (http or https) into body. Fails on non-200 answers or bodies over max_bytes.
// Shows a progress line on the console for large downloads.
bool http_get(const std::string& url, std::string& body, std::string& err, uint64_t max_bytes = 256ull << 20);
}  // namespace acrc
