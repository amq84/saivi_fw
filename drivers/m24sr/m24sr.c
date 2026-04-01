#include "m24sr.h"
#include "m24sr_internal.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <string.h>

static struct m24sr_config dev;
/* Add this near the top of m24sr.c, after static dev declaration */
static uint8_t pcb_block = 0x02;
static bool session_open = false;

static uint8_t next_pcb(void)
{
    uint8_t pcb = pcb_block;
    pcb_block ^= 0x01;  /* toggle bit 0 between 0x02 and 0x03 */
    return pcb;
}

void m24sr_reset_pcb(void)
{
    pcb_block = 0x02;
    session_open = false;  /* force re-open on next ensure_session call */
}

/* M24SR Commands and constants */
#define M24SR_CMD_SELECT_APP      0xA4
#define M24SR_CMD_READ_BINARY     0xB0
#define M24SR_CMD_UPDATE_BINARY   0xD6
#define M24SR_CMD_VERIFY          0x20
#define M24SR_CMD_CHANGE          0x24

#define M24SR_APP_NDEF            {0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01}
#define M24SR_APP_SYSTEM          {0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x00}

#define M24SR_FILE_CC             0xE103
#define M24SR_FILE_NDEF           0x0001

#define M24SR_SW_SUCCESS          0x9000
#define M24SR_SW_SUCCESS_PARTIAL  0x9001

/* --------------------------------------------------------------- */
/* CRC */
/* --------------------------------------------------------------- */
uint16_t m24sr_crc(const uint8_t *data, size_t len)
{
    uint16_t crc = 0x6363;

    for (size_t i = 0; i < len; i++) {
        uint8_t ch = data[i] ^ (uint8_t)(crc & 0xFF);
        ch ^= (ch << 4);
        crc = (crc >> 8) ^
              ((uint16_t)ch << 8) ^
              ((uint16_t)ch << 3) ^
              ((uint16_t)ch >> 4);
    }
    return crc;
}

/* --------------------------------------------------------------- */
/* I2C password unlock (must call after selecting system file)     */
/* Default password = 16 zero bytes per delivery state (Table 6)  */
/* P1P2 = 0x0003 = I2C password (Table 38)                        */
/* --------------------------------------------------------------- */
int m24sr_unlock_i2c(void)
{
    static const uint8_t default_password[16] = {0};

    uint8_t cmd[5 + 16] = {
        0x00, 0x20,   /* CLA INS = Verify */
        0x00, 0x03,   /* P1 P2  = I2C password identifier */
        0x10          /* Lc     = 16 bytes */
    };
    memcpy(&cmd[5], default_password, 16);

    uint8_t resp[5];
    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) return ret;

    printk("  I2C unlock SW: %02X %02X\n", resp[1], resp[2]);
    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EACCES;
}

/* --------------------------------------------------------------- */
/* Chunked read — handles len > 246 bytes                          */
/* --------------------------------------------------------------- */
static int m24sr_read_binary_chunked(uint16_t offset,
                                     uint8_t *data, size_t len)
{
    size_t remaining = len;
    uint16_t cur_offset = offset;
    uint8_t *ptr = data;

    while (remaining > 0) {
        size_t chunk = remaining > 0xF6 ? 0xF6 : remaining;
        int ret = m24sr_read_binary(cur_offset, ptr, chunk);
        if (ret) return ret;
        ptr        += chunk;
        cur_offset += chunk;
        remaining  -= chunk;
    }
    return 0;
}

static int m24sr_update_binary_chunked(uint16_t offset, const uint8_t *data, size_t len)
{
    size_t remaining = len;
    uint16_t cur_offset = offset;
    const uint8_t *ptr = data;

    while (remaining > 0) {
        size_t chunk = remaining > 0xF6 ? 0xF6 : remaining;
        int ret = m24sr_update_binary(cur_offset, ptr, chunk);
        if (ret) return ret;
        ptr        += chunk;
        cur_offset += chunk;
        remaining  -= chunk;
    }
    return 0;
}
/* --------------------------------------------------------------- */
/* Init */
/* --------------------------------------------------------------- */
int m24sr_init(const struct m24sr_config *cfg)
{
    dev = *cfg;

    if (!device_is_ready(dev.i2c)) {
        return -ENODEV;
    }

    if (!device_is_ready(dev.gpio)) {
        return -ENODEV;
    }

    gpio_pin_configure(dev.gpio, dev.rf_disable_pin, GPIO_OUTPUT_HIGH);
    gpio_pin_configure(dev.gpio, dev.gpo_pin, GPIO_INPUT);

    k_msleep(10);

    return 0;
}

/* --------------------------------------------------------------- */
/* I2C scan */
/* --------------------------------------------------------------- */
void m24sr_i2c_scan(void)
{
    printk("\n--- I2C Scan ---\n");

    for (uint16_t addr = 0x08; addr <= 0x77; addr++) {
        if (i2c_write(dev.i2c, NULL, 0, addr) == 0) {
            printk("Device at 0x%02X\n", addr);
        }
    }
}

int m24sr_set_rf_disable(bool disable)
{
    if (!device_is_ready(dev.gpio)) {
        return -ENODEV;
    }

    return gpio_pin_set(dev.gpio, dev.rf_disable_pin, disable ? 1 : 0);
}

int m24sr_wait_for_gpo(bool active, uint32_t timeout_ms)
{
    if (!device_is_ready(dev.gpio)) {
        return -ENODEV;
    }

    uint64_t deadline = k_uptime_get() + timeout_ms;
    while (k_uptime_get() < deadline) {
        int val = gpio_pin_get(dev.gpio, dev.gpo_pin);
        if (val < 0) {
            return val;
        }
        if (val == (active ? 1 : 0)) {
            return 0;
        }
        k_msleep(1);
    }
    return -ETIMEDOUT;
}

static int m24sr_wait_for_response(uint32_t timeout_ms)
{
    if (device_is_ready(dev.gpio)) {
        int ret = m24sr_wait_for_gpo(false, 50);
        if (ret != 0 && ret != -ETIMEDOUT) {
            return ret;
        }
        return m24sr_wait_for_gpo(true, timeout_ms);
    }
    return -ENODEV;
}

/* --------------------------------------------------------------- */
/* Poll ACK with mandatory minimum delay                           */
/* --------------------------------------------------------------- */
static int poll_ack(uint32_t timeout_ms)
{
    /* Minimum delay before polling — chip needs time to process */
    k_msleep(5);

    uint64_t deadline = k_uptime_get() + timeout_ms;
    while (k_uptime_get() < deadline) {
        if (i2c_write(dev.i2c, NULL, 0, dev.i2c_addr) == 0) {
            return 0;
        }
        k_msleep(2);
    }
    return -ETIMEDOUT;
}

/* --------------------------------------------------------------- */
/* Ensure session is open before any command sequence              */
/* --------------------------------------------------------------- */
static int ensure_session(void)
{
    uint8_t cmd = 0x26;
    int ret = i2c_write(dev.i2c, &cmd, 1, dev.i2c_addr);
    if (ret == 0) {
        session_open = true;
        pcb_block = 0x02;
        k_msleep(5);
        return 0;
    }
    /* If NACK, RF session may be active — kill it */
    cmd = 0x52;
    ret = i2c_write(dev.i2c, &cmd, 1, dev.i2c_addr);
    if (ret == 0) {
        session_open = true;
        pcb_block = 0x02;
        k_msleep(5);
    }
    return ret;
}

/* --------------------------------------------------------------- */
/* Build frame */
/* --------------------------------------------------------------- */
static int build_frame(uint8_t pcb,
                       const uint8_t *payload, size_t plen,
                       uint8_t *out)
{
    out[0] = pcb;
    memcpy(&out[1], payload, plen);

    uint16_t crc = m24sr_crc(out, 1 + plen);
    out[1 + plen] = crc & 0xFF;
    out[2 + plen] = crc >> 8;

    return 1 + plen + 2;
}

/* --------------------------------------------------------------- */
/* Transceive */
/* --------------------------------------------------------------- */
static int verify_frame_crc(const uint8_t *frame, size_t len)
{
    if (len < 3) {
        return -EIO;
    }

    uint16_t crc = m24sr_crc(frame, len - 2);
    uint16_t received = frame[len - 2] | (frame[len - 1] << 8);
    return (crc == received) ? 0 : -EIO;
}


/* --------------------------------------------------------------- */
/* Transceive                                                       */
/* --------------------------------------------------------------- */
int m24sr_transceive(uint8_t pcb,
                     const uint8_t *tx, size_t tx_len,
                     uint8_t *rx, size_t rx_len)
{
    uint8_t frame[260];
    int len = build_frame(pcb, tx, tx_len, frame);

    int ret = i2c_write(dev.i2c, frame, len, dev.i2c_addr);
    if (ret) {
        printk("TX failed: %d\n", ret);
        return ret;
    }

    ret = poll_ack(2000);
    if (ret) {
        printk("Poll timeout\n");
        return ret;
    }

    ret = i2c_read(dev.i2c, rx, rx_len, dev.i2c_addr);
    if (ret) {
        printk("RX failed: %d\n", ret);
        return ret;
    }

    return verify_frame_crc(rx, rx_len);
}

/* --------------------------------------------------------------- */
/* Session */
/* --------------------------------------------------------------- */
int m24sr_get_session(void)
{
    if (session_open) return 0;
    uint8_t cmd = 0x26;
    int ret = i2c_write(dev.i2c, &cmd, 1, dev.i2c_addr);
    if (ret == 0) {
        session_open = true;
        pcb_block = 0x02;   /* reset block number on new session */
    }
    return ret;
}

int m24sr_kill_rf_session(void)
{
    uint8_t cmd = 0x52;
    int ret = i2c_write(dev.i2c, &cmd, 1, dev.i2c_addr);
    if (ret == 0) {
        session_open = false;
    }
    return ret;
}

int m24sr_deselect(void)
{
    uint8_t cmd = 0xC2;
    int ret = i2c_write(dev.i2c, &cmd, 1, dev.i2c_addr);
    if (ret == 0) {
        session_open = false;
    }
    return ret;
}

/* --------------------------------------------------------------- */
/* NDEF */
/* --------------------------------------------------------------- */
int m24sr_select_ndef_app(void)
{
    static const uint8_t cmd[] = {
        0x00, 0xA4, 0x04, 0x00,
        0x07,
        0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01,
        0x00    /* Le — was missing */
    };
    uint8_t resp[5];
    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) return ret;
    printk("  SW: %02X %02X\n", resp[1], resp[2]);
    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EIO;
}

int m24sr_select_system_app(void)
{
    static const uint8_t cmd[] = {
        0x00, 0xA4, 0x04, 0x00,
        0x05,
        0xA0, 0x00, 0x00, 0x00, 0x01
    };

    uint8_t resp[5];

    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) return ret;

    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EIO;
}

int m24sr_select_cc_file(void)
{
    uint8_t cmd[] = {0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x03};
    uint8_t resp[5];
    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) return ret;
    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EIO;
}

int m24sr_select_ndef_file(void)
{
    uint8_t cmd[] = {0x00, 0xA4, 0x00, 0x0C, 0x02, 0x00, 0x01};
    uint8_t resp[5];

    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) return ret;

    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EIO;
}

int m24sr_read_binary(uint16_t offset, uint8_t *data, size_t len)
{
    // CORRECT — add guard
    if (len > 0xF6) return -EINVAL; // datasheet max is 246 bytes (0xF6)
    uint8_t cmd[5] = {0x00, 0xB0, (offset >> 8) & 0xFF, offset & 0xFF, (uint8_t)len};
    uint8_t resp[261]; // PCB + data + SW1 + SW2 + CRC

    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, len + 5);
    if (ret) return ret;

    if (resp[1 + len] != 0x90 || resp[2 + len] != 0x00) {
        return -EIO;
    }

    memcpy(data, &resp[1], len);
    return 0;
}

int m24sr_update_binary(uint16_t offset, const uint8_t *data, size_t len)
{
    uint8_t cmd[5 + 255]; // Header + max data
    cmd[0] = 0x00;
    cmd[1] = 0xD6;
    cmd[2] = (offset >> 8) & 0xFF;
    cmd[3] = offset & 0xFF;
    cmd[4] = len;
    memcpy(&cmd[5], data, len);

    uint8_t resp[5];

    int ret = m24sr_transceive(next_pcb(), cmd, 5 + len, resp, sizeof(resp));
    if (ret) return ret;

    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EIO;
}

int m24sr_read_ndef(uint8_t *data, size_t *len)
{
    m24sr_reset_pcb();
    int ret = ensure_session();  /* add this */
    if (ret) return ret;
    uint8_t cc_data[15];

    ret = m24sr_select_ndef_app();
    if (ret) return ret;

    ret = m24sr_select_cc_file();
    if (ret) return ret;

    ret = m24sr_read_binary(0, cc_data, sizeof(cc_data));
    if (ret) return ret;

    uint16_t max_ndef_size = (cc_data[11] << 8) | cc_data[12];

    ret = m24sr_select_ndef_file();
    if (ret) { printk("read_ndef: select ndef file failed %d\n", ret); return ret; }

    uint8_t nlen[2];
    ret = m24sr_read_binary(0, nlen, sizeof(nlen));
    if (ret) { printk("read_ndef: read NLEN failed %d\n", ret); return ret; }

    uint16_t ndef_length = (nlen[0] << 8) | nlen[1];
    printk("  NDEF length=%u max=%u buf=%u\n",
           ndef_length, max_ndef_size, (unsigned)*len);

    if (ndef_length == 0)              { *len = 0; return 0; }
    if (ndef_length > max_ndef_size)   { printk("  NDEF length corrupt\n"); return -EIO; }
    if (*len < ndef_length)            {
        printk("  Buffer too small: need %u have %u\n",
               ndef_length, (unsigned)*len);
        return -ENOBUFS;
    }

    /* Use chunked read — NDEF data starts at offset 2 (after NLEN) */
    ret = m24sr_read_binary_chunked(2, data, ndef_length);
    if (ret) return ret;

    *len = ndef_length;
    return 0;
}

int m24sr_write_ndef(const uint8_t *data, size_t len)
{
    m24sr_reset_pcb();

    int ret = m24sr_select_ndef_app();
    if (ret) return ret;

    ret = m24sr_select_ndef_file();
    if (ret) return ret;

    /* Step 1: Set NLEN=0 to invalidate during write (Section 8.9) */
    uint8_t zero[2] = {0x00, 0x00};
    ret = m24sr_update_binary(0, zero, 2);
    if (ret) return ret;

    /* Step 2: Write NDEF data starting at offset 2 */
    ret = m24sr_update_binary_chunked(2, data, len);
    if (ret) return ret;

    /* Step 3: Write final NLEN */
    uint8_t nl_len[2] = {(len >> 8) & 0xFF, len & 0xFF};
    ret = m24sr_update_binary(0, nl_len, 2);
    if (ret) return ret;

    return 0;
}

/* --------------------------------------------------------------- */
/* System file operations */
/* --------------------------------------------------------------- */
static int m24sr_select_system_file(void)
{
    uint8_t cmd[] = {0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x01};
    uint8_t resp[5];

    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) return ret;

    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EIO;
}

int m24sr_configure_gpo(uint8_t mode)
{
    m24sr_reset_pcb();

    int ret = ensure_session();  /* add this */
    if (ret) return ret;

    ret = m24sr_select_ndef_app();
    if (ret) return ret;

    ret = m24sr_select_system_file();
    if (ret) return ret;

    /* System file write requires I2C SuperUser rights (Section 3.5) */
    ret = m24sr_unlock_i2c();
    if (ret) { printk("configure_gpo: unlock failed %d\n", ret); return ret; }

    return m24sr_update_binary(0x0004, &mode, 1);
}

int m24sr_format_ndef_area(uint16_t max_size)
{
    ARG_UNUSED(max_size);
    /* CC file is read-only (Section 3.1.2) — cannot be written.
     * Just invalidate the NDEF file by zeroing NLEN. */
    m24sr_reset_pcb();

    int ret = ensure_session();  /* add this */
    if (ret) return ret;

    ret = m24sr_select_ndef_app();
    if (ret) return ret;

    ret = m24sr_select_ndef_file();
    if (ret) return ret;

    uint8_t nlen[2] = {0x00, 0x00};
    ret = m24sr_update_binary(0, nlen, sizeof(nlen));
    if (ret) return ret;

    printk("NDEF area formatted (NLEN cleared)\n");
    return 0;
}

int m24sr_read_system_file(uint8_t *data, size_t *len)
{
    m24sr_reset_pcb();

    /* Re-open session to guarantee clean state */
    int ret = ensure_session();
    if (ret) { printk("sys: session failed %d\n", ret); return ret; }

    ret = m24sr_select_ndef_app();
    if (ret) { printk("sys: select app failed %d\n", ret); return ret; }

    /* Select System file FID=0xE101 */
    uint8_t cmd[] = {0x00, 0xA4, 0x00, 0x0C, 0x02, 0xE1, 0x01};
    uint8_t resp[5];
    ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) { printk("sys: select file failed %d\n", ret); return ret; }
    if (resp[1] != 0x90 || resp[2] != 0x00) {
        printk("sys: SW=%02X %02X\n", resp[1], resp[2]);
        return -EIO;
    }

    /* Read 16 bytes first */
    size_t to_read = (*len < 18) ? *len : 18;
    size_t first_chunk = (to_read > 16) ? 16 : to_read;

    ret = m24sr_read_binary(0, data, first_chunk);
    if (ret) { printk("sys: read chunk1 failed %d\n", ret); return ret; }

    /* Read remaining bytes if needed */
    if (to_read > 16) {
        ret = m24sr_read_binary(16, data + 16, to_read - 16);
        if (ret) { printk("sys: read chunk2 failed %d\n", ret); return ret; }
    }

    *len = to_read;
    return 0;
}

int m24sr_get_uid(uint8_t *uid, size_t *len)
{
    uint8_t sys_data[18];
    size_t sys_len = sizeof(sys_data);

    int ret = m24sr_read_system_file(sys_data, &sys_len);
    if (ret) return ret;

    if (*len < 7) return -ENOBUFS;

    /* Table 6: UID at offset 0x08, 7 bytes */
    memcpy(uid, &sys_data[0x08], 7);
    *len = 7;
    return 0;
}

int m24sr_get_memory_size(uint16_t *size)
{
    m24sr_reset_pcb();
    int ret = ensure_session();  /* add this */
    if (ret) return ret;

    ret = m24sr_select_ndef_app();
    if (ret) return ret;
    ret = m24sr_select_cc_file();
    if (ret) return ret;
    uint8_t cc_data[15];
    ret = m24sr_read_binary(0, cc_data, sizeof(cc_data));
    if (ret) return ret;
    *size = (cc_data[11] << 8) | cc_data[12];
    return 0;
}

/* --------------------------------------------------------------- */
/* Password protection */
/* --------------------------------------------------------------- */
int m24sr_verify_i2c_password(const uint8_t *password)
{
    uint8_t cmd[5 + 16] = {0x00, 0x20, 0x00, 0x01, 0x10};
    memcpy(&cmd[5], password, 16);

    uint8_t resp[5];

    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) return ret;

    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EACCES;
}

int m24sr_change_i2c_password(const uint8_t *old_pass, const uint8_t *new_pass)
{
    uint8_t cmd[5 + 32] = {0x00, 0x24, 0x00, 0x01, 0x20};
    memcpy(&cmd[5], old_pass, 16);
    memcpy(&cmd[21], new_pass, 16);

    uint8_t resp[5];

    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) return ret;

    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EACCES;
}

int m24sr_enable_verification_requirement(void)
{
    uint8_t cmd[] = {0x00, 0x28, 0x00, 0x01};
    uint8_t resp[5];

    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) return ret;

    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EIO;
}

int m24sr_disable_verification_requirement(void)
{
    uint8_t cmd[] = {0x00, 0x26, 0x00, 0x01};
    uint8_t resp[5];

    int ret = m24sr_transceive(next_pcb(), cmd, sizeof(cmd), resp, sizeof(resp));
    if (ret) return ret;

    return (resp[1] == 0x90 && resp[2] == 0x00) ? 0 : -EIO;
}