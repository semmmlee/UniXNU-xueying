# SPDX-License-Identifier: BSD-2-Clause-Patent
# Raw FFS files for OnePlus Open (xueying).
# Populate Binaries/xueying/RawFiles/ independently from your own device's OEM firmware
# only if enabling XUEYING_VENDOR_HW = 1 or USE_CUSTOM_DISPLAY_DRIVER = 1.
!if $(XUEYING_VENDOR_HW) == 1
  FILE FREEFORM = A1E235DE-E825-4591-9623-C43175811826 {
    SECTION UI = "SecParti.cfg"
    SECTION RAW = Binaries/xueying/RawFiles/SecParti.cfg
  }
!endif
