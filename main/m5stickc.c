// SPDX-License-Identifier: MIT
// Peripherals on the original M5StickC. GPIO9 and GPIO10 are LED outputs
// on this board only with dual-SPI flash. Never run this on a generic ESP32.
#include "m5stickc.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "sdkconfig.h"

#if !defined(CONFIG_IDF_TARGET_ESP32) || !defined(CONFIG_ESPTOOLPY_FLASHMODE_DIO)
#error "M5StickC requires an original ESP32 running DIO flash"
#endif

static const char *TAG = "stick";

esp_err_t stick_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *data, size_t n)
{
    return i2c_master_transmit_receive(dev, &reg, 1, data, n, 50);
}

esp_err_t stick_update(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t prev;
    ESP_RETURN_ON_ERROR(stick_read(dev, reg, &prev, 1), TAG, "read %02x", reg);
    uint8_t bytes[] = {reg, (prev & ~mask) | (value & mask)};
    if (bytes[1] != prev) {
        ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, bytes, sizeof(bytes), 50), TAG, "write %02x", reg);
        uint8_t actual;
        ESP_RETURN_ON_ERROR(stick_read(dev, reg, &actual, 1), TAG, "verify %02x", reg);
        ESP_RETURN_ON_FALSE(actual == bytes[1], ESP_ERR_INVALID_RESPONSE, TAG, "readback %02x", reg);
    }
    return ESP_OK;
}

static esp_err_t quiet(i2c_master_dev_handle_t axp, i2c_master_dev_handle_t imu)
{
    uint8_t id;
    ESP_RETURN_ON_ERROR(stick_read(axp, 0x03, &id, 1), TAG, "AXP192 ID");
    ESP_RETURN_ON_FALSE(id == 0x03, ESP_ERR_NOT_SUPPORTED, TAG, "unexpected PMU %02x", id);
    ESP_RETURN_ON_ERROR(stick_read(imu, 0x75, &id, 1), TAG, "MPU6886 ID");
    ESP_RETURN_ON_FALSE(id == 0x19, ESP_ERR_NOT_SUPPORTED, TAG, "unexpected IMU %02x", id);
    // Active-low IR and red LEDs. Hold TFT inputs low while its power is off.
    const gpio_num_t pins[] = {9, 10, 5, 13, 15, 18, 23};
    for (unsigned i = 0; i < sizeof(pins) / sizeof(pins[0]); ++i) {
        ESP_RETURN_ON_ERROR(gpio_set_level(pins[i], i < 2), TAG, "set pin");
        ESP_RETURN_ON_ERROR(gpio_set_direction(pins[i], GPIO_MODE_OUTPUT), TAG, "output pin");
    }
    ESP_RETURN_ON_ERROR(stick_update(imu, 0x6b, 0x40, 0x40), TAG, "IMU sleep");
    // GPIO0 high impedance disables the microphone LDO. Clear only EXTEN
    // (Grove boost), LDO3 (TFT) and LDO2 (backlight). The ESP32 uses DCDC1.
    ESP_RETURN_ON_ERROR(stick_update(axp, 0x90, 0x07, 0x07), TAG, "microphone supply");
    ESP_RETURN_ON_ERROR(stick_update(axp, 0x12, 0x4c, 0), TAG, "display and boost");
    ESP_LOGI(TAG, "AXP192 display, backlight, microphone and boost off, LEDs off, MPU6886 asleep");
    return ESP_OK;
}

esp_err_t stick_quiet(i2c_master_dev_handle_t *pmu)
{
    i2c_master_bus_config_t config = {
        .i2c_port = I2C_NUM_0, .sda_io_num = GPIO_NUM_21, .scl_io_num = GPIO_NUM_22,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&config, &bus), TAG, "I2C bus");
    i2c_device_config_t chip = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x34, .scl_speed_hz = 400000,
    };
    i2c_master_dev_handle_t axp = NULL, imu = NULL;
    esp_err_t err = i2c_master_bus_add_device(bus, &chip, &axp);
    if (err == ESP_OK) {
        chip.device_address = 0x68;
        err = i2c_master_bus_add_device(bus, &chip, &imu);
    }
    if (err == ESP_OK) {
        err = quiet(axp, imu);
    }
    if (imu) {
        i2c_master_bus_rm_device(imu);
    }
    if (err == ESP_OK && pmu) {
        *pmu = axp;
    } else {
        if (axp) {
            i2c_master_bus_rm_device(axp);
        }
        i2c_del_master_bus(bus);
    }
    return err;
}
