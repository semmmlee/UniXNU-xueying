// SPDX-License-Identifier: BSD-2-Clause-Patent
// Synthetic geometry only. No phone or firmware required.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../FatVolume.h"

enum { sector = 4096, partition = 76800 * sector, cluster = 4 * sector };
static uint8_t bpb[512];
static unsigned reads;
static void put16(uint8_t *b, unsigned x) {
    b[0] = (uint8_t)x;
    b[1] = (uint8_t)(x >> 8);
}
static void put32(uint8_t *b, unsigned x) {
    put16(b, x);
    put16(b+2, x >> 16);
}
static int read_sector(void *ctx, uint64_t off, void *out, size_t len) {
    (void)ctx;
    assert(off <= partition && len <= partition - off);
    ++reads;
    uint8_t *p = out;
    memset(p, 0, len);
    if (!off) {
        assert(len == sizeof bpb);
        memcpy(p, bpb, len);
    } else if (off == 23 * sector) {
        memcpy(p, "IMAGE      ", 11);
        p[11] = 0x10;
        put16(p+26, 2);
    } else if (off == 27 * sector) {
        memcpy(p, "ADSP_DTBB00", 11);
        put16(p+26, 3);
        put32(p+28, 148);
    } else if (off == 31 * sector) {
        memcpy(p, "test", 4);
    } else if (off == sector) {
        put16(p+6, 19195); // a link into the unbacked tail
    }
    return 0;
}

int main(void) {
    FatVolume v;
    put16(bpb+11, sector);
    bpb[13] = 4;
    put16(bpb+14, 1);
    bpb[16] = 2;
    put16(bpb+17, 512);
    put16(bpb+22, 11);
    put32(bpb+32, 81920);
    bpb[510] = 0x55;
    bpb[511] = 0xaa;
    assert(fat_mount(&v, partition, read_sector, NULL) == FatNotFat);
    assert(fat_mount_xueying_modem(&v, partition-sector, read_sector, NULL) == FatNotFat);
    put32(bpb+32, 81921);
    assert(fat_mount_xueying_modem(&v, partition, read_sector, NULL) == FatNotFat);
    put32(bpb+32, 81920);
    assert(!fat_mount_xueying_modem(&v, partition, read_sector, NULL));
    assert(!v.fat32 && v.size == partition && v.clusters == 19193 && v.data_offset == 27 * sector);
    FatFile f;
    char buf[4];
    assert(!fat_open(&v, "image/adsp_dtb.b00", &f));
    assert(f.size == 148 && !fat_read(&v, &f, 0, buf, sizeof buf) && !memcmp(buf, "test", 4));
    f.size = cluster + 1;
    assert(fat_read(&v, &f, cluster, buf, 1) == FatDamaged);
    f.first_cluster = v.clusters + 1;
    assert(!fat_read(&v, &f, cluster-1, buf, 1));
    ++f.first_cluster;
    unsigned before = reads;
    assert(fat_read(&v, &f, 0, buf, 1) == FatDamaged && reads == before);
    put32(bpb+32, 76800);
    assert(!fat_mount(&v, partition, read_sector, NULL));
    assert(!fat_mount_xueying_modem(&v, partition, read_sector, NULL));
    puts("PASS CPH2551 modem FAT16: strict default, ADSP lookup, physical end, invalid chain");
    return 0;
}
