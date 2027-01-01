// Types used in reader_c6.ino function signatures (kept in a header so the
// Arduino prototype generator sees them before the prototypes).
#pragma once
#include <stdint.h>
enum Event : uint8_t { E_NONE, E_PREV, E_NEXT, E_SELECT, E_LIBRARY, E_HOLD };
enum Mode : uint8_t { M_READER, M_LIBRARY, M_WIFI, M_SLEEP };
