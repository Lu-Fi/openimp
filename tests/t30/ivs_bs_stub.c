/* #2588: the T20 IVS copy reserves the shared bitstream buffer
 * (src/t30/helix_bitstream.c); the IVS framework test does not link it. */
#include <stdint.h>

int OpenIMP_HelixBitstream_Reserve(uint32_t size)
{
	(void)size;
	return 0;
}

uint32_t OpenIMP_HelixBitstream_PoolSize(void)
{
	return 0;
}
