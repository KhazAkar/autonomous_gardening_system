# Autonomous Gardening System (AGS)

**Status:** Active Development (Minimal Setup Focus)
**Branch:** `feat/minimal_setup`
**License:** AGPLv3

---

## 🌱 Overview

A **scaled-back**, minimal implementation of an autonomous gardening system, designed to monitor and assist in the growth of plants (e.g., bell peppers, mint, heather). The project focuses on **core functionality** using CANBus daisy-chained sensors, with data aggregated on a **La Frite SBC** and visualized via a Go-based dashboard.

---

## 🎯 Current Goals
- **Sensor Network:** CANBus daisy-chaining of sensors (soil moisture, humidity, temperature) using **Arduino UNO/Sipeed Longan Nano** as hubs.
- **Data Aggregation:** Central data collection on **La Frite SBC** (UART-HTTP bridge).
- **Prototyping:** Desk-based testing with **FRDM-KL25Z development board** + **Raspberry Pi CAN shield** (SPI for CAN transceiver/controller).
- **Lighting:** Experimental use of **Kobi 1200lm LED bulb** and photoresistor (planned upgrade to digital light sensor).
- **Dashboard:** Go-based visualization (using `go-echarts`) for real-time monitoring.

---

## 🏗️ Architecture

### Hardware
| Component               | Role                                      |
|-------------------------|-------------------------------------------|
| Arduino UNO             | Sensor hub (CANBus node)                  |
| Sipeed Longan Nano      | Sensor hub (CANBus node)                  |
| La Frite SBC            | Central data aggregator (UART-HTTP bridge)|
| FRDM-KL25Z              | Desk prototyping (SPI + CAN shield)        |
| Raspberry Pi CAN Shield | CAN transceiver/controller                |
| Kobi LED Bulb           | Lighting control                          |
| Photoresistor           | Light sensing (to be upgraded)            |

### Software Stack
- **Embedded:** Arduino sketches for sensor nodes.
- **SBC:** Golang (MQTT/HTTP + UART) for data collection.
- **Dashboard:** Go + `go-echarts` for visualization.
- **Server:** Go-based backend with SQLite for data storage.

---

## 📂 Project Structure
```
autonomous_gardening_system/
├── dashboard/       # Go-based dashboard and visualization
├── device/          # SBC and embedded device code
├── docs/            # Documentation and notes
├── embedded/        # Arduino sketches and embedded logic
├── hw/              # Hardware schematics and designs
└── README.md
```

---

## 🚀 Next Steps
- [ ] Finalize CANBus sensor daisy-chaining logic.
- [ ] Implement UART-HTTP bridge on La Frite SBC.
- [ ] Upgrade light sensing to digital sensor.
- [ ] Deploy dashboard for real-time monitoring.
- [ ] Future: Integrate GDD-based ML for growth/ripe prediction.

---

## 📄 License
This project is open-source under the [AGPLv3 License](LICENSE).

---

## 🔗 Repository
- **Host:** [Codeberg](https://codeberg.org/KhazAkar/autonomous_gardening_system)
- **Branch:** [`feat/minimal_setup`](https://codeberg.org/KhazAkar/autonomous_gardening_system/src/branch/feat/minimal_setup)