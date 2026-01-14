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
#define CAN_SPEED 125000  // 125 kbps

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
    // Placeholder for AHT20 I2C communication
    // In a real implementation, you would use I2C APIs to read from AHT20
    *humidity = 50; // Placeholder
    *temp = 2500;   // Placeholder: 25.00°C
    return 0;
}

static int read_bmp280(const struct device *i2c_dev, uint8_t *pressure)
{
    // Placeholder for BMP280 I2C communication
    // In a real implementation, you would use I2C APIs to read from BMP280
    *pressure = 127; // Placeholder: ~850 hPa
    return 0;
}

static int read_ds18b20(const struct device *gpio_dev, int16_t *temp)
{
    // Placeholder for DS18B20 1-Wire communication
    // In a real implementation, you would use 1-Wire APIs to read from DS18B20
    *temp = 2500; // Placeholder: 25.00°C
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

    if (!soil_moisture_dev || !photoresistor_dev || !i2c_dev || !can_dev) {
        printk("Failed to initialize all devices\n");
        return;
    }

    /* Sensor calibration values (from Arduino code) */
    #define SOIL_MOISTURE_MIN 275  // Wet (glass of water)
    #define SOIL_MOISTURE_MAX 687  // Dry (air)
    #define PHOTO_LIGHT_MIN 4
    #define PHOTO_LIGHT_MAX 1017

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
        ret = read_ds18b20(led_dev, &frame.soilTemp); // Using LED device as placeholder for 1-Wire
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
        can_msg.id = 0x200;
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
