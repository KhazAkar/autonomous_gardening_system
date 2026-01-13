package main

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"errors"
	"flag"
	"log"
	"net/http"
	"time"

	"github.com/notnil/canbus"
)

const (
	SCALING_FACTOR_LIGHT    = 120000 / 65535 // Scale 0-65535 to 0-120000 lux
	SCALING_FACTOR_PRESSURE = 600 / 255      // Scale 0-255 to 500-1100 hPa
)

var client = &http.Client{
	Timeout: 10 * time.Second,
}

type SensorData struct {
	Timestamp       string  `json:"timestamp"`
	SoilMoisture    int     `json:"soil_moisture"`
	LightIntensity  float32 `json:"light_intensity"`
	SoilTemperature float32 `json:"soil_temp"`
	AirTemperature  float32 `json:"air_temp"`
	AirHumidity     int     `json:"air_humidity"`
	AirPressure     float32 `json:"air_pressure"`
}

type CANFrameData struct {
	SoilMoisture    uint8
	AirHumidity     uint8
	LightIntensity  float32
	SoilTemperature float32
	AirTemperature  float32
	AirPressure     float32
}

func main() {
	serverFlag := flag.String("s", "http://wyse5070.local:9999/ingest", "Server URL")
	portFlag := flag.String("p", "can0", "CAN Port")
	baudRateFlag := flag.Int("b", 500000, "CAN Baud Rate")
	flag.Parse()

	// Configure CAN interface
	if err := configureCAN(*portFlag, *baudRateFlag); err != nil {
		log.Fatal("CAN configuration failed:", err)
	}

	bus, err := canbus.DialSocketCAN(*portFlag)
	if err != nil {
		log.Fatal("Error connecting to CAN bus:", err)
	}
	defer bus.Close()

	// Start CAN message processing
	processCANMessages(bus, *serverFlag)
}

func configureCAN(port string, baudRate int) error {
	if err := canbus.SetInterfaceDown(port); err != nil {
		return err
	}

	br := uint32(baudRate)
	rst := uint32(1000)
	txq := 1024

	if err := canbus.ConfigureLinuxCANInterface(port, canbus.LinuxCANInterfaceOptions{
		Bitrate:    &br,
		RestartMs:  &rst,
		TxQueueLen: &txq,
	}); err != nil {
		return err
	}

	return canbus.SetInterfaceUp(port)
}

func processCANMessages(bus canbus.Bus, serverURL string) {
	expectedCANID := uint32(0x200)
	for {
		frame, err := bus.Receive()
		if err != nil {
			log.Println("CAN receive error:", err)
			continue
		}
		if frame.ID != expectedCANID {
			continue
		}
		frameData, err := decodeCANFrame(frame.Data)
		if err != nil {
			log.Println("Decode error:", err)
			continue
		}
		log.Printf("Received CAN frame from ID %d: %v\n", frame.ID, frameData)
		sendCANDataToServer(serverURL, frameData)
	}
}

func decodeCANFrame(data [8]byte) (CANFrameData, error) {
	// Verify frame length
	if len(data) != 8 {
		return CANFrameData{}, errors.New("invalid CAN frame length")
	}

	// Decode values according to your specification
	soilMoisture := data[0]
	airHumidity := data[1]

	// Temperatures (16-bit, little-endian, 0.01°C resolution)
	soilTemp := float32(int16(binary.LittleEndian.Uint16(data[2:4]))) * 0.01
	airTemp := float32(int16(binary.LittleEndian.Uint16(data[4:6]))) * 0.01

	// Air pressure (8-bit, scaled to 500-1100 hPa)
	airPressure := float32(data[6])*SCALING_FACTOR_PRESSURE + 500

	// Light intensity (8-bit MSB, scaled to 0-120000 lux)
	lightIntensity := float32(data[7]) * SCALING_FACTOR_LIGHT * 256

	return CANFrameData{
		SoilMoisture:    soilMoisture,
		AirHumidity:     airHumidity,
		LightIntensity:  lightIntensity,
		SoilTemperature: soilTemp,
		AirTemperature:  airTemp,
		AirPressure:     airPressure,
	}, nil
}

func sendCANDataToServer(addressStr string, data CANFrameData) {
	ts := time.Now().Format(time.RFC3339)

	payload := SensorData{
		Timestamp:       ts,
		SoilMoisture:    int(data.SoilMoisture),
		AirHumidity:     int(data.AirHumidity),
		LightIntensity:  data.LightIntensity,
		SoilTemperature: data.SoilTemperature,
		AirTemperature:  data.AirTemperature,
		AirPressure:     data.AirPressure,
	}

	jsonValue, err := json.Marshal(payload)
	if err != nil {
		log.Println("JSON marshal error:", err)
		return
	}

	resp, err := client.Post(addressStr, "application/json", bytes.NewBuffer(jsonValue))
	if err != nil {
		log.Println("HTTP post error:", err)
		return
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusOK {
		log.Println("Server error:", resp.Status)
	}
}
