#pragma once

// Address of the `Runtime.exe` function the code reimplements, followed by its name:
//
//   ORIG_ADDR(0x004b4b40);  // DecompressLZSS
//
// No runtime effect. Also the identifier of trace events compared against the original.
#define ORIG_ADDR(addr) static_assert((addr) != 0, "null original address")
