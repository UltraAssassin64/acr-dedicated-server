#pragma once
// LZO2A, the compression the game uses for its settings bundle and its .forge files
// (same as tools/gamesettings.py).
#include <cstddef>
#include <cstdint>
#include <string>

namespace acr {

// Appends out_len unpacked bytes to out. False when the data is broken or has another length.
bool lzo2a(const uint8_t* src, size_t n, size_t out_len, std::string& out);
// Packs up to 32 KB, as the game's own chunks hold. Data that doesn't repeat comes out longer than it went in.
std::string lzo2a_pack(const uint8_t* data, size_t n);

}  // namespace acr
