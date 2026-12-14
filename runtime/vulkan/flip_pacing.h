#ifndef AETHER_FLIP_PACING_H
#define AETHER_FLIP_PACING_H

#include <stdint.h>

/* Zero preserves the upstream single-vblank wait. */
unsigned aether_flip_vblanks(uint64_t guest_us, uint64_t wait_us, unsigned vblank_us);

#endif
