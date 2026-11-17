#include <errno.h>
#include <unistd.h>

/* Implement the sysconf() symbol which is needed by GNU Lightning */
long sysconf(int name)
{
	switch (name) {
	case _SC_PAGE_SIZE:
		return 4096;
#ifdef _SC_LEVEL1_DCACHE_SIZE
	case _SC_LEVEL1_DCACHE_SIZE:	/* Lightrec aligns its state struct to it */
		return 32768;		/* Wii U Espresso: 32 KB L1 data cache per core */
#endif
	default:
		return -EINVAL;
	}
}
