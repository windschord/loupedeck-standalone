/* The parts of storage.h that need the hardware, for host tests of other components. storage_fs.c is the real code. */
#include "storage.h"

void storage_lock(void) {}
void storage_unlock(void) {}
void storage_io_failed(const char *what) { (void)what; }
uint64_t storage_free_bytes(void) { return 1ULL << 30; }
