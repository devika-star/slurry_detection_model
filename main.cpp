#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEClient.h>
#include <BLEScan.h>
#include "FS.h"
#include "SD.h"
#include "SPI.h"

// ── WT901BLECL BLE UUIDs ──────────────────────────────────────
#define WT901_SERVICE_UUID      "0000ffe5-0000-1000-8000-00805f9a34fb"
#define WT901_NOTIFY_UUID       "0000ffe4-0000-1000-8000-00805f9a34fb"
#define WT901_WRITE_UUID        "0000ffe9-0000-1000-8000-00805f9a34fb"

// ── SD card pins (ESP32 default VSPI) ────────────────────────
#define SD_CS    5
#define SD_MOSI 23
#define SD_MISO 19
#define SD_SCK  18

// ── NEW CONFIGURATION PARAMETERS ──────────────────────────────
#define COLLECT_DURATION_MS  60000   // Changed to 60 seconds per session
#define TOTAL_SESSIONS       50    // Increased to 100 startups
#define COUNTDOWN_SEC        5       // Warning before collection starts

// ── globals ───────────────────────────────────────────────────
BLEClient* bleClient       = nullptr;
BLERemoteCharacteristic* pWriteChar  = nullptr;
bool                 bleConnected    = false;
bool                 collecting      = false;

int     currentSession  = 0;
File    dataFile;
String  currentFileName;
unsigned long sessionStart = 0;

// parsed accelerometer values
float ax, ay, az;

// ─────────────────────────────────────────────────────────────
// Parse WT901 BLE packet
// ─────────────────────────────────────────────────────────────
void parseWT901Packet(uint8_t* data, size_t len) {
    if (len < 20) return;

    // WT901 sends 20-byte packets; bytes 0-1 = header 0x55 0x61 or 0x55 0x51
    if (data[0] != 0x55) return;

    if (data[1] == 0x51) {  // acceleration packet
        ax = (int16_t)(data[3] << 8 | data[2]) / 32768.0f * 16.0f;
        ay = (int16_t)(data[5] << 8 | data[4]) / 32768.0f * 16.0f;
        az = (int16_t)(data[7] << 8 | data[6]) / 32768.0f * 16.0f;

        if (collecting && dataFile) {
            unsigned long ts_ms = millis() - sessionStart; // relative time tracking

            // Re-structured layout matching your Python dataset format:
            // startup_no, timestamp_ms, x_axis, y_axis, z_axis, label
            String line = String(currentSession) + "," +
                          String(ts_ms) + "," +
                          String(ax, 4) + "," +
                          String(ay, 4) + "," +
                          String(az, 4) + ",0\n";
            dataFile.print(line);
        }
    }
}

// ─────────────────────────────────────────────────────────────
// BLE notify callback
// ─────────────────────────────────────────────────────────────
void notifyCallback(BLERemoteCharacteristic* pChar,
                    uint8_t* pData, size_t length, bool isNotify) {
    parseWT901Packet(pData, length);
}

// ─────────────────────────────────────────────────────────────
// BLE connection callbacks
// ─────────────────────────────────────────────────────────────
class ClientCallbacks : public BLEClientCallbacks {
    void onConnect(BLEClient* c)    { bleConnected = true;  Serial.println("BLE Connected."); }
    void onDisconnect(BLEClient* c) { bleConnected = false; Serial.println("BLE Disconnected!"); }
};

// ─────────────────────────────────────────────────────────────
// Scan and connect to WT901
// ─────────────────────────────────────────────────────────────
bool connectToWT901() {
    Serial.println("Scanning for WT901BLECL...");
    BLEScan* pScan = BLEDevice::getScan();
    pScan->setActiveScan(true);
    BLEScanResults results = pScan->start(5, false);

    BLEAddress targetAddr("");
    bool found = false;

    for (int i = 0; i < results.getCount(); i++) {
        BLEAdvertisedDevice dev = results.getDevice(i);
        String name = dev.getName().c_str();
        Serial.println("  Found: " + name);
        if (name.indexOf("WT901") >= 0 || name.indexOf("WitMotion") >= 0) {
            targetAddr = dev.getAddress();
            found = true;
            break;
        }
    }
    pScan->clearResults();

    if (!found) {
        Serial.println("WT901 not found in scan.");
        return false;
    }

    bleClient = BLEDevice::createClient();
    bleClient->setClientCallbacks(new ClientCallbacks());
    bleClient->connect(targetAddr);

    BLERemoteService* svc = bleClient->getService(WT901_SERVICE_UUID);
    if (!svc) { Serial.println("Service not found."); return false; }

    BLERemoteCharacteristic* pNotifyChar = svc->getCharacteristic(WT901_NOTIFY_UUID);
    if (!pNotifyChar) { Serial.println("Notify char not found."); return false; }

    pWriteChar = svc->getCharacteristic(WT901_WRITE_UUID);

    if (pNotifyChar->canNotify())
        pNotifyChar->registerForNotify(notifyCallback);

    Serial.println("WT901 ready.");
    return true;
}

// ─────────────────────────────────────────────────────────────
// SD helpers
// ─────────────────────────────────────────────────────────────
bool initSD() {
    if (!SD.begin(SD_CS)) {
        Serial.println("SD init failed!");
        return false;
    }
    Serial.println("SD card ready.");
    return true;
}

void openSessionFile(int session) {
    currentFileName = "/session_" + String(session) + ".csv";
    dataFile = SD.open(currentFileName, FILE_WRITE);
    if (dataFile) {
        // Updated header structure to match Python model constraints
        dataFile.println("startup_no,timestamp_ms,x_axis,y_axis,z_axis,label");
        Serial.println("File opened: " + currentFileName);
    } else {
        Serial.println("Failed to open file!");
    }
}

void closeSessionFile() {
    if (dataFile) {
        dataFile.flush();
        dataFile.close();
        Serial.println("File saved: " + currentFileName);
    }
}

// ─────────────────────────────────────────────────────────────
// Countdown before each session
// ─────────────────────────────────────────────────────────────
void countdown(int session) {
    Serial.println("\n========================================");
    Serial.println("  STARTUP RUN " + String(session) + " of " + String(TOTAL_SESSIONS));
    Serial.println("  Switch ON the machine now!");
    for (int i = COUNTDOWN_SEC; i > 0; i--) {
        Serial.println("  Starting in " + String(i) + "...");
        delay(1000);
    }
    Serial.println("  >>> RECORDING STARTED <<<");
    Serial.println("========================================");
}

// ─────────────────────────────────────────────────────────────
// Setup
// ─────────────────────────────────────────────────────────────
void setup() {
    Serial.begin(115200);
    delay(1000);

    Serial.println("=== Accelerometer Data Collector ===");
    Serial.println("ESP32 + WT901BLECL + SD Card");

    if (!initSD()) while (true) delay(1000);

    BLEDevice::init("ESP32_WT901");
    while (!connectToWT901()) {
        Serial.println("Retrying BLE in 3s...");
        delay(3000);
    }

    Serial.println("\nAll ready! Starting collection loop...");
    Serial.println("Total sessions: " + String(TOTAL_SESSIONS) +
                   " x " + String(COLLECT_DURATION_MS / 1000) + " seconds each\n");
    delay(2000);
}

// ─────────────────────────────────────────────────────────────
// Main loop
// ─────────────────────────────────────────────────────────────
void loop() {
    if (currentSession >= TOTAL_SESSIONS) {
        if (collecting) {
            closeSessionFile();
            collecting = false;
        }
        Serial.println("\n✓ All " + String(TOTAL_SESSIONS) + " sessions complete!");
        Serial.println("  Remove SD card to retrieve data.");
        while (true) delay(5000);
    }

    // reconnect if BLE dropped
    if (!bleConnected) {
        Serial.println("BLE lost, reconnecting...");
        while (!connectToWT901()) delay(3000);
    }

    currentSession++;
    countdown(currentSession);

    openSessionFile(currentSession);
    sessionStart = millis();
    collecting   = true;

    // wait for 60 seconds
    while (millis() - sessionStart < COLLECT_DURATION_MS) {
        if (!bleConnected) {
            Serial.println("BLE dropped during session!");
            break;
        }
        delay(5); // Optimized small pause to allow incoming notify tasks to run cleanly
    }

    collecting = false;
    closeSessionFile();

    unsigned long elapsed = (millis() - sessionStart) / 1000;
    Serial.println("Session " + String(currentSession) +
                   " done. (" + String(elapsed) + "s recorded)");

    // prompt operator to restart machine for next session
    if (currentSession < TOTAL_SESSIONS) {
        Serial.println("\n>>> SWITCH OFF the machine.");
        Serial.println(">>> Next session starts in 10 seconds...");
        delay(10000);
    }
}