#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/sys/printk.h>

#include "m24sr.h"
#include "m24sr_tester.h"

int main(void)
{
    struct m24sr_config cfg = {
        .i2c = DEVICE_DT_GET(DT_NODELABEL(i2c1)),
        .i2c_addr = 0x56,
        .gpio = DEVICE_DT_GET(DT_NODELABEL(gpioa)),
        .rf_disable_pin = 7,
        .gpo_pin = 6,
    };

    return m24sr_tester_run(&cfg);
}
