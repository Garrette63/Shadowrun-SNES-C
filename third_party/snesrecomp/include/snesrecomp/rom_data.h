#ifndef SNESRECOMP_ROM_DATA_H
#define SNESRECOMP_ROM_DATA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Directory/package layout for ROM-derived data.  Kept separate from
 * save files, config, and screenshots so a fresh setup can be populated by
 * extracting a user-selected ROM once and then run without the original file. */
#define SNESRECOMP_EXTRACTED_DATA_DIR "extracted_data"
#define SNESRECOMP_EXTRACTED_BANKS_DIR "extracted_data/banks"
#define SNESRECOMP_EXTRACTED_MANIFEST "extracted_data/manifest.ini"

/* True when a structurally valid extracted-data manifest is present together
 * with every expected 32 KiB bank file. */
bool snesrecomp_extracted_data_available(void);

/* Extract a headerless LoROM image into SNESRECOMP_EXTRACTED_DATA_DIR as one
 * 32 KiB bank file per ROM bank plus manifest.ini.  Accepts .sfc images and
 * .smc images with a 512-byte copier header; strips that header.  `message`
 * receives a short success/error description when non-NULL. */
bool snesrecomp_extracted_data_extract(const char *rom_path,
                                       char *message, size_t message_size);

/* Reassemble and verify the ROM image from the extracted bank files.  On
 * success *data is malloc'ed and must be freed by the caller. */
bool snesrecomp_extracted_data_read(uint8_t **data, size_t *size,
                                    char *message, size_t message_size);

#endif
