/* split rendering: the second unai instance (B, the odd lines). This TU gets its own copy of the static gpu_unai
 * state; its few external symbols are renamed (the gpulib interface by renderer_rename.h, RENDERER_PREFIX=unaib). */
#define gpuDrawLineF unaib_gpuDrawLineF
#define gpuDrawLineG unaib_gpuDrawLineG
#define gpuDrawPolyF unaib_gpuDrawPolyF
#define gpuDrawPolyG unaib_gpuDrawPolyG
#define gpuDrawPolyFT unaib_gpuDrawPolyFT
#define gpuDrawPolyGT unaib_gpuDrawPolyGT
#define gpuMoveImage unaib_gpuMoveImage
#define gpuClearImage unaib_gpuClearImage
#define gpuSetTexture unaib_gpuSetTexture
#define gpuDrawS unaib_gpuDrawS
#define gpuDrawT unaib_gpuDrawT
#define gpu_unai_config_ext unaib_gpu_unai_config_ext
#define s_invTable unaib_s_invTable
#include "gpulib_if.cpp"
