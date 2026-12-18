/* Volume UUIDs from boot sectors (boot_sector.h), against sectors made by
   xylem's own tools and the UUIDs udev's blkid gave them
   (fixtures/make-boot-sectors.sh). Run from the repo root. */
#include "internal/storage/boot_sector.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define FIXTURES "internal/storage/fixtures"

static void read_sector(const char *name, unsigned char *sector) {
    char path[256];
    snprintf(path, sizeof(path), FIXTURES "/%s.bootsector", name);
    FILE *fp = fopen(path, "rb");
    assert(fp);
    assert(fread(sector, 1, 512, fp) == 512);
    fclose(fp);
}

/* Every fixture reads as the UUID blkid gave its volume. */
static void test_fixtures_match_blkid(void) {
    FILE *list = fopen(FIXTURES "/boot-sectors.txt", "r");
    assert(list);
    char line[256];
    int exfat = 0;
    int fat = 0;
    while (fgets(line, sizeof(line), list)) {
        if (line[0] == '#') {
            continue;
        }
        char name[64];
        char type[16];
        char want[32];
        assert(sscanf(line, "%63s %15s %31s", name, type, want) == 3);
        unsigned char sector[512];
        read_sector(name, sector);
        char got[16] = "x";
        assert(jw_storage_boot_sector_uuid(sector, got, sizeof(got)));
        if (strcmp(got, want) != 0) {
            fprintf(stderr, "%s: read %s, blkid %s\n", name, got, want);
            assert(0);
        }
        bool is_exfat = strcmp(type, "exfat") == 0;
        assert(is_exfat || strcmp(type, "vfat") == 0);
        assert(jw_storage_boot_sector_is_exfat(sector) == is_exfat);
        exfat += is_exfat;
        fat += !is_exfat;
    }
    fclose(list);
    assert(exfat == 2 && fat == 1);
}

static void test_rejects(void) {
    unsigned char sector[512];
    char uuid[16];

    /* An exFAT name over a BIOS parameter block is neither. */
    read_sector("exfat-leaf", sector);
    sector[40] = 1;
    assert(!jw_storage_boot_sector_is_exfat(sector));
    assert(!jw_storage_boot_sector_uuid(sector, uuid, sizeof(uuid)));
    assert(uuid[0] == '\0');

    /* No 0x55AA */
    read_sector("exfat-leaf", sector);
    sector[511] = 0;
    assert(!jw_storage_boot_sector_is_exfat(sector));
    assert(!jw_storage_boot_sector_uuid(sector, uuid, sizeof(uuid)));
    read_sector("fat32", sector);
    sector[510] = 0;
    assert(!jw_storage_boot_sector_uuid(sector, uuid, sizeof(uuid)));

    /* A GPT card's protective MBR, the first sector of the whole disk. */
    memset(sector, 0, sizeof(sector));
    static const unsigned char entry[16] = {
        0x00, 0x00, 0x02, 0x00, 0xee, 0xff, 0xff, 0xff,
        0x01, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff,
    };
    memcpy(&sector[446], entry, sizeof(entry));
    sector[510] = 0x55;
    sector[511] = 0xaa;
    assert(!jw_storage_boot_sector_is_exfat(sector));
    assert(!jw_storage_boot_sector_uuid(sector, uuid, sizeof(uuid)));

    /* FAT with no extended boot signature has no serial. */
    read_sector("fat32", sector);
    sector[66] = 0;
    assert(!jw_storage_boot_sector_uuid(sector, uuid, sizeof(uuid)));
    sector[66] = 0x28;   /* the short form still carries one */
    assert(jw_storage_boot_sector_uuid(sector, uuid, sizeof(uuid)));
    assert(strcmp(uuid, "9F00-C0DE") == 0);

    /* Too small a buffer leaves nothing half-written. */
    read_sector("exfat-leaf", sector);
    char tiny[9];
    assert(!jw_storage_boot_sector_uuid(sector, tiny, sizeof(tiny)));
    assert(tiny[0] == '\0');
    assert(!jw_storage_boot_sector_uuid(NULL, uuid, sizeof(uuid)));
    assert(!jw_storage_boot_sector_uuid(sector, NULL, sizeof(uuid)));
    assert(!jw_storage_boot_sector_is_exfat(NULL));
}

/* The serial is little-endian at offset 100, whatever the rest says. */
static void test_exfat_serial_offset(void) {
    unsigned char sector[512];
    char uuid[16];
    read_sector("exfat-second", sector);
    sector[100] = 0x78;
    sector[101] = 0x56;
    sector[102] = 0x34;
    sector[103] = 0x12;
    assert(jw_storage_boot_sector_uuid(sector, uuid, sizeof(uuid)));
    assert(strcmp(uuid, "1234-5678") == 0);
}

int main(void) {
    test_fixtures_match_blkid();
    test_rejects();
    test_exfat_serial_offset();
    printf("boot-sector-test: ok\n");
    return 0;
}
