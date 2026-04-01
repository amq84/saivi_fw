#ifndef M24SR_H
#define M24SR_H

#include <zephyr/device.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/gpio.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

struct m24sr_config {
    const struct device *i2c;
    uint16_t i2c_addr;

    const struct device *gpio;
    gpio_pin_t rf_disable_pin;
    gpio_pin_t gpo_pin;
};

int m24sr_init(const struct m24sr_config *cfg);

/* Session management */
int m24sr_get_session(void);
int m24sr_kill_rf_session(void);
int m24sr_deselect(void);

/* NDEF / ISO7816 */
int m24sr_select_ndef_app(void);
int m24sr_select_system_app(void);
int m24sr_select_cc_file(void);
int m24sr_select_ndef_file(void);
int m24sr_read_binary(uint16_t offset, uint8_t *data, size_t len);
int m24sr_update_binary(uint16_t offset, const uint8_t *data, size_t len);
int m24sr_read_ndef(uint8_t *data, size_t *len);
int m24sr_write_ndef(const uint8_t *data, size_t len);

/* System file operations */
int m24sr_read_system_file(uint8_t *data, size_t *len);
int m24sr_get_uid(uint8_t *uid, size_t *len);
int m24sr_get_memory_size(uint16_t *size);

/* Password protection */
int m24sr_verify_i2c_password(const uint8_t *password);
int m24sr_change_i2c_password(const uint8_t *old_pass, const uint8_t *new_pass);
int m24sr_enable_verification_requirement(void);
int m24sr_disable_verification_requirement(void);

/* GPO configuration */
int m24sr_configure_gpo(uint8_t mode);
int m24sr_wait_for_gpo(bool active, uint32_t timeout_ms);
int m24sr_format_ndef_area(uint16_t max_size);

/* RF_DISABLE pin control */
int m24sr_set_rf_disable(bool disable);

int m24sr_unlock_i2c(void);
void m24sr_reset_pcb(void);

/* Generic command */
int m24sr_transceive(uint8_t pcb,
                     const uint8_t *tx, size_t tx_len,
                     uint8_t *rx, size_t rx_len);

/* Utility */
void m24sr_i2c_scan(void);

#endif