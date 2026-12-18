/*
 * rom_data.c — extract SNES ROM data into a portable folder and reassemble it.
 *
 * The first stage of ROM-independent startup is a lossless, headerless bank
 * split plus a checksummed manifest.  Later asset decoders can add decoded
 * files alongside banks/ without changing where the runtime looks for data.
 */

#include "snesrecomp/rom_data.h"
#include "snesrecomp/log.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <direct.h>
#include <sys/stat.h>
#define ROM_DATA_MKDIR(path) _mkdir(path)
#else
#include <sys/stat.h>
#define ROM_DATA_MKDIR(path) mkdir(path, 0755)
#endif

#define SNES_BANK_SIZE 32768u
#define COPIER_HEADER_SIZE 512u
#define MAX_ROM_BANKS 512u
#define MANIFEST_FORMAT "shadowrun-extracted-data"
#define MANIFEST_VERSION 1

typedef struct ExtractedManifest {
    uint32_t version;
    uint32_t banks;
    uint32_t bank_size;
    uint64_t rom_size;
    uint32_t crc32;
    uint32_t copier_header;
} ExtractedManifest;

static void set_message(char *message, size_t message_size, const char *text) {
    if (!message || message_size == 0) return;
    snprintf(message, message_size, "%s", text ? text : "");
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t len) {
    crc = ~crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return ~crc;
}

static uint8_t *read_file(const char *path, size_t *out_size,
                          char *message, size_t message_size) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (message) snprintf(message, message_size, "Cannot open: %s", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        set_message(message, message_size, "Cannot seek ROM file");
        return NULL;
    }
    long end = ftell(f);
    if (end <= 0) {
        fclose(f);
        set_message(message, message_size, "ROM file is empty");
        return NULL;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        set_message(message, message_size, "Cannot seek ROM file");
        return NULL;
    }
    uint8_t *data = (uint8_t *)malloc((size_t)end);
    if (!data) {
        fclose(f);
        set_message(message, message_size, "Out of memory reading ROM");
        return NULL;
    }
    size_t got = fread(data, 1, (size_t)end, f);
    fclose(f);
    if (got != (size_t)end) {
        free(data);
        set_message(message, message_size, "Could not read the whole ROM file");
        return NULL;
    }
    *out_size = got;
    return data;
}

static bool ensure_dir(const char *path, char *message, size_t message_size) {
    if (ROM_DATA_MKDIR(path) == 0) return true;
    if (errno == EEXIST) {
        struct stat st;
        if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return true;
    }
    if (message) snprintf(message, message_size, "Cannot create %s", path);
    return false;
}

static bool write_atomic(const char *final_path, const uint8_t *data,
                         size_t size, char *message, size_t message_size) {
    char tmp[512];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", final_path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) {
        set_message(message, message_size, "Output path is too long");
        return false;
    }
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        if (message) snprintf(message, message_size, "Cannot write %s", tmp);
        return false;
    }
    bool ok = fwrite(data, 1, size, f) == size;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        remove(tmp);
        set_message(message, message_size, "Failed while writing extracted data");
        return false;
    }
    if (rename(tmp, final_path) != 0) {
        remove(tmp);
        if (message) snprintf(message, message_size, "Cannot replace %s", final_path);
        return false;
    }
    return true;
}

static bool parse_manifest(ExtractedManifest *m, char *message,
                           size_t message_size) {
    memset(m, 0, sizeof(*m));
    FILE *f = fopen(SNESRECOMP_EXTRACTED_MANIFEST, "r");
    if (!f) {
        set_message(message, message_size,
                    "No extracted data found (use Extract ROM Data)");
        return false;
    }
    char line[256];
    bool format_ok = false;
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\r' || *p == '\n' || !*p) continue;
        char *nl = strpbrk(p, "\r\n");
        if (nl) *nl = '\0';
        if (!strncmp(p, "format=", 7)) {
            format_ok = !strcmp(p + 7, MANIFEST_FORMAT);
        } else if (!strncmp(p, "version=", 8)) {
            m->version = (uint32_t)strtoul(p + 8, NULL, 10);
        } else if (!strncmp(p, "bank_size=", 10)) {
            m->bank_size = (uint32_t)strtoul(p + 10, NULL, 10);
        } else if (!strncmp(p, "banks=", 6)) {
            m->banks = (uint32_t)strtoul(p + 6, NULL, 10);
        } else if (!strncmp(p, "rom_size=", 9)) {
            m->rom_size = strtoull(p + 9, NULL, 10);
        } else if (!strncmp(p, "crc32=", 6)) {
            m->crc32 = (uint32_t)strtoul(p + 6, NULL, 16);
        } else if (!strncmp(p, "copier_header=", 14)) {
            m->copier_header = (uint32_t)strtoul(p + 14, NULL, 10);
        }
    }
    fclose(f);

    if (!format_ok || m->version != MANIFEST_VERSION ||
        m->bank_size != SNES_BANK_SIZE || m->banks == 0 ||
        m->banks > MAX_ROM_BANKS ||
        m->rom_size != (uint64_t)m->banks * m->bank_size) {
        set_message(message, message_size, "Extracted data manifest is invalid");
        return false;
    }
    return true;
}

bool snesrecomp_extracted_data_available(void) {
    ExtractedManifest m;
    if (!parse_manifest(&m, NULL, 0)) return false;
    for (uint32_t i = 0; i < m.banks; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/bank_%02u.bin",
                 SNESRECOMP_EXTRACTED_BANKS_DIR, i);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) ||
            st.st_size != (off_t)SNES_BANK_SIZE)
            return false;
    }
    return true;
}

bool snesrecomp_extracted_data_extract(const char *rom_path,
                                       char *message, size_t message_size) {
    if (!rom_path || !*rom_path) {
        set_message(message, message_size, "No ROM file selected");
        return false;
    }
    size_t file_size = 0;
    uint8_t *file = read_file(rom_path, &file_size, message, message_size);
    if (!file) return false;

    size_t header = 0;
    if (file_size >= COPIER_HEADER_SIZE + SNES_BANK_SIZE &&
        (file_size % SNES_BANK_SIZE) == COPIER_HEADER_SIZE) {
        header = COPIER_HEADER_SIZE;  /* .smc copier header */
    }
    size_t raw_size = file_size - header;
    if (raw_size < SNES_BANK_SIZE || (raw_size % SNES_BANK_SIZE) != 0 ||
        raw_size / SNES_BANK_SIZE > MAX_ROM_BANKS) {
        free(file);
        set_message(message, message_size,
                    "Not a valid SNES ROM (expected 32 KiB bank multiple)");
        return false;
    }

    /* Validate the SNES internal title at the LoROM header location.  This
     * project's extractor is specifically for Shadowrun (USA). */
    const uint8_t *raw = file + header;
    if (raw_size < 0x8000 || memcmp(raw + 0x7FC0, "SHADOWRUN", 9) != 0) {
        free(file);
        set_message(message, message_size,
                    "Not a Shadowrun (USA) SNES ROM");
        return false;
    }

    uint32_t banks = (uint32_t)(raw_size / SNES_BANK_SIZE);
    if (!ensure_dir(SNESRECOMP_EXTRACTED_DATA_DIR, message, message_size) ||
        !ensure_dir(SNESRECOMP_EXTRACTED_BANKS_DIR, message, message_size)) {
        free(file);
        return false;
    }

    /* Invalidate the previous manifest first so interrupted extraction can
     * never leave the runtime thinking half-written banks are complete. */
    remove(SNESRECOMP_EXTRACTED_MANIFEST);

    for (uint32_t i = 0; i < banks; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/bank_%02u.bin",
                 SNESRECOMP_EXTRACTED_BANKS_DIR, i);
        if (!write_atomic(path, raw + (size_t)i * SNES_BANK_SIZE,
                          SNES_BANK_SIZE, message, message_size)) {
            free(file);
            return false;
        }
    }

    uint32_t crc = crc32_update(0, raw, raw_size);
    char manifest[512];
    int n = snprintf(manifest, sizeof(manifest),
                     "# Shadowrun extracted ROM data (auto-generated)\n"
                     "format=%s\n"
                     "version=%d\n"
                     "title=SHADOWRUN\n"
                     "rom_size=%zu\n"
                     "bank_size=%u\n"
                     "banks=%u\n"
                     "copier_header=%zu\n"
                     "crc32=%08x\n",
                     MANIFEST_FORMAT, MANIFEST_VERSION, raw_size,
                     SNES_BANK_SIZE, banks, header, crc);
    if (n <= 0 || (size_t)n >= sizeof(manifest) ||
        !write_atomic(SNESRECOMP_EXTRACTED_MANIFEST,
                      (const uint8_t *)manifest, (size_t)n,
                      message, message_size)) {
        free(file);
        return false;
    }
    free(file);
    SR_LOG_INFO("rom_data: extracted %u banks (%zu bytes, crc32=%08x) to %s",
                banks, raw_size, crc, SNESRECOMP_EXTRACTED_DATA_DIR);
    if (message)
        snprintf(message, message_size, "Extracted %u banks to %s/",
                 banks, SNESRECOMP_EXTRACTED_DATA_DIR);
    return true;
}

bool snesrecomp_extracted_data_read(uint8_t **data, size_t *size,
                                    char *message, size_t message_size) {
    if (!data || !size) {
        set_message(message, message_size, "Invalid extracted data request");
        return false;
    }
    *data = NULL;
    *size = 0;
    ExtractedManifest m;
    if (!parse_manifest(&m, message, message_size)) return false;

    uint8_t *image = (uint8_t *)malloc((size_t)m.rom_size);
    if (!image) {
        set_message(message, message_size, "Out of memory loading extracted data");
        return false;
    }
    for (uint32_t i = 0; i < m.banks; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/bank_%02u.bin",
                 SNESRECOMP_EXTRACTED_BANKS_DIR, i);
        FILE *f = fopen(path, "rb");
        if (!f) {
            free(image);
            if (message) snprintf(message, message_size,
                                  "Missing extracted bank %02u", i);
            return false;
        }
        size_t pos = (size_t)i * m.bank_size;
        size_t got = fread(image + pos, 1, m.bank_size, f);
        int extra = fgetc(f);
        fclose(f);
        if (got != m.bank_size || extra != EOF) {
            free(image);
            if (message) snprintf(message, message_size,
                                  "Extracted bank %02u is corrupt", i);
            return false;
        }
    }
    uint32_t crc = crc32_update(0, image, (size_t)m.rom_size);
    if (crc != m.crc32) {
        free(image);
        set_message(message, message_size,
                    "Extracted data checksum mismatch");
        return false;
    }
    *data = image;
    *size = (size_t)m.rom_size;
    return true;
}


