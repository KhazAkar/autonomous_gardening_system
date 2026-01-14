# MCP2515 CAN Controller Setup Guide for FRDM-KL25Z

This guide explains how to set up the MCP2515 CAN controller with the FRDM-KL25Z board using Zephyr RTOS.

## Hardware Connections

### MCP2515 to FRDM-KL25Z Wiring

| MCP2515 Pin | FRDM-KL25Z Pin | Function          |
|-------------|----------------|-------------------|
| VDD         | 3.3V           | Power Supply      |
| VSS         | GND            | Ground            |
| SCK         | PTD2 (SPI0_SCK)| SPI Clock         |
| SI          | PTD3 (SPI0_MOSI)| SPI MOSI          |
| SO          | PTD4 (SPI0_MISO)| SPI MISO          |
| CS          | PTD0 (Pin 10)  | Chip Select       |
| INT         | PTD1 (Pin 11)  | Interrupt Output  |
| CANH        | -              | CAN High          |
| CANL        | -              | CAN Low           |

### CAN Bus Requirements

1. **Termination**: Add 120Ω resistors between CANH and CANL at both ends of the bus
2. **Power**: Ensure clean 3.3V power supply to MCP2515
3. **Oscillator**: MCP2515 requires 16MHz crystal oscillator

## Software Configuration

### Device Tree Configuration

The device tree overlay (`mcp2515.overlay`) configures:

- **SPI Interface**: 10 MHz clock, CS on PTD0 (pin 10)
- **Interrupt**: PTD1 (pin 11) for CAN message notifications
- **CAN Timing**: 125 kbps bitrate with proper timing registers
- **Power Supply**: 3.3V regulator reference

### PlatformIO Configuration

The `platformio.ini` includes:

```ini
build_flags =
    -DZEPHYR_EXTRA_DTC_OVERLAY_FILE="${PROJECT_DIR}/zephyr/mcp2515.overlay"
    -DCONFIG_CAN=y
    -DCONFIG_MCP2515=y
```

## Troubleshooting

### Common Issues

1. **CAN Initialization Failure**:
   - Check SPI connections (SCK, MOSI, MISO, CS)
   - Verify MCP2515 power supply (3.3V)
   - Ensure proper oscillator is connected

2. **No CAN Messages Received**:
   - Check CAN bus termination (120Ω resistors)
   - Verify CANH/CANL connections
   - Check bitrate matches other nodes

3. **Interrupt Not Working**:
   - Verify INT pin connection (PTD1)
   - Check interrupt configuration in device tree

### Debugging Tips

1. **Enable Debug Output**:
   ```c
   printk("CAN initialization: %d\n", ret);
   ```

2. **Check Device Binding**:
   ```c
   can_dev = device_get_binding("CAN_0");
   if (!can_dev) {
       printk("CAN device not found!\n");
   }
   ```

3. **Verify SPI Communication**:
   - Use logic analyzer to check SPI signals
   - Verify CS line is being toggled properly

## CAN Message Format

The system sends CAN messages with:

- **CAN ID**: 0x200 (standard 11-bit identifier)
- **Data Length**: 8 bytes
- **Data Format**:
  ```c
  struct CANFrame {
      uint8_t soilMoisture;    // 0-100%
      uint8_t airHumidity;     // 0-100%
      int16_t soilTemp;        // ×100 for 0.01°C resolution
      int16_t airTemp;         // ×100 for 0.01°C resolution
      uint8_t airPressure;     // Scaled to 0-255 (500-1100 hPa)
      uint8_t lightIntensity;  // MSB of 0-65535 lux
  };
  ```

## References

- [MCP2515 Datasheet](https://ww1.microchip.com/downloads/en/DeviceDoc/MCP2515-Stand-Alone-CAN-Controller-with-SPI-20001801J.pdf)
- [Zephyr CAN API](https://docs.zephyrproject.org/latest/services/can.html)
- [Zephyr MCP2515 Driver](https://docs.zephyrproject.org/latest/hardware/peripherals/can.html#mcp2515)

## Next Steps

1. **Hardware Setup**: Connect MCP2515 according to the wiring table
2. **Software Build**: Build and flash the firmware
3. **Testing**: Use CAN bus analyzer to verify messages
4. **Integration**: Connect to your CAN network and test communication