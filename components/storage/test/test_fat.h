#pragma once
/* FatFs semantics for storage_fs.c on the host: the size (and so the content) of a file exists only once it is synced.
 * Implemented in test_storage.c, which can also cut the power or fill the card at any step. */
#include <stdio.h>
#include <sys/types.h>
FILE *fat_fopen(const char *path, const char *mode);
int fat_fsync(int fd);
int fat_ftruncate(int fd, off_t len);
int fat_unlink(const char *path);
