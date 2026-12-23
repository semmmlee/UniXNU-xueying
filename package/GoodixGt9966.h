// SPDX-License-Identifier: BSD-2-Clause-Patent
// Freestanding Goodix Berlin (GT9966) SPI touchscreen protocol core.
// Clean original implementation for OnePlus Open (xueying) inner touch panel;
// zero Linux/IOKit/vendor dependencies.
#ifndef GOODIX_GT9966_H
#define GOODIX_GT9966_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GT9966_MAX_CONTACTS      10u
#define GT9966_SPI_WRITE_FLAG    0xF0u
#define GT9966_SPI_READ_FLAG     0xF1u
#define GT9966_BOOTOPTION_ADDR   0x10000u
#define GT9966_IC_INFO_ADDR_A    0x10068u
#define GT9966_IC_INFO_ADDR_D    0x10070u
#define GT9966_DEV_CONFIRM_VAL   0xAAu
#define GT9966_HEAD_SIZE         8u
#define GT9966_POINT_SIZE        8u
#define GT9966_CHECKSUM_SIZE     2u
#define GT9966_IC_INFO_MIN_LEN   100u
#define GT9966_IC_INFO_MAX_LEN   1024u
#define GT9966_SPI_MAX_PREFIX    9u /* 1 flag + 4 addr + up to 4 dummy bytes */
#define GT9966_SCRATCH_SIZE      (GT9966_IC_INFO_MAX_LEN + GT9966_SPI_MAX_PREFIX + 23u)

#define GT9966_STATUS_TOUCH      (1u << 7)
#define GT9966_STATUS_REQUEST    (1u << 6)
#define GT9966_REQ_RESET         3u
#define GT9966_TYPE_STYLUS_HOVER 1u
#define GT9966_TYPE_STYLUS       3u

#define GT9966_DEFAULT_MAX_X     22680u
#define GT9966_DEFAULT_MAX_Y     24400u

#define GT9966_ERR_PARAM         (-22)
#define GT9966_ERR_IO            (-5)
#define GT9966_ERR_NODEV         (-19)
#define GT9966_ERR_BADMSG        (-74)
#define GT9966_ERR_CONNRESET     (-104)

struct gt9966_bus {
    void *ctx;
    int (*xfer)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len);
    void (*sleep_ms)(void *ctx, unsigned ms);
};

struct gt9966_contact {
    uint8_t active;
    uint8_t width;
    uint16_t raw_x;
    uint16_t raw_y;
    uint16_t x; /* normalized 0..32767 */
    uint16_t y; /* normalized 0..32767 */
};

struct gt9966_frame {
    uint8_t count;
    struct gt9966_contact contact[GT9966_MAX_CONTACTS];
};

struct gt9966 {
    struct gt9966_bus bus;
    uint8_t dummy_len;
    uint8_t ic_die_id;
    uint8_t ic_version_id;
    uint8_t confirm_ok;
    uint16_t ic_info_len;
    uint16_t head_len;
    uint16_t point_len;
    uint16_t max_x;
    uint16_t max_y;
    uint32_t ic_info_addr;
    uint32_t touch_data_addr;
    uint32_t config_id;
    uint32_t detail;
    const char *stage;
    uint8_t tx_buf[GT9966_SCRATCH_SIZE];
    uint8_t rx_buf[GT9966_SCRATCH_SIZE];
};

int gt9966_checksum_valid(const uint8_t *buf, size_t len);
int gt9966_is_dummy(const uint8_t *buf, size_t len);
int gt9966_parse_ic_info(struct gt9966 *tc, const uint8_t *buf, uint16_t len);
int gt9966_start(struct gt9966 *tc);
int gt9966_poll(struct gt9966 *tc, struct gt9966_frame *out);

#ifdef __cplusplus
}
#endif

#endif
