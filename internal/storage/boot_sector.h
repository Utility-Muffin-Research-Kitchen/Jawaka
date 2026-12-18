#ifndef JW_STORAGE_BOOT_SECTOR_H
#define JW_STORAGE_BOOT_SECTOR_H

/* A FAT or exFAT volume's UUID from its 512-byte boot sector, for systems with
   no /dev/disk/by-uuid (xylem: no udev). The UUID is the 32-bit volume serial
   as udev's blkid spells it, "1A2B-3C4D", so a card has the same identity
   whether a by-uuid link or its boot sector names it.

   Header-only, so the card-key code (sources.c) and the health code
   (health.c) can share it without either being linked where the other is. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static inline uint32_t jw__boot_sector_le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* "EXFAT   " at offset 3, the 0x55AA signature, and MustBeZero (11 to 63,
   where FAT keeps its BIOS parameter block) all zero. */
static inline bool jw_storage_boot_sector_is_exfat(const unsigned char *sector) {
    if (!sector || sector[510] != 0x55 || sector[511] != 0xaa ||
        memcmp(&sector[3], "EXFAT   ", 8) != 0) {
        return false;
    }
    for (size_t i = 11; i < 64; i++) {
        if (sector[i] != 0) {
            return false;
        }
    }
    return true;
}

/* Enough of a FAT BIOS parameter block that an MBR or a stray sector isn't
   taken for one: a sector size, a power-of-two cluster, reserved sectors and
   at least one FAT. */
static inline bool jw__boot_sector_is_fat(const unsigned char *sector) {
    unsigned bytes_per_sector = (unsigned)sector[11] | ((unsigned)sector[12] << 8);
    unsigned sectors_per_cluster = sector[13];
    unsigned reserved = (unsigned)sector[14] | ((unsigned)sector[15] << 8);
    return sector[510] == 0x55 && sector[511] == 0xaa &&
           (bytes_per_sector == 512 || bytes_per_sector == 1024 ||
            bytes_per_sector == 2048 || bytes_per_sector == 4096) &&
           sectors_per_cluster != 0 &&
           (sectors_per_cluster & (sectors_per_cluster - 1)) == 0 &&
           reserved != 0 && sector[16] != 0;
}

/* Writes "1A2B-3C4D": exFAT's VolumeSerialNumber (offset 100, little-endian),
   or a FAT volume's serial after its extended boot signature (offset 39, or
   67 on FAT32). False for any other sector, and for a FAT volume with no
   extended boot signature (it has no serial). */
static inline bool jw_storage_boot_sector_uuid(const unsigned char *sector,
                                               char *out, size_t out_size) {
    if (!sector || !out || out_size == 0) {
        return false;
    }
    out[0] = '\0';
    uint32_t serial = 0;
    if (jw_storage_boot_sector_is_exfat(sector)) {
        serial = jw__boot_sector_le32(&sector[100]);
    } else if (jw__boot_sector_is_fat(sector)) {
        /* FAT32 has no root entry count and no 16-bit FAT size. */
        size_t offset = (sector[17] == 0 && sector[18] == 0 &&
                         sector[22] == 0 && sector[23] == 0) ? 67 : 39;
        if (sector[offset - 1] != 0x29 && sector[offset - 1] != 0x28) {
            return false;
        }
        serial = jw__boot_sector_le32(&sector[offset]);
    } else {
        return false;
    }
    int needed = snprintf(out, out_size, "%04X-%04X", (unsigned)(serial >> 16),
                          (unsigned)(serial & 0xffffu));
    if (needed < 0 || (size_t)needed >= out_size) {
        out[0] = '\0';
        return false;
    }
    return true;
}

#endif /* JW_STORAGE_BOOT_SECTOR_H */
