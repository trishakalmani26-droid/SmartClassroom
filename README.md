# Arduino IDE / Arduino extension

Open **SmartClassroom.ino** from this folder. Keep the whole SmartClassroom folder together, including firebase_roots.h and config.example.h.

## Setup

1. In Arduino IDE Boards Manager, install **esp32 by Espressif Systems**, version **3.3.12**. Select **ESP32 Dev Module** (classic dual-core ESP32).
2. In Library Manager install **MD_Parola 3.7.7**, **MD_MAX72XX 3.5.1**, and **ArduinoJson 7.4.3**. WiFi, HTTPClient, WiFiClientSecure, Preferences and FreeRTOS come with the ESP32 board package.
3. Open https://classcast-smart-932134.web.app and sign in with username teacher and your classroom teacher password. Under Device setup, download classcast_config.h.
4. Put classcast_config.h in this same folder, next to SmartClassroom.ino. Enter your 2.4 GHz Wi-Fi SSID/password in that header. The website supplies the Firebase device identity and token. Keep this file private.
5. Select your USB port, click Verify, then Upload. Open Serial Monitor at **115200 baud**.
6. Publish an update on the website. Firebase sends it to the ESP32 on its next poll. The hardware scrolls it and acknowledges the applied revision.

For an Arduino extension, select the same sketch, board, core and library versions. No PlatformIO project is needed for this sketch.

## Wiring

MAX7219 VCC -> external regulated 5 V. GND -> supply GND and ESP32 GND. DIN -> GPIO 23, CLK -> GPIO 18, CS/LOAD -> GPIO 5, with each signal passing through a 74AHCT125 3.3 V to 5 V buffer. Connect the DIN/input side of the module. Power ESP32 from USB; do not power the matrix from the ESP32's 3.3 V pin. See the main project README for the buffer pinout.

## Files

- SmartClassroom.ino: the complete ESP32 firmware.
- firebase_roots.h: Google Trust Services roots for HTTPS certificate verification.
- config.example.h: reference configuration with placeholders.
- classcast_config.h: your privately downloaded, paired configuration (not supplied in the ZIP).

The firmware keeps scrolling its previous message during a network outage, caches text across power cycles, renews its Firebase token and reports delivery status. Without classcast_config.h it compiles but displays a configuration reminder instead of connecting. Physical wiring and output must be tested on your device.

## Wi-Fi troubleshooting

The startup log now scans for your configured SSID and reports its channel, signal strength and security mode. The password and Firebase tokens are never printed. Disconnect events include their reason code. A CONNECTED line means association and DHCP succeeded; a later Cloud/NTP message is a separate internet/time issue.

If mixed WPA2/WPA3 mode fails, test WPA2-Personal only on the phone while keeping 2.4 GHz enabled. The sketch reports whether its SDK includes WPA3 support. Close other serial monitors before uploading or allowing another tool to read COM6. Open the Serial Monitor at 115200 baud and press EN/reset to capture startup logs.
