// The engine-module store file of this process's architecture. A universal macOS build makes each
// store once per slice (<file>.arm64, <file>.x86_64: a slot holds a library of one architecture,
// virtual/tests/CMakeLists.txt _virtual_store); elsewhere the file is the one named.
#pragma once

#include <string>

inline std::string store_for_arch(std::string path) {
#if defined(STRISO_STORES_PER_ARCH)
#if defined(__aarch64__)
	path += ".arm64";
#else
	path += ".x86_64";
#endif
#endif
	return path;
}
