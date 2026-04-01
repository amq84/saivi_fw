#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <string.h>

#include "m24sr.h"
#include "m24sr_tester.h"

static void print_hex(const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        printk("%02X", data[i]);
        if ((i + 1) % 16 == 0 && i + 1 < len) {
            printk("\n");
        } else if (i + 1 < len) {
            printk(" ");
        }
    }
    printk("\n");
}

void m24sr_tester_print_config(const struct m24sr_config *cfg)
{
    printk("--- M24SR configuration ---\n");
    printk("I2C device: %p\n", cfg->i2c);
    printk("I2C address: 0x%02X\n", cfg->i2c_addr);
    printk("GPIO device: %p\n", cfg->gpio);
    printk("RF_DISABLE pin: %d\n", cfg->rf_disable_pin);
    printk("GPO pin: %d\n", cfg->gpo_pin);
    printk("---------------------------\n");
}

static void print_result(const char *label, int ret)
{
    if (ret == 0) {
        printk("%s: OK\n", label);
    } else {
        printk("%s: ERROR %d\n", label, ret);
    }
}

int m24sr_tester_run(const struct m24sr_config *cfg)
{
    int ret;
    static uint8_t buffer[8192];
    size_t len;
    uint16_t memory_size = 0;

    m24sr_tester_print_config(cfg);

    printk("Initializing M24SR...\n");
    ret = m24sr_init(cfg);
    if (ret) {
        printk("m24sr_init() failed: %d\n", ret);
        return ret;
    }
    printk("Driver init done\n");

    printk("Disabling RF_DISABLE for MCU access\n");
    ret = m24sr_set_rf_disable(true);
    print_result("RF_DISABLE high", ret);
    k_msleep(20);

    printk("Scanning I2C bus...\n");
    m24sr_i2c_scan();

    if (device_is_ready(cfg->gpio)) {
        int gpo = gpio_pin_get(cfg->gpio, cfg->gpo_pin);
        if (gpo >= 0) {
            printk("GPO current state: %d\n", gpo);
        }
    }

    printk("Checking RF session...\n");
    ret = m24sr_get_session();
    print_result("m24sr_get_session", ret);
    if (ret != 0) {
        ret = m24sr_kill_rf_session();
        print_result("m24sr_kill_rf_session", ret);
    }

    printk("Reading System File (first 32 bytes)...\n");
    len = sizeof(buffer);
    ret = m24sr_read_system_file(buffer, &len);
    if (ret == 0) {
        printk("System file (%u bytes):\n", (unsigned)len);
        print_hex(buffer, len);
        if (len > 5) {
            printk("GPO mode register (offset 4): 0x%02X\n", buffer[4]);
        }
    } else {
        printk("m24sr_read_system_file failed: %d\n", ret);
    }

    printk("Configuring GPO mode using current value...\n");
    if (len > 5) {
        uint8_t gpo_mode = buffer[4];
        ret = m24sr_configure_gpo(gpo_mode);
        print_result("m24sr_configure_gpo", ret);
    } else {
        printk("Skipping GPO configure because system file read is invalid\n");
    }

    printk("Reading UID from tag...\n");
    len = sizeof(buffer);
    ret = m24sr_get_uid(buffer, &len);
    if (ret == 0) {
        printk("UID (%u bytes): ", (unsigned)len);
        print_hex(buffer, len);
    } else {
        printk("m24sr_get_uid failed: %d\n", ret);
    }

    printk("Reading memory size from CC file...\n");
    ret = m24sr_get_memory_size(&memory_size);
    if (ret == 0) {
        printk("Memory size: %u bytes\n", (unsigned)memory_size);
    } else {
        printk("m24sr_get_memory_size failed: %d\n", ret);
    }

    printk("Attempting to read NDEF data...\n");
    len = sizeof(buffer);
    ret = m24sr_read_ndef(buffer, &len);
    if (ret == 0) {
        printk("NDEF read (%u bytes):\n", (unsigned)len);
        print_hex(buffer, len);
    } else {
        printk("m24sr_read_ndef failed: %d\n", ret);
        if (memory_size == 0) {
            memory_size = 0x2000;
        }
        printk("Formatting NDEF area for %u bytes...\n", (unsigned)memory_size);
        ret = m24sr_format_ndef_area(memory_size);
        print_result("m24sr_format_ndef_area", ret);
        if (ret == 0) {
            len = sizeof(buffer);
            ret = m24sr_read_ndef(buffer, &len);
            if (ret == 0) {
                printk("NDEF read after format (%u bytes):\n", (unsigned)len);
                print_hex(buffer, len);
            } else {
                printk("m24sr_read_ndef after format failed: %d\n", ret);
            }
        }
    }

    printk("Selecting NDEF app and CC file to show the CC file contents...\n");
    ret = m24sr_select_ndef_app();
    print_result("m24sr_select_ndef_app", ret);
    if (ret == 0) {
        ret = m24sr_select_cc_file();
        print_result("m24sr_select_cc_file", ret);
        if (ret == 0) {
            len = 15;
            ret = m24sr_read_binary(0, buffer, len);
            if (ret == 0) {
                printk("CC file content:\n");
                print_hex(buffer, len);
            } else {
                printk("m24sr_read_binary(CC) failed: %d\n", ret);
            }
        }
    }

    printk("M24SR tester completed\n");
    return 0;
}
