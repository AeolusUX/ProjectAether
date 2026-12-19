/* Included before every runtime file (build.sh: -include). Keeps the binary loadable on glibc 2.28:
 * since glibc 2.38, _GNU_SOURCE redirects strtol and sscanf to __isoc23_* functions that older
 * firmwares lack. The old functions behave the same for the input we parse (no 0b prefixes). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE  /* before features.h, which reads it once; four of the files ask for it anyway */
#endif
#include <features.h>
#undef __GLIBC_USE_C2X_STRTOL  /* glibc 2.38 */
#define __GLIBC_USE_C2X_STRTOL 0
#undef __GLIBC_USE_C23_STRTOL  /* its name since glibc 2.39 */
#define __GLIBC_USE_C23_STRTOL 0
