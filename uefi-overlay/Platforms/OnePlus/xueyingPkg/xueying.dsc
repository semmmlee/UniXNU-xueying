##
#  SPDX-License-Identifier: BSD-2-Clause-Patent
#  OnePlus Open (CPH2551 / xueying, SM8550) UEFI platform package descriptor.
##

[Defines]
  PLATFORM_NAME                  = xueying
  PLATFORM_GUID                  = 377F5F91-9834-4169-B793-8DC22B8D1F44
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/xueyingPkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = xueyingPkg/xueying.fdf

!ifndef USE_CUSTOM_DISPLAY_DRIVER
  DEFINE USE_CUSTOM_DISPLAY_DRIVER = 0
!endif

!ifndef XUEYING_VENDOR_HW
  DEFINE XUEYING_VENDOR_HW       = 0
!endif

  # 0 = SM8550-AB
  SOC_TYPE                       = 0

!include KailuaPkg/KailuaPkg.dsc.inc

!if ($(USE_CUSTOM_DISPLAY_DRIVER) == 1) && ($(XUEYING_VENDOR_HW) == 0)
  !error Custom DisplayDxe chain requires XUEYING_VENDOR_HW = 1 and OEM Binaries/xueying inputs
!endif

[PcdsFixedAtBuild]
  # DDR Memory
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000

  # UEFI Stack (SM8550)
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0xA760D000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x40000

  # SMBIOS
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"OnePlus"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"Open"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"xueying"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"CPH2551"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"OP5973L1"

  # Simple Frame Buffer (unfolded inner display: 2440x2268, 32-bit BGRA, stride 9760)
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|2440
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2268
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferFontScale|3
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferDelay|0

  # Platform PEI
  gQcomPkgTokenSpaceGuid.PcdPlatformType|"LA"
!if $(XUEYING_VENDOR_HW) == 0
  gQcomPkgTokenSpaceGuid.PcdBuildXblHobs|FALSE
!endif

[LibraryClasses]
  MemoryMapLib|xueyingPkg/Library/MemoryMapLib/MemoryMapLib.inf
  ConfigurationMapLib|xueyingPkg/Library/ConfigurationMapLib/ConfigurationMapLib.inf
  HobLib|MdePkg/Library/DxeHobLib/DxeHobLib.inf
  FdtLib|MdePkg/Library/BaseFdtLib/BaseFdtLib.inf
  UniXNULib|UniXNUPkg/Library/UniXNULib/UniXNULib.inf

[Components]
  # Required UniXNU boot chain modules
  UniXNUPkg/Application/UniXNU/UniXNU.inf
  UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf
  DarwinBootPkg/Driver/DarwinBoot.inf
  UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf
  MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  FatPkg/EnhancedFatDxe/Fat.inf
