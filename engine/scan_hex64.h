/* Observed secure __stdio_common_vsscanf(options3, "%x", SIZE_MAX,
 * localeNULL). One Win64 va_list pointer, one32-bit result. ASCII/C locale;
 * incomplete0x prefixes and magnitudes above UINT32_MAX explicitly stop.
 * No Windows UCRT DLL/overflow/other-format conformance claim. */
#ifndef SE64_SCAN_HEX64_H
#define SE64_SCAN_HEX64_H
#include "scan_decimal64.h"
static inline int se_scan_hex_digit(unsigned char ch){
 if(ch>='0'&&ch<='9')return ch-'0';if(ch>='a'&&ch<='f')return ch-'a'+10;if(ch>='A'&&ch<='F')return ch-'A'+10;return -1;
}
static inline int se_scan_hex_import(SeCpu*c){
 return se_scan_integer_import64(c,16);
}
#endif
