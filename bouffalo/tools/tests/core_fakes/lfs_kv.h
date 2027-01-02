#pragma once
#include <stddef.h>
#define LFS_KV_OK 0
int lfs_kv_set_blob(const char *key,const void *data,size_t length);
size_t lfs_kv_get_blob(const char *key,void *data,size_t cap,size_t *stored);
int lfs_kv_del(const char *key);
