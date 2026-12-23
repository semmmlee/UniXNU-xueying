// SPDX-License-Identifier: BSD-2-Clause-Patent
// Freestanding Goodix Berlin (GT9966) SPI touchscreen protocol core.
// Clean original implementation for OnePlus Open (xueying) inner touch panel.
#include "GoodixGt9966.h"
#include <string.h>

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint16_t norm_axis(uint32_t raw, uint32_t max_val) {
    if (max_val == 0u) return 0u;
    if (raw >= max_val) return 32767u;
    return (uint16_t)(((uint64_t)raw * 32767u + (max_val / 2u)) / max_val);
}

int gt9966_checksum_valid(const uint8_t *buf, size_t len) {
    if (!buf || len < GT9966_CHECKSUM_SIZE) return 0;
    uint32_t sum = 0u;
    const size_t body = len - GT9966_CHECKSUM_SIZE;
    for (size_t i = 0; i < body; ++i) sum += buf[i];
    return (uint16_t)sum == rd_le16(buf + body);
}

int gt9966_is_dummy(const uint8_t *buf, size_t len) {
    if (!buf || len == 0u) return 1;
    for (size_t i = 0; i < len; ++i) {
        if (buf[i] != 0x00u && buf[i] != 0xFFu) return 0;
    }
    return 1;
}

static int gt_spi_read(struct gt9966 *tc, uint32_t addr, uint8_t *out, size_t len) {
    const size_t prefix = 5u + (size_t)tc->dummy_len;
    if (!tc->bus.xfer || !out || len == 0u || prefix + len > sizeof(tc->tx_buf)) return GT9966_ERR_PARAM;
    tc->tx_buf[0] = GT9966_SPI_READ_FLAG;
    wr_be32(tc->tx_buf + 1u, addr);
    memset(tc->tx_buf + 5u, 0xFF, tc->dummy_len);
    memset(tc->tx_buf + prefix, 0x00, len);
    const int rc = tc->bus.xfer(tc->bus.ctx, tc->tx_buf, tc->rx_buf, prefix + len);
    if (rc != 0) return rc;
    memcpy(out, tc->rx_buf + prefix, len);
    return 0;
}

static int gt_spi_write(struct gt9966 *tc, uint32_t addr, const uint8_t *data, size_t len) {
    const size_t prefix = 5u;
    if (!tc->bus.xfer || !data || len == 0u || prefix + len > sizeof(tc->tx_buf)) return GT9966_ERR_PARAM;
    tc->tx_buf[0] = GT9966_SPI_WRITE_FLAG;
    wr_be32(tc->tx_buf + 1u, addr);
    memcpy(tc->tx_buf + prefix, data, len);
    return tc->bus.xfer(tc->bus.ctx, tc->tx_buf, tc->rx_buf, prefix + len);
}

static int gt_clear_status(struct gt9966 *tc) {
    const uint8_t zero = 0u;
    return gt_spi_write(tc, tc->touch_data_addr, &zero, 1u);
}

static int gt_dev_confirm(struct gt9966 *tc) {
    uint8_t expect[8], readback[8];
    memset(expect, GT9966_DEV_CONFIRM_VAL, sizeof(expect));
    for (unsigned attempt = 0; attempt < 3u; ++attempt) {
        if (gt_spi_write(tc, GT9966_BOOTOPTION_ADDR, expect, sizeof(expect)) != 0) return 0;
        memset(readback, 0, sizeof(readback));
        if (gt_spi_read(tc, GT9966_BOOTOPTION_ADDR, readback, sizeof(readback)) != 0) return 0;
        if (memcmp(expect, readback, sizeof(expect)) == 0) return 1;
        if (tc->bus.sleep_ms) tc->bus.sleep_ms(tc->bus.ctx, 5u);
    }
    return 0;
}

static int addr_plausible(uint32_t addr) {
    return addr >= 0x10000u && addr <= 0x3FFFFu;
}

int gt9966_parse_ic_info(struct gt9966 *tc, const uint8_t *buf, uint16_t len) {
    if (!tc || !buf || len < GT9966_IC_INFO_MIN_LEN) return GT9966_ERR_BADMSG;

    // Layout: [len:2] [version:16] [feature:10] [drv,sen,btn,force:4] [5 x (count:1 + u16[count])] [misc...]
    size_t off = 2u;
    tc->ic_die_id = buf[off + 2u];
    tc->ic_version_id = buf[off + 3u];
    tc->config_id = rd_le32(buf + off + 4u);
    off += 16u + 10u + 4u;

    int parsed_ok = 1;
    for (unsigned k = 0; k < 5u; ++k) {
        if (off >= (size_t)len) { parsed_ok = 0; break; }
        const size_t n = (size_t)buf[off++];
        if (n > 64u || off + n * 2u > (size_t)len) { parsed_ok = 0; break; }
        off += n * 2u;
    }

    // misc.touch_data_addr sits at misc+44, touch_data_head_len at misc+48, point_struct_len at misc+50.
    if (parsed_ok && off + 52u <= (size_t)len) {
        const uint32_t td = rd_le32(buf + off + 44u);
        const uint16_t hlen = rd_le16(buf + off + 48u);
        const uint16_t plen = rd_le16(buf + off + 50u);
        if (addr_plausible(td) && hlen == GT9966_HEAD_SIZE && plen == GT9966_POINT_SIZE) {
            tc->touch_data_addr = td;
            tc->head_len = hlen;
            tc->point_len = plen;
            return 0;
        }
    }

    // Fallback scan for (touch_data_addr, head_len=8, point_len=8) near misc region across Berlin A/B/D variants.
    const size_t start = 32u;
    const size_t limit = (size_t)len >= 54u ? (size_t)len - 54u : 0u;
    for (size_t scan = start; scan <= limit; ++scan) {
        const uint32_t td = rd_le32(buf + scan + 44u);
        const uint16_t hlen = rd_le16(buf + scan + 48u);
        const uint16_t plen = rd_le16(buf + scan + 50u);
        if (addr_plausible(td) && hlen == GT9966_HEAD_SIZE && plen == GT9966_POINT_SIZE) {
            // Confirm cmd_addr at misc+0 is also plausible to reject accidental matches.
            const uint32_t cmd_addr = rd_le32(buf + scan);
            if (addr_plausible(cmd_addr)) {
                tc->touch_data_addr = td;
                tc->head_len = hlen;
                tc->point_len = plen;
                return 0;
            }
        }
    }

    return GT9966_ERR_BADMSG;
}

int gt9966_start(struct gt9966 *tc) {
    static const struct { uint8_t dummy; uint32_t info_addr; } candidates[4] = {
        { 4u, GT9966_IC_INFO_ADDR_A },
        { 4u, GT9966_IC_INFO_ADDR_D },
        { 3u, GT9966_IC_INFO_ADDR_D },
        { 3u, GT9966_IC_INFO_ADDR_A },
    };
    if (!tc || !tc->bus.xfer) return GT9966_ERR_PARAM;

    if (tc->max_x == 0u) tc->max_x = GT9966_DEFAULT_MAX_X;
    if (tc->max_y == 0u) tc->max_y = GT9966_DEFAULT_MAX_Y;
    tc->head_len = GT9966_HEAD_SIZE;
    tc->point_len = GT9966_POINT_SIZE;
    tc->touch_data_addr = 0u;
    tc->ic_info_addr = 0u;
    tc->ic_info_len = 0u;
    tc->confirm_ok = 0u;
    tc->detail = 0u;
    tc->stage = "probe";

    int last_rc = GT9966_ERR_NODEV;
    uint8_t confirmed_dummy = 0u;
    uint8_t info_buf[GT9966_IC_INFO_MAX_LEN];

    for (unsigned i = 0; i < 4u; ++i) {
        tc->dummy_len = candidates[i].dummy;
        tc->ic_info_addr = candidates[i].info_addr;

        if (confirmed_dummy == 0u && gt_dev_confirm(tc)) {
            confirmed_dummy = tc->dummy_len;
            tc->confirm_ok = 1u;
        }

        uint8_t len_raw[2] = { 0u, 0u };
        tc->stage = "len";
        int rc = gt_spi_read(tc, tc->ic_info_addr, len_raw, sizeof(len_raw));
        if (rc != 0) {
            last_rc = rc;
            tc->detail = (tc->ic_info_addr & 0xFFFFu) | ((uint32_t)tc->dummy_len << 24);
            continue;
        }

        const uint16_t len = rd_le16(len_raw);
        if (len < GT9966_IC_INFO_MIN_LEN || len > GT9966_IC_INFO_MAX_LEN) {
            last_rc = GT9966_ERR_BADMSG;
            tc->detail = (uint32_t)len | ((uint32_t)tc->dummy_len << 24);
            continue;
        }

        tc->stage = "info";
        rc = gt_spi_read(tc, tc->ic_info_addr, info_buf, len);
        if (rc != 0) {
            last_rc = rc;
            continue;
        }
        if (gt9966_is_dummy(info_buf, len) || !gt9966_checksum_valid(info_buf, len)) {
            last_rc = GT9966_ERR_BADMSG;
            tc->detail = (uint32_t)len | ((uint32_t)info_buf[0] << 16) | ((uint32_t)tc->dummy_len << 24);
            continue;
        }

        tc->stage = "parse";
        rc = gt9966_parse_ic_info(tc, info_buf, len);
        if (rc != 0) {
            last_rc = rc;
            tc->detail = (uint32_t)len | ((uint32_t)tc->dummy_len << 24);
            continue;
        }

        tc->ic_info_len = len;
        tc->stage = "ok";
        (void)gt_clear_status(tc);
        return 0;
    }

    return last_rc;
}

int gt9966_poll(struct gt9966 *tc, struct gt9966_frame *out) {
    if (!tc || !out || tc->touch_data_addr == 0u) return GT9966_ERR_PARAM;
    memset(out, 0, sizeof(*out));

    // Read header (8B) + up to 2 contacts (16B) + checksum (2B) = 26B.
    uint8_t ev[GT9966_HEAD_SIZE + GT9966_MAX_CONTACTS * GT9966_POINT_SIZE + GT9966_CHECKSUM_SIZE];
    const size_t initial_len = GT9966_HEAD_SIZE + 2u * GT9966_POINT_SIZE + GT9966_CHECKSUM_SIZE;
    int rc = gt_spi_read(tc, tc->touch_data_addr, ev, initial_len);
    if (rc != 0) return rc;

    const uint8_t status = ev[0];
    if (status == 0u) return 0;

    if (!gt9966_checksum_valid(ev, GT9966_HEAD_SIZE)) {
        (void)gt_clear_status(tc);
        tc->detail = ((uint32_t)ev[0] << 24) | ((uint32_t)ev[2] << 16) | rd_le16(ev + 6u);
        return GT9966_ERR_BADMSG;
    }

    if (status & GT9966_STATUS_REQUEST) {
        (void)gt_clear_status(tc);
        if (ev[2] == GT9966_REQ_RESET) return GT9966_ERR_CONNRESET;
        return 0;
    }

    if (!(status & GT9966_STATUS_TOUCH)) {
        (void)gt_clear_status(tc);
        return 0;
    }

    const uint8_t touch_num = (uint8_t)(ev[2] & 0x0Fu);
    if (touch_num > GT9966_MAX_CONTACTS) {
        (void)gt_clear_status(tc);
        tc->detail = (uint32_t)touch_num;
        return GT9966_ERR_BADMSG;
    }

    if (touch_num > 2u) {
        const size_t extra = (size_t)(touch_num - 2u) * GT9966_POINT_SIZE;
        rc = gt_spi_read(tc, tc->touch_data_addr + (uint32_t)initial_len, ev + initial_len, extra);
        if (rc != 0) return rc;
    }

    if (touch_num > 0u) {
        const size_t payload_len = (size_t)touch_num * GT9966_POINT_SIZE + GT9966_CHECKSUM_SIZE;
        if (!gt9966_checksum_valid(ev + GT9966_HEAD_SIZE, payload_len)) {
            (void)gt_clear_status(tc);
            tc->detail = ((uint32_t)touch_num << 16) | rd_le16(ev + GT9966_HEAD_SIZE + (size_t)touch_num * GT9966_POINT_SIZE);
            return GT9966_ERR_BADMSG;
        }
    }

    // Clear the status byte so the controller releases the IRQ line.
    (void)gt_clear_status(tc);

    uint8_t active = 0u;
    for (uint8_t i = 0u; i < touch_num; ++i) {
        const uint8_t *pt = ev + GT9966_HEAD_SIZE + (size_t)i * GT9966_POINT_SIZE;
        const uint8_t type = (uint8_t)(pt[0] & 0x0Fu);
        if (type == GT9966_TYPE_STYLUS || type == GT9966_TYPE_STYLUS_HOVER) continue;
        const uint8_t id = (uint8_t)((pt[0] >> 4) & 0x0Fu);
        if (id >= GT9966_MAX_CONTACTS) continue;

        const uint16_t raw_x = rd_le16(pt + 2u);
        const uint16_t raw_y = rd_le16(pt + 4u);
        const uint16_t w = rd_le16(pt + 6u);

        struct gt9966_contact *c = &out->contact[id];
        c->active = 1u;
        c->width = w > 255u ? 255u : (uint8_t)w;
        c->raw_x = raw_x;
        c->raw_y = raw_y;
        c->x = norm_axis(raw_x, tc->max_x);
        c->y = norm_axis(raw_y, tc->max_y);
        ++active;
    }

    out->count = active;
    return 1;
}
