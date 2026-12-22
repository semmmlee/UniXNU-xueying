// SPDX-License-Identifier: BSD-2-Clause-Patent
// OnePlus Open (CPH2551 / xueying, SM8550, 16 GiB RAM) UEFI memory map.
// Reconciled against dumped CPH2551_16.0.5.1301(EX01) uefiplat.cfg and live Android DTB
// (/memory and /reserved-memory).

#include <Library/MemoryMapLib.h>

STATIC
EFI_MEMORY_REGION_DESCRIPTOR
gMemoryDescriptor[] = {
  // Name,                  Address,       Length,        HobOption,             ResourceType, ResourceAttribute, MemoryType, ArmAttribute

  // DDR Bank 0 regions (0x80000000..0x100000000, contiguous, 4 KiB-aligned)
  {"gunyah_hyp",            0x80000000,    0x00A00000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"cpusys_vm",             0x80A00000,    0x00400000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"NOMAP hyp-tags",        0x80E00000,    0x003D0000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"NOMAP 811D0000",        0x811D0000,    0x00030000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"RSRV0",                 0x81200000,    0x00800000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  {"XBL DT",                0x81A00000,    0x00040000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  {"XBL Ramdump",           0x81A40000,    0x001C0000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"AOP",                   0x81C00000,    0x000A0000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"AOP Config",            0x81CA0000,    0x00044000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"UEFI Log",              0x81CE4000,    0x00010000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"ChipInfo",              0x81CF4000,    0x0000C000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"SMEM",                  0x81D00000,    0x00200000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"ADSP MHI/Sync/TZ",      0x81F00000,    0x00900000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"RAM Partition",         0x82800000,    0x08000000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  {"PIL Reserved",          0x8A800000,    0x18280000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"ADSP SLPI tail",        0xA2A80000,    0x00800000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"Display Demura",        0xA3280000,    0x02300000,    AddMem,                MEM_RES,      SYS_MEM_CAP,       Reserv,     WRITE_THROUGH_XN},
  {"RAM Partition",         0xA5580000,    0x00B80000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  {"DBI Dump",              0xA6100000,    0x00F00000,    NoHob,                 MMAP_IO,      INITIALIZED,       Conv,       UNCACHED_UNBUFFERED_XN},
  {"FD Reserved",           0xA7000000,    0x00100000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK},
  // UEFI FD inside OEM 0xA7000000+0x400000 window (matches Resources/Configs/xueying.toml [uefi_fd])
  {"UEFI FD",               0xA7100000,    0x00300000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK},
  {"UEFI FD Reserved",      0xA7400000,    0x00200000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK},
  {"CPU Vectors",           0xA7600000,    0x00001000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK},
  {"Info Blk",              0xA7601000,    0x00001000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       RtData,     WRITE_BACK_XN},
  {"MMU PageTables",        0xA7602000,    0x00003000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"Log Buffer",            0xA7605000,    0x00008000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       RtData,     WRITE_BACK_XN},
  {"UEFI Stack",            0xA760D000,    0x00040000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"SEC Heap",              0xA764D000,    0x0008C000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"Sched Heap",            0xA76D9000,    0x00400000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"FV Region",             0xA7AD9000,    0x00400000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"UEFI RESV",             0xA7ED9000,    0x00127000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"Kernel",                0xA8000000,    0x10000000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  // ABL continuous splash framebuffer (unfolded inner panel: 2440x2268, 32-bit BGRA, stride 9760)
  {"Display Reserved",      0xB8000000,    0x02B00000,    AddMem,                MEM_RES,      SYS_MEM_CAP,       Reserv,     WRITE_THROUGH_XN},
  {"DXE Heap",              0xBAB00000,    0x0D1C0000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"DRAM gap 0xC7CC0000",   0xC7CC0000,    0x08340000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"ADSP Fixed DMA",        0xD0000000,    0x00010000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"DRAM gap 0xD0010000",   0xD0010000,    0x04CF0000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"mpss_dsm_region",       0xD4D00000,    0x03300000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"TZ/XBL_SC/CPUCP/QTEE",  0xD8000000,    0x00800000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"TZApps Reserved",       0xD8800000,    0x07400000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"TZ Tags Hole",          0xDFC00000,    0x01FB0000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"DRAM gap 0xE1BB0000",   0xE1BB0000,    0x04890000,    AddMem,                SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"hwfence-shmem",         0xE6440000,    0x002DD000,    AddMem,                MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"16GB SEA Guard",        0xE671D000,    0x0D0E3000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"Oplus VM Reserved",     0xF3800000,    0x0C000000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"NOMAP Upper",           0xFF800000,    0x00800000,    HobOnlyNoCacheSetting, MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},

  // DDR Bank 1 high regions (verified from live CPH2551 /memory node: 16 GiB unit)
  {"DRAM bank 1 low",       0x880000000ULL, 0x35700000ULL, AddMem,               SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"DRAM bank 1 high",      0x8C0000000ULL, 0x340000000ULL, AddMem,              SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},

  // Shared memory / IMEM
  {"AOP_SS_MSG_RAM",        0x0C300000,    0x00100000,    NoHob,                 MMAP_IO,      INITIALIZED,       Conv,       NS_DEVICE},
  {"IMEM Base",             0x14680000,    0x0002A000,    NoHob,                 MMAP_IO,      INITIALIZED,       Conv,       NS_DEVICE},
  {"IMEM Cookie Base",      0x146AA000,    0x00016000,    AddDev,                MMAP_IO,      INITIALIZED,       Conv,       NS_DEVICE},

  // SM8550 Register regions
  {"IPC_ROUTER_TOP",        0x00400000,    0x00100000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"SECURITY CONTROL",      0x00780000,    0x00007000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"QUP",                   0x00800000,    0x00300000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"PRNG_CFG_PRNG",         0x010C0000,    0x0000C000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"CRYPTO0 CRYPTO",        0x01DC0000,    0x00040000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"CORE_TOP_CSR",          0x01F00000,    0x00100000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"PERIPH_SS",             0x08800000,    0x00100000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"USB",                   0x0A600000,    0x00200000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"AOSS",                  0x0B000000,    0x04000000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"TLMM",                  0x0F000000,    0x01000000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"SMMU",                  0x15000000,    0x00200000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"APSS_HM",               0x17000000,    0x02000000,    AddDev,                MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
};

VOID
GetMemoryMap (
  OUT EFI_MEMORY_REGION_DESCRIPTOR **MemoryDescriptor,
  OUT UINT8                         *MemoryDescriptorCount)
{
  *MemoryDescriptor      = gMemoryDescriptor;
  *MemoryDescriptorCount = ARRAY_SIZE (gMemoryDescriptor);
}
