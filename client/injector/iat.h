#pragma once
#include <windows.h>

namespace acrc {
// Replace the import `func` (from `dll`, matched case-insensitively) in module `mod`'s import
// table with `replacement`. Stores the previous pointer in *original when given.
// `func` may be "#N" to match an import by ordinal N. Returns true if an entry was patched.
bool patch_import(HMODULE mod, const char* dll, const char* func, void* replacement, void** original = nullptr);
}  // namespace acrc
