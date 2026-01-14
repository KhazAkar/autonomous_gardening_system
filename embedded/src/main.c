#include <zephyr.h>
#include <device.h>
#include <devicetree.h>
#include <drivers/gpio.h>
#include <drivers/sensor.h>
#include <drivers/i2c.h>
#include <drivers/spi.h>
#include <drivers/can.h>
#include <sys/printk.h>
#include <drivers/adc.h>
#include <sys/util.h>  // For CLAMP macro
#include <string.h>   // For memcpy
#include <errno.h>    // For error codes
// Software 1-Wire implementation for DS18B20

/* Sensor configuration */
#define SLEEP_TIME_MS 900000  // 15 minutes in milliseconds

/* LED configuration */
#define LED0_NODE DT_ALIAS(led0)
#if DT_NODE_HAS_STATUS(LED0_NODE, okay)
#define LED0 DT_GPIO_LABEL(LED0_NODE, gpios)
#define LED_PIN DT_GPIO_PIN(LED0_NODE, gpios)
#define LED_FLAGS DT_GPIO_FLAGS(LED0_NODE, gpios)
#else
#error "Unsupported board: led0 devicetree alias is not defined"
#define LED0 ""
#define LED_PIN 0
#define LED_FLAGS 0
#endif

/* Sensor configuration */
#define SOIL_MOISTURE_DEVICE "ADC_0"
#define PHOTORESISTOR_DEVICE "ADC_1"
#define I2C_DEVICE "I2C_0"

/* CAN configuration */
#define CAN_DEVICE "CAN_0"
#define CAN_SPEED 500000
#define CAN_ID 0x200

/* Sensor calibration values (from Arduino code) */
#define SOIL_MOISTURE_MIN 275  // Wet (glass of water)
#define SOIL_MOISTURE_MAX 687  // Dry (air)
#define PHOTO_LIGHT_MIN 4
#define PHOTO_LIGHT_MAX 1017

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

/* DS18B20 1-Wire configuration - using hardcoded GPIO for now */
#define DS18B20_GPIO_LABEL "GPIO_0"
#define DS18B20_GPIO_PIN 10  /* Example pin, adjust based on your wiring */
#define DS18B20_GPIO_FLAGS 0

/* DS18B20 1-Wire commands */
#define DS18B20_CMD_CONVERT 0x44
#define DS18B20_CMD_READ 0xBE
#define DS18B20_CMD_SKIP_ROM 0xCC

/* DS18B20 timing constants (in microseconds) */
#define DS18B20_RESET_PULSE 480
#define DS18B20_PRESENCE_DETECT 70
#define DS18B20_WRITE_0_PULSE 60
#define DS18B20_WRITE_1_PULSE 6
#define DS18B20_READ_SLOT 15
#define DS18B20_CONVERSION_TIME 750

/* CAN message structure matching your Go decoder */
struct CANFrame {
    uint8_t soilMoisture;
    uint8_t airHumidity;
    int16_t soilTemp;      // ×100 for 0.01°C resolution
    int16_t airTemp;       // ×100 for 0.01°C resolution
    uint8_t airPressure;   // Scaled to 0-255 (500-1100 hPa)
    uint8_t lightIntensity; // MSB of 0-65535 lux
};

/* Sensor reading helper function */
static int read_scaled_adc_value(const struct device *dev, int minVal, int maxVal)
{
    uint16_t sum = 0;
    int ret;

    /* Average 10 readings */
    for (int i = 0; i < 10; i++) {
        uint16_t raw_value;
        struct adc_sequence sequence = {
            .options = NULL,
            .channels = BIT(0), /* Channel 0 */
            .buffer = &raw_value,
            .buffer_size = sizeof(raw_value),
            .calibrate = false,
        };

        ret = adc_read(dev, &sequence);
        if (ret < 0) {
            printk("ADC read error: %d\n", ret);
            return -1;
        }
        sum += raw_value;
        k_msleep(10);
    }

    uint16_t avg_value = sum / 10;

    /* Map the raw value to percentage (inverted for soil moisture) */
    int percent = 100 - ((avg_value - minVal) * 100) / (maxVal - minVal);
    return CLAMP(percent, 0, 100);
}

/* I2C sensor reading functions */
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

/* BMP280 calibration data */
struct bmp280_calib_data {
    uint16_t dig_T1;
    int16_t dig_T2;
    int16_t dig_T3;
    uint16_t dig_P1;
    int16_t dig_P2;
    int16_t dig_P3;
    int16_t dig_P4;
    int16_t dig_P5;
    int16_t dig_P6;
    int16_t dig_P7;
    int16_t dig_P8;
    int16_t dig_P9;
};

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


/* 1-Wire bus functions */
static int onewire_reset(const struct device *gpio_dev, uint32_t pin)
{
    int ret;

    /* Pull bus low for reset pulse */
    ret = gpio_pin_configure(gpio_dev, pin, GPIO_OUTPUT_ACTIVE | DS18B20_GPIO_FLAGS);
    if (ret < 0) {
        return ret;
    }

    ret = gpio_pin_set(gpio_dev, pin, 0); /* Drive bus low */
    if (ret < 0) {
        return ret;
    }

    k_usleep(DS18B20_RESET_PULSE); /* 480us reset pulse */

    /* Release bus and configure as input */
    ret = gpio_pin_configure(gpio_dev, pin, GPIO_INPUT | DS18B20_GPIO_FLAGS);
    if (ret < 0) {
        return ret;
    }

    k_usleep(DS18B20_PRESENCE_DETECT); /* Wait for presence pulse */

    /* Check for presence pulse (bus should be pulled low by sensor) */
    int presence;
    ret = gpio_pin_get(gpio_dev, pin);
    if (ret < 0) {
        return ret;
    }
    presence = ret;

    /* Wait for bus to return high */
    k_usleep(DS18B20_RESET_PULSE - DS18B20_PRESENCE_DETECT);

    return presence == 0 ? 0 : -EIO; /* 0 = presence detected, -EIO = no presence */
}

static int onewire_write_bit(const struct device *gpio_dev, uint32_t pin, int bit)
{
    int ret;

    /* Configure as output */
    ret = gpio_pin_configure(gpio_dev, pin, GPIO_OUTPUT_ACTIVE | DS18B20_GPIO_FLAGS);
    if (ret < 0) {
        return ret;
    }

    if (bit) {
        /* Write 1: pull low for 6us, then release */
        ret = gpio_pin_set(gpio_dev, pin, 0);
        if (ret < 0) return ret;
        k_usleep(DS18B20_WRITE_1_PULSE);
        ret = gpio_pin_set(gpio_dev, pin, 1);
        if (ret < 0) return ret;
        k_usleep(DS18B20_READ_SLOT - DS18B20_WRITE_1_PULSE);
    } else {
        /* Write 0: pull low for 60us, then release */
        ret = gpio_pin_set(gpio_dev, pin, 0);
        if (ret < 0) return ret;
        k_usleep(DS18B20_WRITE_0_PULSE);
        ret = gpio_pin_set(gpio_dev, pin, 1);
        if (ret < 0) return ret;
        k_usleep(DS18B20_READ_SLOT);
    }

    return 0;
}

static int onewire_read_bit(const struct device *gpio_dev, uint32_t pin)
{
    int ret;

    /* Configure as output and pull low */
    ret = gpio_pin_configure(gpio_dev, pin, GPIO_OUTPUT_ACTIVE | DS18B20_GPIO_FLAGS);
    if (ret < 0) {
        return ret;
    }

    ret = gpio_pin_set(gpio_dev, pin, 0);
    if (ret < 0) {
        return ret;
    }

    k_usleep(DS18B20_WRITE_1_PULSE); /* Pull low for 6us */

    /* Release bus and configure as input */
    ret = gpio_pin_configure(gpio_dev, pin, GPIO_INPUT | DS18B20_GPIO_FLAGS);
    if (ret < 0) {
        return ret;
    }

    k_usleep(DS18B20_READ_SLOT - DS18B20_WRITE_1_PULSE); /* Wait for sensor to drive bus */

    /* Read bit */
    ret = gpio_pin_get(gpio_dev, pin);
    if (ret < 0) {
        return ret;
    }

    /* Wait for remainder of read slot */
    k_usleep(DS18B20_READ_SLOT);

    return ret;
}

static int onewire_write_byte(const struct device *gpio_dev, uint32_t pin, uint8_t byte)
{
    for (int i = 0; i < 8; i++) {
        int bit = (byte >> i) & 0x01;
        int ret = onewire_write_bit(gpio_dev, pin, bit);
        if (ret < 0) {
            return ret;
        }
    }
    return 0;
}

static int onewire_read_byte(const struct device *gpio_dev, uint32_t pin)
{
    uint8_t byte = 0;
    for (int i = 0; i < 8; i++) {
        int bit = onewire_read_bit(gpio_dev, pin);
        if (bit < 0) {
            return bit;
        }
        byte |= (bit << i);
    }
    return byte;
}

static int read_ds18b20(const struct device *gpio_dev, int16_t *temp)
{
    uint8_t scratchpad[9];
    int ret;

    /* Reset bus */
    ret = onewire_reset(gpio_dev, DS18B20_GPIO_PIN);
    if (ret < 0) {
        printk("DS18B20: No presence detected\n");
        return ret;
    }

    /* Skip ROM command */
    ret = onewire_write_byte(gpio_dev, DS18B20_GPIO_PIN, DS18B20_CMD_SKIP_ROM);
    if (ret < 0) {
        printk("DS18B20: Failed to send SKIP ROM command\n");
        return ret;
    }

    /* Convert T command */
    ret = onewire_write_byte(gpio_dev, DS18B20_GPIO_PIN, DS18B20_CMD_CONVERT);
    if (ret < 0) {
        printk("DS18B20: Failed to send CONVERT T command\n");
        return ret;
    }

    /* Wait for conversion to complete (750ms for 12-bit resolution) */
    k_msleep(DS18B20_CONVERSION_TIME);

    /* Reset bus again */
    ret = onewire_reset(gpio_dev, DS18B20_GPIO_PIN);
    if (ret < 0) {
        printk("DS18B20: No presence detected after conversion\n");
        return ret;
    }

    /* Skip ROM command */
    ret = onewire_write_byte(gpio_dev, DS18B20_GPIO_PIN, DS18B20_CMD_SKIP_ROM);
    if (ret < 0) {
        printk("DS18B20: Failed to send SKIP ROM command\n");
        return ret;
    }

    /* Read scratchpad command */
    ret = onewire_write_byte(gpio_dev, DS18B20_GPIO_PIN, DS18B20_CMD_READ);
    if (ret < 0) {
        printk("DS18B20: Failed to send READ SCRATCHPAD command\n");
        return ret;
    }

    /* Read 9 bytes of scratchpad data */
    for (int i = 0; i < 9; i++) {
        int byte = onewire_read_byte(gpio_dev, DS18B20_GPIO_PIN);
        if (byte < 0) {
            printk("DS18B20: Failed to read scratchpad byte %d\n", i);
            return byte;
        }
        scratchpad[i] = (uint8_t)byte;
    }

    /* Verify CRC (simple check for this implementation) */
    /* In a production environment, you would implement proper CRC-8 validation */

    /* Extract temperature from scratchpad bytes 0 and 1 */
    int16_t raw_temp = ((int16_t)scratchpad[1] << 8) | scratchpad[0];
    
    /* Convert raw temperature to Celsius with 0.01°C resolution */
    /* DS18B20 resolution: 12-bit = 0.0625°C per LSB */
    /* Convert to 0.01°C: multiply by 16 (0.0625 * 16 = 1.0) then by 100 */
    *temp = (int16_t)((raw_temp * 16) * 100 / 100);

    printk("DS18B20: Raw temp: %d, Converted: %d.%02d°C\n", 
           raw_temp, *temp / 100, *temp % 100);

    return 0;
}

void main(void)
{
    const struct device *led_dev;
    const struct device *soil_moisture_dev;
    const struct device *photoresistor_dev;
    const struct device *i2c_dev;
    const struct device *can_dev;
    bool led_is_on = true;
    int ret;
    /* Initialize LED */
    led_dev = device_get_binding(LED0);
    if (led_dev == NULL) {
        printk("Failed to get LED device\n");
        return;
    }

    ret = gpio_pin_configure(led_dev, LED_PIN, GPIO_OUTPUT_ACTIVE | LED_FLAGS);
    if (ret < 0) {
        printk("Failed to configure LED pin: %d\n", ret);
        return;
    }

    /* Initialize LED to known state */
    ret = gpio_pin_set(led_dev, LED_PIN, 1);
    if (ret < 0) {
        printk("Failed to set initial LED state: %d\n", ret);
        return;
    }

    printk("System initialized successfully\n");
    printk("Starting sensor monitoring loop...\n");

    /* Initialize sensors and interfaces */
    soil_moisture_dev = device_get_binding(SOIL_MOISTURE_DEVICE);
    photoresistor_dev = device_get_binding(PHOTORESISTOR_DEVICE);
    i2c_dev = device_get_binding(I2C_DEVICE);
    can_dev = device_get_binding("CAN_0");
    const struct device *ds18b20_gpio_dev = device_get_binding(DS18B20_GPIO_LABEL);

    if (!soil_moisture_dev || !photoresistor_dev || !i2c_dev || !can_dev || !ds18b20_gpio_dev) {
        printk("Failed to initialize all devices\n");
        if (!ds18b20_gpio_dev) {
            printk("DS18B20 GPIO device not found\n");
        }
        return;
    }
    
    /* Configure DS18B20 GPIO pin as input with pull-up */
    ret = gpio_pin_configure(ds18b20_gpio_dev, DS18B20_GPIO_PIN, 
                            GPIO_INPUT | DS18B20_GPIO_FLAGS | GPIO_PULL_UP);
    if (ret < 0) {
        printk("Failed to configure DS18B20 GPIO pin: %d\n", ret);
        return;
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
        return;
    }

    printk("CAN initialized via MCP2515 (Zephyr driver)\n");

    while (1) {
        struct CANFrame frame = {0};

        /* Read soil moisture with averaging */
        frame.soilMoisture = read_scaled_adc_value(soil_moisture_dev, SOIL_MOISTURE_MIN, SOIL_MOISTURE_MAX);
        if (frame.soilMoisture < 0) {
            printk("Failed to read soil moisture\n");
            frame.soilMoisture = 0; // Default value on error
        }

        k_msleep(50); // Small delay between sensor readings

        /* Read DS18B20 temperature */
        ret = read_ds18b20(ds18b20_gpio_dev, &frame.soilTemp);
        if (ret < 0) {
            printk("Failed to read DS18B20\n");
            frame.soilTemp = 2500; // Default: 25.00°C
        }

        /* Read photoresistor with averaging */
        int photo_percent = read_scaled_adc_value(photoresistor_dev, PHOTO_LIGHT_MIN, PHOTO_LIGHT_MAX);
        if (photo_percent < 0) {
            printk("Failed to read photoresistor\n");
            photo_percent = 0; // Default value on error
        }
        frame.lightIntensity = (photo_percent * 255) / 100; // Scale to 8-bit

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

        /* Send CAN message using Zephyr CAN API */
        struct zcan_frame can_msg;
        can_msg.id = CAN_ID;
        can_msg.dlc = sizeof(frame);
        memcpy(can_msg.data, &frame, sizeof(frame));

        ret = can_send(can_dev, &can_msg, K_FOREVER, NULL, NULL);
        if (ret < 0) {
            printk("Failed to send CAN message: %d\n", ret);
        } else {
            printk("Sent CAN message: %d%%, %d%%, %.2f°C, %.2f°C, %.1fhPa, %d (light)\n",
                  frame.soilMoisture, frame.airHumidity,
                  frame.soilTemp / 100.0, frame.airTemp / 100.0,
                  (frame.airPressure * 2.35) + 500, frame.lightIntensity);
        }

        /* Toggle LED */
        gpio_pin_set(led_dev, LED_PIN, (int)led_is_on);
        led_is_on = !led_is_on;

        k_msleep(SLEEP_TIME_MS);
    }
}
