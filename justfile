set dotenv-load

# Cheap Yellow Display (ESP32-2432S028R): standard ESP32, CH340 serial
FQBN := "esp32:esp32:esp32"
PORT := "/dev/cu.usbserial-*"

default: build upload

libs:
    arduino-cli lib install "LovyanGFX"

build:
    arduino-cli compile --fqbn "{{FQBN}}" lgfx_demo.ino

upload: build
    arduino-cli upload --fqbn "{{FQBN}}" --port {{PORT}} --upload-property upload.speed=460800 lgfx_demo.ino

monitor:
    arduino-cli monitor --port {{PORT}} --config baudrate=115200

info:
    arduino-cli board details --fqbn "{{FQBN}}"
