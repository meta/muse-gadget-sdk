/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#pragma once

/*
 * The last photo, kept on the gadget: one JPEG in the "photo" data partition
 * (subtype PHOTO_STORE_SUBTYPE; partitions_muse_stackchan.csv), each new one
 * replacing it. A 32-byte header at the partition's start, then the JPEG:
 *
 *   0  "MGPH"   4  version (1)   5  quality   6  reserved (2 bytes, 0)
 *   8  JPEG length               12 width (u16)   14 height (u16)
 *   16 taken at (Unix seconds, s64; 0: the clock wasn't set)
 *   24 the JPEG's CRC-32         28 the CRC-32 of bytes 0-27
 *
 * little-endian. A save erases the sectors it needs (the header's first, so
 * the last photo is gone from then), writes the JPEG and reads it back, then
 * the header last: a save cut short leaves no photo, never part of one, and
 * one that fails erases what it wrote. What a longer photo left past a new
 * one goes after the reply (photo_store_tidy()); a power cut before then
 * leaves it until the next photo's tidy or an owner change. An
 * owner change wipes the partition with the others (main/owner_data.c): its
 * forget closes the store first (photo_store_close()), waiting for a save under
 * way, which then erases what it wrote; from then until the restart (a first
 * setup's: until its wipe is done), and until a wipe the last run left
 * unfinished is done, none is kept or read. A board whose
 * table has no "photo" partition (one updated over the air keeps its old
 * table) keeps no photo.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PHOTO_STORE_LABEL "photo"
#define PHOTO_STORE_SUBTYPE 0x50
#define PHOTO_STORE_HEADER 32

typedef struct {
    int width, height, quality;
    int64_t taken_unix;   /* 0: unknown. For a save, photo_store_now_unix() just before it: the age counts from then */
} photo_store_meta_t;

/* Finds the partition; call once at startup, before a save or a load. */
void photo_store_init(void);
/* The store found its partition (photo_store_init()). */
bool photo_store_present(void);
/* Keeps jpeg as the photo, in place of the last one, for the owner as of photo_store_generation()'s generation.
 * ESP_ERR_NOT_SUPPORTED: no photo partition in the table; ESP_ERR_NO_MEM or ESP_FAIL: the store couldn't start
 * (photo_store_init()); ESP_ERR_INVALID_SIZE: larger than it holds; ESP_ERR_INVALID_STATE: the gadget is changing
 * hands, or changed hands since that generation (photo_store_close(), whether or not it's open again): refused at
 * the start, nothing touched, or, when the change came while it wrote, what it wrote erased (the photo it was
 * replacing is gone by then too); others: flash errors (ESP_ERR_INVALID_CRC: it didn't read back as written). After
 * a failure no new photo is kept, and once it began replacing the last one, none at all; what a larger last photo
 * had past this one is owed to photo_store_tidy(). */
esp_err_t photo_store_save_for(const uint8_t *jpeg, size_t len, const photo_store_meta_t *meta, uint32_t generation);
/* The owner changes so far (each photo_store_close()). */
uint32_t photo_store_generation(void);
/* The photo kept, in *jpeg (PSRAM, the caller frees it). ESP_ERR_NOT_SUPPORTED: no photo partition in the table;
 * ESP_ERR_NOT_FOUND: none kept (or a damaged one); ESP_ERR_INVALID_STATE: the gadget is changing hands;
 * ESP_ERR_NO_MEM; ESP_FAIL: a flash read failed, or the store couldn't start. *age_s: seconds since it was taken, -1
 * if unknown (may be NULL). */
esp_err_t photo_store_load(uint8_t **jpeg, size_t *len, photo_store_meta_t *meta, int64_t *age_s);
/* After a save, once its reply is out (erasing takes a while): erases the sectors past the photo that still hold
 * an older one's bytes, skipping blank ones, and stops at an owner change. What it couldn't erase (no memory, a
 * failed read or erase, a wipe mark it couldn't read) stays owed for the next call, in RAM: a restart drops it, and
 * then the next photo's tidy or an owner change's wipe erases those bytes. Nothing owed: returns at once. */
void photo_store_tidy(void);
/* An owner change's start (main/owner_data.c): no photo is kept or read from now until the restart or
 * photo_store_reopen(). Waits for a save under way, which then erases what it wrote. Any task. */
void photo_store_close(void);
/* A first setup's owner change, once its wipe is marked: open again, owner_data_raw_owed() keeping it closed until
 * the wipe has erased the partition (a first setup owes no restart). */
void photo_store_reopen(void);
/* The wall clock in Unix seconds for meta.taken_unix, 0 while it isn't set. */
int64_t photo_store_now_unix(void);

#ifdef __cplusplus
}
#endif
