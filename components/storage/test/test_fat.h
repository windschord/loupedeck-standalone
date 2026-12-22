#pragma once
/* FAT semantics for storage_fs.c on the host: rename() refuses to overwrite. Implemented in test_storage.c. */
int fat_rename(const char *from, const char *to);
int fat_unlink(const char *path);
