# Wave 4 on CPH2551

Experimental source port for macOS 27.3 (26C5035r), 16 KiB pages and the
unfolded inner panel. No physical device results or successful XNU build
are implied by the portable tests. Preserve the working boot image.

## Sources and scope

- The [UniXNU-sheng board](https://github.com/UniXNU/UniXNU-sheng/tree/70a78800ec3b7a0231007179ac9b112768b72d94/package)
  supplies the ADSP, GENI I2C, QCOM protocol cores, DP, external display,
  deferred registration, host tests and external vtable validation.
  [QcomDwc3](https://github.com/UniXNU/QcomDwc3/tree/7c13943a757cd5e0234b51e13b159c858de6b57b)
  supplies the SM8550 combo PHY clock and mux sequence. Retain SPDX notices
  and see LICENSE. The Linux QMP tables carry GPL-2.0-only and the text
  in LICENSES/GPL-2.0-only.txt.
- Hardware facts come from the live Open device tree. The [Open charger
  sources](https://github.com/OnePlusOSS/android_kernel_modules_and_devicetree_oneplus_sm8550/tree/oneplus/sm8550_b_16.0.0_oneplus_open/vendor/oplus/kernel/charger/v2)
  document the non-SOCCP PMIC property layout (oplus_hal_adsp.h and .c)
  and ZY0602 register selection (oplus_hal_bq27541.h and .c). Recheck
  the wire format before enabling on other boards or firmware variants.
- ADSP uses PAS, the firmware partition reader, the DTB at 0x9e980000 and
  the 0x4880000-byte reservation at 0x9ea00000. The PMIC channel has a
  bounded receive ring and one worker for BC, UCSI and Alt Mode messages.
  The first bring-up depends on matching device firmware, reachable GENI
  buses with I2C timing already configured and an active PMIC service.
- The 0x55 gauges on 0x880000 and 0x98c000 feed a single IOPMPowerSource.
  SOC uses DT weights 69 and 31. Only valid pairs are published. Compare
  voltage, current polarity and charging indications with stock telemetry.
  An invalid pair marks GaugeDataValid false. The last good percentage
  can remain visible. The OTG safety window expires independently.
- The TFA9873 code reads REV on 0x34, 0x35 and 0x36. The portable Q31 packer
  covers 48 kHz, two 1 ms blocks, four 32-bit slots, L/R/inverted L/zero.
  There is no audio output service, calibrated amplifier programming or
  AudioReach playback graph yet. Keep the outputs muted. A board-specific
  profile (odm/firmware/tfa98xx.cnt), calibration and protection data must
  stay private. Never reuse a Xiaomi amplifier configuration.

## Check before boot

Run `bash scripts/test-wave4.sh`, `python3 scripts/check-package.py --unixnu ../UniXNU`
and the UniXNU porting record check. Build ShengUfs and the display archive
after kernel preparation. Check the final link, external framebuffer
vtable validation and boot payload. Use temporary boot on the existing
dedicated unixnu setup. Preserve Data. Never flash or repartition as part
of this test. Start on battery with no accessory and retain a way back
to the last working boot.

## Device evidence to collect

1. Inspect [adsp], [battery-raw] and [amps]. The two valid bits should
   total 3. Zero amplifier IDs mean no confirmed response. The battery
   worker handles the read-only amplifier probe.
2. Check [usb pmic], [usb ucsi] and [usb host]. PMIC flags in hex use
   bits 0..6 for subscribed, AP enabled, requested, boost acknowledged,
   stopping, blocked and fresh safe cells. The high byte is the pending
   property. A request needs BC event 0x50, a local source role with a USB
   peripheral and two healthy cells above 15 percent. Detach, stale data,
   failed commands and lost permissions trigger the OFF path. Loss of the
   GLINK transport prevents confirmation until it recovers. Firmware must
   enforce electrical limits. The host role and ACK do not measure VBUS.
   Check attach and detach with a USB-C meter and a low-power mouse.
   Stop testing if VBUS remains sourced after removal. Never inject 5 V.
3. Confirm xHCI status low byte 1 and the device count before debugging
   HID. Test both orientations and repeated unplug/replug. USB data is
   High Speed. A powered dock may negotiate an independent power role.
4. Use a known DP Alt Mode cable and 1080p60 sink. Start with a direct
   connection. Check [dp] for hotplug, FSA4480, AUX, DPCD, EDID, training
   and stream stages. Confirm dispext0, real pixels, independent inner
   touch and continued inner scanout after disconnect. Test a DP-to-HDMI
   adapter only after DP succeeds. USB DisplayLink requires other software.
   The external screen uses timer VSync and slots 4..7. No PS5169 access,
   Xiaomi orientation GPIO, DP audio or USB3 data is enabled.

For isolation, replace dp=3 with dp=0 or adsp=2 with adsp=0. Set otg=0 to
disable AP and boost requests, amps=0 to skip amp reads, or battery=0 to
skip both gauge and amplifier probes. Remove a log option if adding an
argument would exceed 1000 bytes. Keep the ordinary boot free of data-reset.

## Wave 4.2 checks on CPH2551

Wave 4.1 reached ADSP stage 13. On the observed unpowered mouse attach,
UCSI reported 0x40390000 and the charger notified 0x50. PMIC flags stayed
at 0x61 (subscribed, blocked, safe cells). xHCI started and showed zero
devices. The previous log did not distinguish a timeout from a rejected
or non-echoing property write. Test the new path with a low-power mouse,
then detach and check that sourcing stops. An ACK alone cannot confirm
the voltage on the connector.

- In the PMIC row, set and fault are hex, with the property in the high
  byte (0x11 AP or 0x18 regulator). The low byte gives the target or the
  failure code (1 send, 2 lost packet, 3 rejected, 4 timeout, 5 refresh
  send failure, 6 stale status). The last SET response is shown as byte
  count, property, value and hexadecimal return code. A prior fault can
  remain visible after recovery. Check the current flags too.
- The direct USB-C monitor reached HPD with pin C. Kernel messages identified
  FSA4480 setup failure before AUX. Check mux, active, probed and i2c while
  connected. I2C results are 0 for success, -2 for map/clock, -4 busy,
  -5 protocol, -6 FIFO disabled, -7 unknown cold clock source, -8 pin map,
  -9 pin conflict, -10 pin readback, -11 GENI preparation and -20 minus
  the GENI error for a failed transfer. A zero before any probe is idle.
  Check DPCD, EDID, training and actual video separately.
- Hardware references include the live pinctrl nodes, the Open charger
  source linked above, [OnePlus pin control](https://github.com/OnePlusOSS/android_kernel_oneplus_sm8550/blob/oneplus/sm8550_b_16.0.0_oneplus_open/drivers/pinctrl/qcom/pinctrl-msm.c),
  [SM8550 pin functions](https://github.com/torvalds/linux/blob/master/drivers/pinctrl/qcom/pinctrl-sm8550.c),
  [SM8550 clocks](https://github.com/torvalds/linux/blob/master/drivers/clk/qcom/gcc-sm8550.c)
  and [GENI timing](https://github.com/torvalds/linux/blob/master/drivers/i2c/busses/i2c-qcom-geni.c).
