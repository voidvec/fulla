#pragma once

// C++20 compatibility shim (CR-2.2):
// Drogon 1.9.14's drogon_ctl replaced std::wstring_convert<std::codecvt_utf8_utf16>
// with drogon::utils::utf8Length in regenerated ORM models (DR-1.2).
// Keep <locale> / <codecvt> force-included for any remaining STL compatibility
// without redefining std::codecvt_utf8_utf16 (which still exists in C++20 STL
// and previously caused a hard redefinition compile error under -std=c++20).
// Deprecation warnings are suppressed via _SILENCE_CXX17_CODECVT_HEADER_DEPRECATION_WARNING
// (MSVC) and -Wno-deprecated-declarations (GCC/Clang).

#include <codecvt>
#include <locale>
