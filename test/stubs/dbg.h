#ifndef DBG_STUB_H
#define DBG_STUB_H
#include <stdio.h>
extern int g_dbgEnabled;
#define DBG_vPrintf(flag, ...) do { if (flag && g_dbgEnabled) { printf(__VA_ARGS__); } } while (0)
#endif
