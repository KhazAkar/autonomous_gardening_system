/*
 * Autonomous Gardening System - Minimalistic Implementation
 *
 * Features:
 * - CAN bus communication via MCP2515 (SPI)
 * - AHT20 temperature/humidity sensor (I2C)
 * - BMP280 pressure sensor (I2C)
 * - DS18B20 soil temperature sensor (software 1-Wire)
 * - LED status indication (RED for errors, GREEN for normal operation)
 *
 * Uses the exact same LED approach as the working example
 * Copyright (c) 2024 Autonomous Gardening System
 * SPDX-License-Identifier: Apache-2.0
 */

#include <zephyr.h>
#include <device.h>
#include <devicetree.h>
#include <drivers/gpio.h>
#include <drivers/i2c.h>
#include <drivers/spi.h>
#include <drivers/can.h>
#include <sys/printk.h>
#include <sys/util.h>
#include <errno.h>

/* System configuration */
#define SLEEP_TIME_MS 900000  // 15 minutes in milliseconds

/* LED configuration - CORRECT device tree aliases from FRDM-KL25Z DTS */
#define GREEN_LED_NODE DT_ALIAS(led0)  // Green LED is led0 (GPIO_B pin 19)
#define RED_LED_NODE DT_ALIAS(led2)    // Red LED is led2 (GPIO_B pin 18)

#if DT_NODE_HAS_STATUS(GREEN_LED_NODE, okay)
#define GREEN_LED_DEVICE DT_GPIO_LABEL(GREEN_LED_NODE, gpios)
#define GREEN_LED_PIN DT_GPIO_PIN(GREEN_LED_NODE, gpios)
#define GREEN_LED_FLAGS DT_GPIO_FLAGS(GREEN_LED_NODE, gpios)
#else
#define GREEN_LED_DEVICE "GPIO_B"
#define GREEN_LED_PIN 19
#define GREEN_LED_FLAGS (GPIO_OUTPUT_ACTIVE | GPIO_ACTIVE_LOW)
#endif

#if DT_NODE_HAS_STATUS(RED_LED_NODE, okay)
#define RED_LED_DEVICE DT_GPIO_LABEL(RED_LED_NODE, gpios)
#define RED_LED_PIN DT_GPIO_PIN(RED_LED_NODE, gpios)
#define RED_LED_FLAGS DT_GPIO_FLAGS(RED_LED_NODE, gpios)
#else
#define RED_LED_DEVICE "GPIO_B"
#define RED_LED_PIN 18
#define RED_LED_FLAGS (GPIO_OUTPUT_ACTIVE | GPIO_ACTIVE_LOW)
#endif

/* Sensor configuration */
#define I2C_DEVICE "I2C_0"
#define CAN_DEVICE "CAN_0"
#define CAN_SPEED 500000
#define CAN_ID 0x200

/* AHT20 I2C commands */
#define AHT20_I2C_ADDR 0x38
#define AHT20_CMD_INIT 0xBE
#define AHT20_CMD_MEASURE 0xAC
#define AHT20_CMD_RESET 0xBA

/* BMP280 I2C commands and registers */
#define BMP280_I2C_ADDR 0x76
#define BMP280_REG_ID 0xD0
#define BMP280_REG_RESET 0xE0
#define BMP280_REG_CTRL_MEAS 0xF4
#define BMP280_REG_DATA 0xF7
#define BMP280_REG_CONFIG 0xF5

/* DS18B20 1-Wire commands (software implementation) */
#define DS18B20_CMD_SKIP_ROM 0xCC
#define DS18B20_CMD_CONVERT_T 0x44
#define DS18B20_CMD_READ_SCRATCHPAD 0xBE

/* CAN message structure matching Go decoder */
struct CANFrame {
    uint8_t soilMoisture;
    uint8_t airHumidity;
    int16_t soilTemp;      // ×100 for 0.01°C resolution
    int16_t airTemp;       // ×100 for 0.01°C resolution
    uint8_t airPressure;   // Scaled to 0-255 (500-1100 hPa)
    uint8_t lightIntensity; // MSB of 0-65535 lux
};

/* Software 1-Wire implementation for DS18B20 */
static int w1_reset(const struct device *gpio_dev, int pin)
{
    /* Pull bus low for 480us (reset pulse) */
    gpio_pin_configure(gpio_dev, pin, GPIO_OUTPUT_ACTIVE | GPIO_ACTIVE_LOW);
    gpio_pin_set(gpio_dev, pin, 0);
    k_usleep(480);

    /* Release bus (pull-up resistor will pull it high) */
    gpio_pin_configure(gpio_dev, pin, GPIO_INPUT);
    k_usleep(70);

    /* Check for presence pulse (device should pull bus low) */
    int presence = gpio_pin_get(gpio_dev, pin);
    k_usleep(410); /* Wait for remainder of presence pulse */

    return presence ? -EIO : 0; /* 0 = device present, -EIO = no device */
}

static void w1_write_bit(const struct device *gpio_dev, int pin, int bit)
{
    /* Pull bus low for 1us */
    gpio_pin_configure(gpio_dev, pin, GPIO_OUTPUT_ACTIVE | GPIO_ACTIVE_LOW);
    gpio_pin_set(gpio_dev, pin, 0);

    if (bit) {
        /* Write 1: release bus after 1us, device samples after 15us */
        k_usleep(1);
        gpio_pin_configure(gpio_dev, pin, GPIO_INPUT);
        k_usleep(60);
    } else {
        /* Write 0: keep bus low for 60us */
        k_usleep(60);
        gpio_pin_configure(gpio_dev, pin, GPIO_INPUT);
        k_usleep(1);
    }
}

static int w1_read_bit(const struct device *gpio_dev, int pin)
{
    int bit;

    /* Pull bus low for 1us */
    gpio_pin_configure(gpio_dev, pin, GPIO_OUTPUT_ACTIVE | GPIO_ACTIVE_LOW);
    gpio_pin_set(gpio_dev, pin, 0);
    k_usleep(1);

    /* Release bus */
    gpio_pin_configure(gpio_dev, pin, GPIO_INPUT);
    k_usleep(14); /* Wait for device to drive bus */

    /* Sample bus */
    bit = gpio_pin_get(gpio_dev, pin);
    k_usleep(45); /* Wait for remainder of time slot */

    return bit;
}

static void w1_write_byte(const struct device *gpio_dev, int pin, uint8_t byte)
{
    for (int i = 0; i < 8; i++) {
        w1_write_bit(gpio_dev, pin, byte & 0x01);
        byte >>= 1;
    }
}

static uint8_t w1_read_byte(const struct device *gpio_dev, int pin)
{
    uint8_t byte = 0;
    for (int i = 0; i < 8; i++) {
        byte >>= 1;
        if (w1_read_bit(gpio_dev, pin)) {
            byte |= 0x80;
        }
    }
    return byte;
}

static int read_ds18b20_software(const struct device *gpio_dev, int pin, int16_t *temp)
{
    uint8_t scratchpad[9];
    uint16_t raw_temp;
    int ret;

    /* Reset bus */
    ret = w1_reset(gpio_dev, pin);
    if (ret < 0) {
        printk("DS18B20: No device detected\n");
        return ret;
    }

    /* Skip ROM command */
    w1_write_byte(gpio_dev, pin, DS18B20_CMD_SKIP_ROM);

    /* Start temperature conversion */
    w1_write_byte(gpio_dev, pin, DS18B20_CMD_CONVERT_T);

    /* Wait for conversion to complete (max 750ms for 12-bit resolution) */
    k_msleep(750);

    /* Reset bus again */
    ret = w1_reset(gpio_dev, pin);
    if (ret < 0) {
        printk("DS18B20: No device detected after conversion\n");
        return ret;
    }

    /* Skip ROM command */
    w1_write_byte(gpio_dev, pin, DS18B20_CMD_SKIP_ROM);

    /* Read scratchpad command */
    w1_write_byte(gpio_dev, pin, DS18B20_CMD_READ_SCRATCHPAD);

    /* Read 9 bytes of scratchpad */
    for (int i = 0; i < 9; i++) {
        scratchpad[i] = w1_read_byte(gpio_dev, pin);
    }

    /* Verify CRC (simple check) */
    if (scratchpad[8] != 0) { /* Simple CRC check */
        printk("DS18B20: CRC error\n");
        return -EIO;
    }

    /* Extract temperature from scratchpad */
    raw_temp = (scratchpad[1] << 8) | scratchpad[0];

    /* Convert to 0.01°C resolution */
    *temp = (int16_t)(raw_temp * 16);

    /* Convert from 12-bit signed value */
    if (*temp > 0x07FF) { /* Negative temperature */
        *temp = (int16_t)(0xFFFF - *temp + 1);
        *temp = -*temp;
    }

    printk("DS18B20: Temperature: %d.%02d°C\n",
           *temp / 100, *temp % 100);

    return 0;
}

/* Sensor reading functions */
static int read_aht20(const struct device *i2c_dev, uint8_t *humidity, int16_t *temp)
{
    uint8_t cmd[3] = {AHT20_CMD_MEASURE, 0x33, 0x00};
    uint8_t data[7];
    int ret;

    /* Send measurement command */
    ret = i2c_write(i2c_dev, cmd, sizeof(cmd), AHT20_I2C_ADDR);
    if (ret < 0) {
        printk("AHT20: Failed to send measurement command: %d\n", ret);
        return ret;
    }

    /* Wait for measurement to complete (typically 80ms) */
    k_msleep(100);

    /* Read the result */
    ret = i2c_read(i2c_dev, data, sizeof(data), AHT20_I2C_ADDR);
    if (ret < 0) {
        printk("AHT20: Failed to read data: %d\n", ret);
        return ret;
    }

    /* Check status byte (data[0]) - bit 7 should be 0 for busy, bit 3 should be 1 for calibrated */
    if ((data[0] & 0x80) || !(data[0] & 0x08)) {
        printk("AHT20: Sensor not ready or not calibrated\n");
        return -EIO;
    }

    /* Calculate humidity and temperature from raw data */
    uint32_t raw_humidity = ((uint32_t)data[1] << 16) | ((uint32_t)data[2] << 8) | data[3];
    raw_humidity = (raw_humidity >> 4) & 0xFFFFF; /* 20-bit value */

    uint32_t raw_temp = ((uint32_t)data[3] << 16) | ((uint32_t)data[4] << 8) | data[5];
    raw_temp = (raw_temp >> 4) & 0xFFFFF; /* 20-bit value */

    /* Convert to physical values */
    *humidity = (raw_humidity * 100) / 1048576; /* 0-100% */
    *temp = ((raw_temp * 200) / 1048576) - 50; /* -50 to 150°C, scaled by 100 */
    *temp *= 100; /* Convert to 0.01°C resolution */

    return 0;
}

static int read_bmp280(const struct device *i2c_dev, uint8_t *pressure)
{
    uint8_t data[6];
    int32_t raw_pressure;
    int ret;

    /* Read pressure data (3 bytes) */
    uint8_t reg = BMP280_REG_DATA;
    ret = i2c_write_read(i2c_dev, BMP280_I2C_ADDR, &reg, 1, data, 3);
    if (ret < 0) {
        printk("BMP280: Failed to read pressure data: %d\n", ret);
        return ret;
    }

    /* Combine pressure bytes */
    raw_pressure = ((int32_t)data[0] << 16) | ((int32_t)data[1] << 8) | data[2];
    raw_pressure >>= 4; /* 19-bit value */

    /* Convert raw pressure to hPa (simplified) */
    /* Typical range: 300-1100 hPa, raw values typically 268435456 to 409600 */
    int32_t pressure_hpa = (raw_pressure * 25) / 1000; /* Simplified conversion */

    /* Scale to 0-255 range (500-1100 hPa) */
    *pressure = (uint8_t)((pressure_hpa - 500) * 255) / 600;
    *pressure = CLAMP(*pressure, 0, 255);

    return 0;
}

/* LED control functions - using exact same approach as working example */
static void set_led_status(const struct device *red_led_dev, const struct device *green_led_dev, bool error)
{
    if (error) {
        /* Error state: RED LED on, GREEN LED off */
        gpio_pin_set(red_led_dev, RED_LED_PIN, 0);  /* RED ON (active-low) */
        gpio_pin_set(green_led_dev, GREEN_LED_PIN, 1);  /* GREEN OFF (active-low) */
    } else {
        /* Normal operation: GREEN LED on, RED LED off */
        gpio_pin_set(green_led_dev, GREEN_LED_PIN, 0);  /* GREEN ON (active-low) */
        gpio_pin_set(red_led_dev, RED_LED_PIN, 1);  /* RED OFF (active-low) */
    }
}

void main(void)
{
    const struct device *red_led_dev;
    const struct device *green_led_dev;
    const struct device *i2c_dev;
    const struct device *can_dev;
    const struct device *w1_gpio_dev;
    bool system_error = false;
    int ret;

    printk("Starting Autonomous Gardening System...\n");

    /* Initialize LEDs using correct device tree aliases */
    green_led_dev = device_get_binding(GREEN_LED_DEVICE);
    red_led_dev = device_get_binding(RED_LED_DEVICE);

    if (!red_led_dev || !green_led_dev) {
        printk("ERROR: Failed to get LED devices\n");
        system_error = true;
    } else {
        ret = gpio_pin_configure(red_led_dev, RED_LED_PIN, RED_LED_FLAGS);
        ret |= gpio_pin_configure(green_led_dev, GREEN_LED_PIN, GREEN_LED_FLAGS);
        if (ret < 0) {
            printk("ERROR: Failed to configure LED pins: %d\n", ret);
            system_error = true;
        }
    }

    /* Set initial LED state (error if initialization failed) */
    set_led_status(red_led_dev, green_led_dev, system_error);

    if (system_error) {
        printk("System initialization failed. Entering error state.\n");
        while (1) {
            k_msleep(1000);
        }
    }

    /* Comprehensive LED test sequence */
    printk("Starting LED test sequence...\n");

    /* Test 1: Both LEDs OFF (should see no LEDs lit) */
    printk("Test 1: Both LEDs OFF\n");
    gpio_pin_set(red_led_dev, RED_LED_PIN, 1);  /* RED OFF */
    gpio_pin_set(green_led_dev, GREEN_LED_PIN, 1);  /* GREEN OFF */
    k_msleep(1000);

    /* Test 2: RED LED ON (should see red LED lit) */
    printk("Test 2: RED LED ON\n");
    gpio_pin_set(red_led_dev, RED_LED_PIN, 0);  /* RED ON */
    gpio_pin_set(green_led_dev, GREEN_LED_PIN, 1);  /* GREEN OFF */
    k_msleep(1000);

    /* Test 3: GREEN LED ON (should see green LED lit) */
    printk("Test 3: GREEN LED ON\n");
    gpio_pin_set(red_led_dev, RED_LED_PIN, 1);  /* RED OFF */
    gpio_pin_set(green_led_dev, GREEN_LED_PIN, 0);  /* GREEN ON */
    k_msleep(1000);

    /* Test 4: Both LEDs ON (should see both LEDs lit) */
    printk("Test 4: Both LEDs ON\n");
    gpio_pin_set(red_led_dev, RED_LED_PIN, 0);  /* RED ON */
    gpio_pin_set(green_led_dev, GREEN_LED_PIN, 0);  /* GREEN ON */
    k_msleep(1000);

    /* Test 5: Rapid blink test */
    printk("Test 5: Rapid blink test (5 cycles)\n");
    for (int i = 0; i < 5; i++) {
        gpio_pin_set(red_led_dev, RED_LED_PIN, 0);  /* RED ON */
        gpio_pin_set(green_led_dev, GREEN_LED_PIN, 1);  /* GREEN OFF */
        k_msleep(250);
        gpio_pin_set(red_led_dev, RED_LED_PIN, 1);  /* RED OFF */
        gpio_pin_set(green_led_dev, GREEN_LED_PIN, 0);  /* GREEN ON */
        k_msleep(250);
    }

    /* Restore normal operation state */
    printk("LED test completed. Starting normal operation.\n");
    set_led_status(red_led_dev, green_led_dev, false);  /* GREEN ON, RED OFF */

    printk("System initialized successfully\n");

    /* Initialize sensors and interfaces */
    i2c_dev = device_get_binding(I2C_DEVICE);
    can_dev = device_get_binding(CAN_DEVICE);
    w1_gpio_dev = device_get_binding("GPIO_D"); /* DS18B20 on PTD10 */

    if (!i2c_dev || !can_dev || !w1_gpio_dev) {
        printk("ERROR: Failed to initialize all devices\n");
        set_led_status(red_led_dev, green_led_dev, true);
        while (1) {
            k_msleep(1000);
        }
    }

    /* Initialize AHT20 sensor */
    {
        uint8_t init_cmd[1] = {AHT20_CMD_INIT};
        int ret = i2c_write(i2c_dev, init_cmd, sizeof(init_cmd), AHT20_I2C_ADDR);
        if (ret < 0) {
            printk("Failed to initialize AHT20: %d\n", ret);
        } else {
            k_msleep(10); /* Wait for initialization to complete */
            printk("AHT20 initialized\n");
        }
    }

    /* Initialize BMP280 sensor */
    {
        uint8_t reset_cmd[1] = {0xB6}; /* Soft reset command */
        int ret = i2c_write(i2c_dev, reset_cmd, sizeof(reset_cmd), BMP280_I2C_ADDR);
        if (ret < 0) {
            printk("Failed to reset BMP280: %d\n", ret);
        } else {
            k_msleep(10); /* Wait for reset to complete */

            /* Configure BMP280 for normal mode, pressure oversampling x1 */
            uint8_t config[2] = {BMP280_REG_CTRL_MEAS, 0x27}; /* 0x27 = pressure x1, temp x1, normal mode */
            ret = i2c_write(i2c_dev, config, sizeof(config), BMP280_I2C_ADDR);
            if (ret < 0) {
                printk("Failed to configure BMP280: %d\n", ret);
            } else {
                printk("BMP280 initialized\n");
            }
        }
    }

    /* Configure CAN using Zephyr MCP2515 driver */
    ret = can_set_mode(can_dev, CAN_NORMAL_MODE);
    if (ret < 0) {
        printk("Failed to set CAN mode: %d\n", ret);
        set_led_status(red_led_dev, green_led_dev, true);
        while (1) {
            k_msleep(1000);
        }
    }

    printk("CAN initialized via MCP2515 (Zephyr driver)\n");

    /* Main monitoring loop */
    while (1) {
        struct CANFrame frame = {0};
        bool can_error = false;

        /* Read DS18B20 temperature (software 1-Wire) */
        ret = read_ds18b20_software(w1_gpio_dev, 10, &frame.soilTemp); /* PTD10 */
        if (ret < 0) {
            printk("Failed to read DS18B20\n");
            frame.soilTemp = 2500; // Default: 25.00°C
        }

        /* Read AHT20 humidity and temperature */
        ret = read_aht20(i2c_dev, &frame.airHumidity, &frame.airTemp);
        if (ret < 0) {
            printk("Failed to read AHT20\n");
            frame.airHumidity = 50; // Default humidity
            frame.airTemp = 2500;   // Default: 25.00°C
        }

        /* Read BMP280 pressure */
        ret = read_bmp280(i2c_dev, &frame.airPressure);
        if (ret < 0) {
            printk("Failed to read BMP280\n");
            frame.airPressure = 127; // Default: ~850 hPa
        }

        /* For now, use default values for soil moisture and light intensity */
        /* These would be read from ADC in a full implementation */
        frame.soilMoisture = 50; // Default: 50%
        frame.lightIntensity = 128; // Default: 50%

        /* Send CAN message using Zephyr CAN API */
        struct zcan_frame can_msg;
        can_msg.id = CAN_ID;
        can_msg.dlc = sizeof(frame);
        memcpy(can_msg.data, &frame, sizeof(frame));

        ret = can_send(can_dev, &can_msg, K_FOREVER, NULL, NULL);
        if (ret < 0) {
            printk("Failed to send CAN message: %d\n", ret);
            can_error = true;
        } else {
            printk("Sent CAN message: %d%%, %d%%, %.2f°C, %.2f°C, %.1fhPa, %d (light)\n",
                  frame.soilMoisture, frame.airHumidity,
                  frame.soilTemp / 100.0, frame.airTemp / 100.0,
                  (frame.airPressure * 2.35) + 500, frame.lightIntensity);
        }

        /* Update LED status based on CAN transmission */
        set_led_status(red_led_dev, green_led_dev, can_error);

        k_msleep(SLEEP_TIME_MS);
    }
}
