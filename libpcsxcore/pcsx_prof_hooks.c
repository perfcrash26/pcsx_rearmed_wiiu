/* pcsx_prof: GPU/SPU plugin wrappers. bp_hook_plugins() swaps the plugin function pointers that
 * LoadPlugins() set for wrappers that charge the time to BP_GPU/BP_SPU and count the work. */
#include "pcsx_prof.h"

#if defined(PCSX_PROF) && PCSX_PROF > 0
#include "plugins.h"

#define HOOK_V(name, bucket, ctr, n, args, pargs) \
static void (*o_##name) args; \
static void w_##name args { BP_SCOPE(bucket); BC_ADD(ctr, n); o_##name pargs; }
#define HOOK_R(rt, name, bucket, ctr, n, args, pargs) \
static rt (*o_##name) args; \
static rt w_##name args { BP_SCOPE(bucket); BC_ADD(ctr, n); return o_##name pargs; }

HOOK_V(GPU_writeStatus, BP_GPU, BC_GPU_CMDS, 0, (uint32_t a), (a))
HOOK_V(GPU_writeData, BP_GPU, BC_GPU_DMA_WORDS, 1, (uint32_t a), (a))
HOOK_V(GPU_writeDataMem, BP_GPU, BC_GPU_DMA_WORDS, b, (uint32_t *a, int b), (a, b))
HOOK_R(uint32_t, GPU_readStatus, BP_GPU, BC_GPU_CMDS, 0, (void), ())
HOOK_R(uint32_t, GPU_readData, BP_GPU, BC_GPU_VRAM_XFER, 1, (void), ())
HOOK_V(GPU_readDataMem, BP_GPU, BC_GPU_VRAM_XFER, b, (uint32_t *a, int b), (a, b))
HOOK_R(long, GPU_dmaChain, BP_GPU, BC_GPU_DMA_WORDS, 0, (uint32_t *a, uint32_t b, uint32_t *c, int32_t *d), (a, b, c, d))
HOOK_V(GPU_vBlank, BP_GPU, BC_GPU_CMDS, 0, (int a, int b), (a, b))

HOOK_V(SPU_writeRegister, BP_SPU, BC_SPU_ASYNC, 0, (unsigned long a, unsigned short b, unsigned int c), (a, b, c))
HOOK_R(unsigned short, SPU_readRegister, BP_SPU, BC_SPU_ASYNC, 0, (unsigned long a, unsigned int b), (a, b))
HOOK_V(SPU_writeDMAMem, BP_SPU, BC_SPU_ASYNC, 0, (unsigned short *a, int b, unsigned int c), (a, b, c))
HOOK_V(SPU_readDMAMem, BP_SPU, BC_SPU_ASYNC, 0, (unsigned short *a, int b, unsigned int c), (a, b, c))
HOOK_V(SPU_playADPCMchannel, BP_SPU, BC_SPU_ASYNC, 0, (xa_decode_t *a, unsigned int b, int c), (a, b, c))
HOOK_V(SPU_async, BP_SPU, BC_SPU_ASYNC, 1, (unsigned int a, unsigned int b), (a, b))
HOOK_R(int, SPU_playCDDAchannel, BP_SPU, BC_SPU_ASYNC, 0, (short *a, int b, unsigned int c, int d), (a, b, c, d))

#define HOOK_IT(name) do { if (name != w_##name) { o_##name = name; name = w_##name; } } while (0)

void bp_hook_plugins(void)
{
	HOOK_IT(GPU_writeStatus);
	HOOK_IT(GPU_writeData);
	HOOK_IT(GPU_writeDataMem);
	HOOK_IT(GPU_readStatus);
	HOOK_IT(GPU_readData);
	HOOK_IT(GPU_readDataMem);
	HOOK_IT(GPU_dmaChain);
	HOOK_IT(GPU_vBlank);
	HOOK_IT(SPU_writeRegister);
	HOOK_IT(SPU_readRegister);
	HOOK_IT(SPU_writeDMAMem);
	HOOK_IT(SPU_readDMAMem);
	HOOK_IT(SPU_playADPCMchannel);
	HOOK_IT(SPU_async);
	HOOK_IT(SPU_playCDDAchannel);
}

#else
void bp_hook_plugins(void) {}
#endif
