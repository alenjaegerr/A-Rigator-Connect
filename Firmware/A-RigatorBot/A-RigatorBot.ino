#include <Wire.h>
#include <ArduinoJson.h>
#include <time.h>
#include <sys/time.h>
#include <Preferences.h>
#include <math.h>
#include <esp_heap_caps.h>

// Firmware version reported through BLE telemetry and MQTT.
#define ARIGATOR_FIRMWARE_VERSION "0.1.1"
#define ARIGATOR_BUILD_ID "arigator-unified-2026.12.03-audio-root-library-v3"

#include <HardwareSerial.h>
#include <DFRobotDFPlayerMini.h>
#include <WiFi.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLESecurity.h>
#include "RobotWifiConfig.h"
#include "RobotMqttConfig.h"
#include "RobotMqttManager.h"
#include "RobotConnectionMode.h"

// ============================================================================
// 1. WI-FI STATION + MQTT
// ============================================================================
RobotMqttConfig mqttConfig;
RobotMqttManager mqttManager;
bool mqttConfigured = false;
// BLE manual actions persist until stop or BLE disconnect. Remote manual control
// uses a short session lease because the ESP32's broker connection can outlive the phone.
// Tolerate brief Wi-Fi/MQTT interruptions while keeping a bounded no-heartbeat failsafe.
static const unsigned long REMOTE_MANUAL_CONTROL_TIMEOUT_MS = 5000;
volatile bool bleClientDisconnectedPending = false;
volatile bool bleClientConnected = false;
volatile bool bleConnectedAudioPending=false;
volatile bool bleDisconnectedAudioPending=false;
bool manualControlViaMqtt = false;
static const unsigned long BOOT_POWER_SETTLE_MS = 1500;
RobotWifiCredentialStore wifiCredentialStore;
RobotWifiCredentials savedWifiCredentials;
bool savedWifiCredentialsAvailable = false;
bool stationWasConnected = false;
bool mqttWasConnected = false;
bool ntpSyncConfirmed = false;
unsigned long lastNtpDiagnosticAt = 0;
static const unsigned long NTP_DIAGNOSTIC_INTERVAL_MS = 5000;
static const time_t NTP_VALID_EPOCH = 1700000000;
RobotConnectionModeStore connectionModeStore;
RobotOperatingMode operatingMode = ROBOT_MODE_LOCAL;
RobotConnectionState connectionState = CONN_LOCAL_ACTIVE;
bool pendingModeTransition = false;
RobotOperatingMode requestedOperatingMode = ROBOT_MODE_LOCAL;
unsigned long modeTransitionAt = 0;
bool bleStackActive = false;
Preferences robotHardwarePreferences;
Preferences memoryRecoveryPreferences;
bool memoryRecoveryStorageReady = false;
bool memoryRecoveryRebootUsed = false;
bool performFactoryReset();
static const unsigned long MODE_TRANSITION_ACK_GRACE_MS = 900;
static const unsigned long FACTORY_RESET_CONFIRM_TIMEOUT_MS = 15000;
bool factoryResetConfirmationPending = false;
unsigned long factoryResetConfirmationAt = 0;

const char* operatingModeName() { return operatingMode == ROBOT_MODE_REMOTE ? "REMOTE" : "LOCAL"; }
const char* connectionStateName() {
  switch (connectionState) {
    case CONN_MODE_SWITCHING: return "MODE_SWITCHING";
    case CONN_WIFI_CONNECTING: return "WIFI_CONNECTING";
    case CONN_TIME_SYNC: return "TIME_SYNC";
    case CONN_MQTT_CONNECTING: return "MQTT_CONNECTING";
    case CONN_REMOTE_ACTIVE: return "REMOTE_ACTIVE";
    case CONN_REMOTE_RECOVERY: return "REMOTE_RECOVERY";
    default: return "LOCAL_ACTIVE";
  }
}
void requestOperatingMode(RobotOperatingMode mode) {
  if (mode == operatingMode && !pendingModeTransition) return;
  requestedOperatingMode = mode;
  pendingModeTransition = true;
  modeTransitionAt = millis();
  connectionState = CONN_MODE_SWITCHING;
}

// BLE credential writes require an encrypted, bonded link. Just Works does
// not provide MITM protection; production pairing needs physical presence or
// a device-identity mechanism.
static const char* BLE_DEVICE_NAME = "A-Rigator";
static const char* BLE_PROVISIONING_SERVICE_UUID = "7a1c0001-8f2d-4b6a-9c31-4a5249474154";
static const char* BLE_DISCOVERY_CHARACTERISTIC_UUID = "7a1c0002-8f2d-4b6a-9c31-4a5249474154";
static const char* BLE_WIFI_SCAN_CHARACTERISTIC_UUID = "7a1c0003-8f2d-4b6a-9c31-4a5249474154";
static const char* BLE_WIFI_CREDENTIAL_CHARACTERISTIC_UUID = "7a1c0004-8f2d-4b6a-9c31-4a5249474154";
static const char* BLE_WIFI_STATUS_CHARACTERISTIC_UUID = "7a1c0005-8f2d-4b6a-9c31-4a5249474154";
static const char* BLE_WIFI_CONFIG_CHARACTERISTIC_UUID = "7a1c0006-8f2d-4b6a-9c31-4a5249474154";
static const char* BLE_HARDWARE_ID_CHARACTERISTIC_UUID = "7a1c0008-8f2d-4b6a-9c31-4a5249474154";
static const char* BLE_CONTROL_SERVICE_UUID = "7a1c0009-8f2d-4b6a-9c31-4a5249474154";
static const char* BLE_CONTROL_COMMAND_UUID = "7a1c000a-8f2d-4b6a-9c31-4a5249474154";
static const char* BLE_CONTROL_ACK_UUID = "7a1c000b-8f2d-4b6a-9c31-4a5249474154";
static const char* BLE_CONTROL_TELEMETRY_UUID = "7a1c000c-8f2d-4b6a-9c31-4a5249474154";
BLEServer* bleServer = nullptr;
BLEService* bleControlService = nullptr;
BLECharacteristic* bleControlCommandCharacteristic = nullptr;
BLECharacteristic* bleControlAckCharacteristic = nullptr;
BLECharacteristic* bleControlTelemetryCharacteristic = nullptr;
String pendingBleControlCommand;
volatile bool bleControlCommandPending = false;
bool bleCommandExecution = false;
bool bleCommandRejected = false;
unsigned long lastBleTelemetryAt = 0;
BLEService* bleProvisioningService = nullptr;
BLECharacteristic* bleDiscoveryCharacteristic = nullptr;
BLECharacteristic* bleWifiScanCharacteristic = nullptr;
BLECharacteristic* bleWifiCredentialCharacteristic = nullptr;
BLECharacteristic* bleWifiStatusCharacteristic = nullptr;
BLECharacteristic* bleWifiConfigCharacteristic = nullptr;
BLECharacteristic* bleHardwareIdCharacteristic = nullptr;
String bleCredentialHexBuffer;
int bleCredentialExpectedHexLength = -1;
volatile bool bleWifiConnectRequested = false;
String pendingWifiSsid;
String pendingWifiPassword;
unsigned long wifiProvisioningStartedAt = 0;
bool wifiProvisioningInProgress = false;
static const unsigned long WIFI_PROVISIONING_TIMEOUT_MS = 25000;
volatile bool bleWifiScanRequested = false;
bool bleWifiScanRunning = false;
String bleWifiScanJson = "{\"networks\":[]}";
void handleForward();
void handleReverse();
void handleSteerLeft();
void handleSteerRight();
void handleSteerCenter();
void handleNozzleSweep();
void handleLeftNozzleSweep();
void handleBackNozzleSweep();
void handleRightNozzleSweep();
void handleFullNozzleSweep();
void handleNozzleSweepStop();
void configureManualNozzleSweep(int minimumAngle, int maximumAngle);
;

String bleControlAssembly;
int bleControlExpectedLength = -1;

class RobotBleServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer* server) override {
    bleClientConnected = true;
    bleConnectedAudioPending = true;
    Serial.println(">> BLE client connected.");
  }

  void onDisconnect(BLEServer* server) override {
    bleClientConnected = false;
    bleDisconnectedAudioPending = true;
    // ESP32 BLE stops advertising while a central is connected. Restart so
    // the app can reconnect after leaving range or closing the session.
    bleClientDisconnectedPending = true;
    BLEDevice::startAdvertising();
    Serial.println(">> BLE client disconnected; advertising restarted.");
  }
};

class BleControlCommandCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* characteristic) override {
    const String incoming = characteristic->getValue();
    if (incoming.startsWith("BEGIN:")) {
      const int expected = incoming.substring(6).toInt();
      if (expected < 16 || expected > 240) {
        bleControlExpectedLength = -1;
        bleControlAssembly = "";
        return;
      }
      bleControlExpectedLength = expected;
      bleControlAssembly = "";
      bleControlAssembly.reserve(expected);
      return;
    }

    if (incoming.startsWith("D") && incoming.length() >= 6 && incoming[4] == ':') {
      if (bleControlExpectedLength < 0) return;
      const int offset = incoming.substring(1, 4).toInt();
      const String chunk = incoming.substring(5);
      if (offset != (int)bleControlAssembly.length() ||
          bleControlAssembly.length() + chunk.length() > bleControlExpectedLength) {
        bleControlExpectedLength = -1;
        bleControlAssembly = "";
        return;
      }
      bleControlAssembly += chunk;
      return;
    }

    if (incoming != "COMMIT" || bleControlExpectedLength < 0 ||
        bleControlAssembly.length() != bleControlExpectedLength) {
      bleControlExpectedLength = -1;
      bleControlAssembly = "";
      return;
    }

    // Keep heap-backed String operations outside FreeRTOS critical sections.
    if (!bleControlCommandPending) {
      pendingBleControlCommand = bleControlAssembly;
      bleControlCommandPending = true;
    }
    bleControlExpectedLength = -1;
    bleControlAssembly = "";
  }
};

String escapeJsonString(const String& value) {
  String escaped;
  escaped.reserve(value.length() + 8);
  for (size_t i = 0; i < value.length(); ++i) {
    const char ch = value[i];
    if (ch == '\\' || ch == '"') {
      escaped += '\\';
      escaped += ch;
    } else if ((uint8_t)ch >= 0x20) {
      escaped += ch;
    }
  }
  return escaped;
}

void serviceBleWifiProvisioning() {
  if (bleWifiConnectRequested && !wifiProvisioningInProgress) {
    bleWifiConnectRequested = false;
    wifiProvisioningInProgress = true;
    wifiProvisioningStartedAt = millis();
    bleWifiStatusCharacteristic->setValue("CONNECTING");
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.disconnect(false, false);
    WiFi.begin(pendingWifiSsid.c_str(), pendingWifiPassword.c_str());
  }

  if (!wifiProvisioningInProgress) return;

  if (WiFi.status() == WL_CONNECTED) {
    const bool saved = wifiCredentialStore.save(pendingWifiSsid, pendingWifiPassword);
    if (saved) {
      savedWifiCredentials.ssid = pendingWifiSsid;
      savedWifiCredentials.password = pendingWifiPassword;
      savedWifiCredentialsAvailable = true;
      if (operatingMode == ROBOT_MODE_LOCAL) requestOperatingMode(ROBOT_MODE_REMOTE);
      if (bleWifiConfigCharacteristic) {
        const String config = String("SAVED:") + savedWifiCredentials.ssid;
        bleWifiConfigCharacteristic->setValue(config.c_str());
      }
      const String result = String("OK:") + WiFi.localIP().toString();
      bleWifiStatusCharacteristic->setValue(result.c_str());
      Serial.printf(">> Wi-Fi provisioned. STA IP: %s \n",
                    WiFi.localIP().toString().c_str());
    } else {
      bleWifiStatusCharacteristic->setValue("ERROR:SAVE");
      Serial.println(">> Wi-Fi connected, but credential storage verification failed.");
    }
    wifiProvisioningInProgress = false;
    pendingWifiSsid = "";
    pendingWifiPassword = "";
    return;
  }

  if (millis() - wifiProvisioningStartedAt >= WIFI_PROVISIONING_TIMEOUT_MS) {
    WiFi.disconnect(false, false);
    bleWifiStatusCharacteristic->setValue("ERROR:CONNECT");
    wifiProvisioningInProgress = false;
    pendingWifiSsid = "";
    pendingWifiPassword = "";
    Serial.println(">> Wi-Fi provisioning timed out. BLE remains available for retry.");
    if (operatingMode == ROBOT_MODE_REMOTE && savedWifiCredentialsAvailable) {
      WiFi.begin(savedWifiCredentials.ssid.c_str(), savedWifiCredentials.password.c_str());
    } else {
      WiFi.mode(WIFI_OFF);
    }
  }
}

void serviceBleWifiScan() {
  // Guard partial BLE initialization before touching the GATT characteristic.
  if (bleWifiScanCharacteristic == nullptr) {
    bleWifiScanRequested = false;
    bleWifiScanRunning = false;
    return;
  }

  if (bleWifiScanRequested && !bleWifiScanRunning) {
    bleWifiScanRequested = false;

    if (wifiProvisioningInProgress) {
      bleWifiScanCharacteristic->setValue("ERROR:BUSY");
      return;
    }

    // Local Mode normally powers Wi-Fi down; briefly enable station mode for scanning.
    if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);

    // Asynchronous scans normally return WIFI_SCAN_RUNNING; only the explicit
    // failure code means the request could not be started.
    const int result = WiFi.scanNetworks(true, true);
    if (result == WIFI_SCAN_FAILED) {
      bleWifiScanCharacteristic->setValue("ERROR:START");
      if (operatingMode == ROBOT_MODE_LOCAL)
        WiFi.mode(WIFI_OFF);
      return;
    }

    bleWifiScanRunning = true;
    bleWifiScanCharacteristic->setValue("SCANNING");
  }

  if (!bleWifiScanRunning) return;

  const int count = WiFi.scanComplete();
  if (count == WIFI_SCAN_RUNNING) return;

  if (count == WIFI_SCAN_FAILED) {
    bleWifiScanCharacteristic->setValue("ERROR:SCAN");
  } else {
    String json = "{\"networks\":[";
    int addedNetworks = 0;
    for (int i = 0; i < count && addedNetworks < 12; ++i) {
      String entry = "{\"ssid\":\"";
      entry += escapeJsonString(WiFi.SSID(i));
      entry += "\",\"rssi\":";
      entry += String(WiFi.RSSI(i));
      entry += ",\"secured\":";
      entry += (WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "false" : "true");
      entry += "}";

      const String candidate = json + (addedNetworks > 0 ? "," : "") + entry + "]}";
      if (candidate.length() > 480) break;

      if (addedNetworks > 0) json += ",";
      json += entry;
      ++addedNetworks;
    }
    json += "]}";
    bleWifiScanJson = json;
    bleWifiScanCharacteristic->setValue((String("DONE:") + String(bleWifiScanJson.length())).c_str());
  }

  WiFi.scanDelete();
  bleWifiScanRunning = false;
  // Local Mode may briefly enable the station radio for a network scan, but
  // it must return to Wi-Fi OFF immediately afterward.
  if (operatingMode == ROBOT_MODE_LOCAL)
    WiFi.mode(WIFI_OFF);
}

bool forgetSavedWifiNetwork();

class WifiCredentialCommandCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* characteristic) override {
    const String command = characteristic->getValue();
    if (command == "FORGET") {
      if (wifiProvisioningInProgress || bleWifiConnectRequested) {
        bleWifiStatusCharacteristic->setValue("ERROR:BUSY");
        return;
      }
      const bool forgotten = forgetSavedWifiNetwork();
      bleWifiStatusCharacteristic->setValue(forgotten ? "FORGOTTEN" : "ERROR:FORGET");
      return;
    }

    if (command.startsWith("BEGIN:")) {
      const int expected = command.substring(6).toInt();
      if (expected < 4 || expected > 194 || (expected % 2) != 0) {
        bleCredentialExpectedHexLength = -1;
        bleCredentialHexBuffer = "";
        bleWifiStatusCharacteristic->setValue("ERROR:SIZE");
        return;
      }
      bleCredentialExpectedHexLength = expected;
      bleCredentialHexBuffer = "";
      bleCredentialHexBuffer.reserve(expected);
      bleWifiStatusCharacteristic->setValue("RECEIVING");
      return;
    }

    if (command.startsWith("D") && command.length() >= 6 && command[4] == ':') {
      if (bleCredentialExpectedHexLength < 0) {
        bleWifiStatusCharacteristic->setValue("ERROR:NO_BEGIN");
        return;
      }
      const int offset = command.substring(1, 4).toInt();
      const String chunk = command.substring(5);
      if (offset != (int)bleCredentialHexBuffer.length() ||
          bleCredentialHexBuffer.length() + chunk.length() > bleCredentialExpectedHexLength) {
        bleCredentialExpectedHexLength = -1;
        bleCredentialHexBuffer = "";
        bleWifiStatusCharacteristic->setValue("ERROR:ORDER");
        return;
      }
      for (size_t i = 0; i < chunk.length(); ++i) {
        if (!isHexadecimalDigit(chunk[i])) {
          bleCredentialExpectedHexLength = -1;
          bleCredentialHexBuffer = "";
          bleWifiStatusCharacteristic->setValue("ERROR:FORMAT");
          return;
        }
      }
      bleCredentialHexBuffer += chunk;
      return;
    }

    if (command == "COMMIT") {
      if (bleCredentialExpectedHexLength < 0 ||
          bleCredentialHexBuffer.length() != bleCredentialExpectedHexLength) {
        bleWifiStatusCharacteristic->setValue("ERROR:INCOMPLETE");
        bleCredentialExpectedHexLength = -1;
        bleCredentialHexBuffer = "";
        return;
      }

      uint8_t payload[97];
      const size_t byteCount = bleCredentialHexBuffer.length() / 2;
      for (size_t i = 0; i < byteCount; ++i) {
        payload[i] = (uint8_t)strtol(bleCredentialHexBuffer.substring(i * 2, i * 2 + 2).c_str(), nullptr, 16);
      }
      bleCredentialExpectedHexLength = -1;
      bleCredentialHexBuffer = "";

      if (byteCount < 2) {
        bleWifiStatusCharacteristic->setValue("ERROR:FORMAT");
        return;
      }
      const uint8_t ssidLength = payload[0];
      const uint8_t passwordLength = payload[1];
      if (ssidLength == 0 || ssidLength > 32 || passwordLength > 63 ||
          byteCount != (size_t)(2 + ssidLength + passwordLength) ||
          (passwordLength != 0 && passwordLength < 8)) {
        bleWifiStatusCharacteristic->setValue("ERROR:VALIDATION");
        return;
      }

      for (size_t i = 2; i < byteCount; ++i) {
        if (payload[i] == 0) {
          bleWifiStatusCharacteristic->setValue("ERROR:VALIDATION");
          return;
        }
      }

      pendingWifiSsid = "";
      pendingWifiPassword = "";
      for (uint8_t i = 0; i < ssidLength; ++i) pendingWifiSsid += (char)payload[2 + i];
      for (uint8_t i = 0; i < passwordLength; ++i) pendingWifiPassword += (char)payload[2 + ssidLength + i];

      bleWifiConnectRequested = true;
      bleWifiStatusCharacteristic->setValue("RECEIVED");
      return;
    }

    bleWifiStatusCharacteristic->setValue("ERROR:COMMAND");
  }
};

class WifiScanCommandCallbacks : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* characteristic) override {
    const String command = characteristic->getValue();

    if (command == "SCAN" || command == "scan") {
      if (bleWifiScanCharacteristic == nullptr) {
        characteristic->setValue("ERROR:UNAVAILABLE");
        return;
      }
      if (wifiProvisioningInProgress || bleWifiScanRequested || bleWifiScanRunning) {
        characteristic->setValue("ERROR:BUSY");
        return;
      }

      // Start a fresh scan only when the previous scan has fully completed.
      bleWifiScanJson = "{\"networks\":[]}";
      bleWifiScanRequested = true;
      characteristic->setValue("SCANNING");
      return;
    }

    // The mobile client retrieves the completed JSON in small reads because
    // the default BLE ATT MTU cannot carry the complete scan response.
    if (command.startsWith("GET:")) {
      const String offsetText = command.substring(4);
      if (offsetText.length() == 0) {
        characteristic->setValue("ERROR:OFFSET");
        return;
      }

      for (unsigned int i = 0; i < offsetText.length(); ++i) {
        if (!isDigit(offsetText[i])) {
          characteristic->setValue("ERROR:OFFSET");
          return;
        }
      }

      const int offset = offsetText.toInt();
      if (offset < 0 || offset >= (int)bleWifiScanJson.length()) {
        characteristic->setValue("ERROR:OFFSET");
        return;
      }

      static const int BLE_WIFI_SCAN_CHUNK_SIZE = 18;
      characteristic->setValue(
        bleWifiScanJson.substring(offset, offset + BLE_WIFI_SCAN_CHUNK_SIZE).c_str()
      );
      return;
    }

    characteristic->setValue("ERROR:COMMAND");
  }
};

// Callback objects are owned by this sketch and reused across BLE radio
// restarts. BLECharacteristic::setCallbacks() and BLEServer::setCallbacks()
// retain raw pointers; allocating new callbacks on every BLE ON cycle leaks heap.
static RobotBleServerCallbacks robotBleServerCallbacks;
static WifiScanCommandCallbacks wifiScanCommandCallbacks;
static WifiCredentialCommandCallbacks wifiCredentialCommandCallbacks;
static BleControlCommandCallbacks bleControlCommandCallbacks;
static BLESecurity* bleSecurity = nullptr;
static BLEAdvertising* configuredBleAdvertising = nullptr;

static void logBleHeap(const char* stage) {
  const size_t internalFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const size_t internalLargest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  Serial.printf(
    ">> [BLE][MEM] %s | free=%u B | internal=%u B | largest_internal_block=%u B | max_alloc=%u B\n",
    stage, ESP.getFreeHeap(), (unsigned)internalFree, (unsigned)internalLargest, ESP.getMaxAllocHeap()
  );
}

bool startBleDiscovery() {
  if (bleStackActive) return true;
  if (!BLEDevice::init(BLE_DEVICE_NAME)) {
    Serial.println(">> BLE initialization failed.");
    return false;
  }
  bleServer = BLEDevice::createServer();
  bleServer->setCallbacks(&robotBleServerCallbacks);
  bleProvisioningService = bleServer->createService(BLE_PROVISIONING_SERVICE_UUID);
  bleDiscoveryCharacteristic = bleProvisioningService->createCharacteristic(
    BLE_DISCOVERY_CHARACTERISTIC_UUID,
    BLECharacteristic::PROPERTY_READ
  );
  bleDiscoveryCharacteristic->setValue("A-Rigator Wi-Fi provisioning available");

  // Stable hardware identity; unlike the phone's BLE device ID, this survives
  // reconnects and is derived from the ESP32 eFuse MAC address.
  char hardwareId[13];
  snprintf(hardwareId, sizeof(hardwareId), "%012llX", (unsigned long long)ESP.getEfuseMac());
  bleHardwareIdCharacteristic = bleProvisioningService->createCharacteristic(
    BLE_HARDWARE_ID_CHARACTERISTIC_UUID,
    BLECharacteristic::PROPERTY_READ
  );
  bleHardwareIdCharacteristic->setValue(hardwareId);

  bleWifiScanCharacteristic = bleProvisioningService->createCharacteristic(
    BLE_WIFI_SCAN_CHARACTERISTIC_UUID,
    BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE
  );
  bleWifiScanCharacteristic->setCallbacks(&wifiScanCommandCallbacks);
  bleWifiScanCharacteristic->setValue("{\"state\":\"idle\",\"networks\":[]}");

  bleWifiCredentialCharacteristic = bleProvisioningService->createCharacteristic(
    BLE_WIFI_CREDENTIAL_CHARACTERISTIC_UUID,
    BLECharacteristic::PROPERTY_WRITE
  );
  bleWifiCredentialCharacteristic->setAccessPermissions(ESP_GATT_PERM_WRITE_ENCRYPTED);
  bleWifiCredentialCharacteristic->setCallbacks(&wifiCredentialCommandCallbacks);

  bleWifiStatusCharacteristic = bleProvisioningService->createCharacteristic(
    BLE_WIFI_STATUS_CHARACTERISTIC_UUID,
    BLECharacteristic::PROPERTY_READ
  );
  bleWifiStatusCharacteristic->setValue("IDLE");

  // Read-only status exposes the saved network name, never its password.
  bleWifiConfigCharacteristic = bleProvisioningService->createCharacteristic(
    BLE_WIFI_CONFIG_CHARACTERISTIC_UUID,
    BLECharacteristic::PROPERTY_READ
  );
  const String initialWifiConfig = savedWifiCredentialsAvailable
    ? String("SAVED:") + savedWifiCredentials.ssid
    : String("NONE");
  bleWifiConfigCharacteristic->setAccessPermissions(ESP_GATT_PERM_READ_ENCRYPTED);
  bleWifiConfigCharacteristic->setValue(initialWifiConfig.c_str());

  if (bleSecurity == nullptr) bleSecurity = new BLESecurity();
  bleSecurity->setAuthenticationMode(true, false, true);
  bleSecurity->setCapability(ESP_IO_CAP_NONE);

  bleProvisioningService->start();

  // Separate control service keeps the existing Wi-Fi provisioning UUIDs
  // stable while adding command, acknowledgement, and telemetry channels.
  bleControlService = bleServer->createService(BLE_CONTROL_SERVICE_UUID);
  bleControlCommandCharacteristic = bleControlService->createCharacteristic(
    BLE_CONTROL_COMMAND_UUID, BLECharacteristic::PROPERTY_WRITE
  );
  bleControlCommandCharacteristic->setAccessPermissions(ESP_GATT_PERM_WRITE_ENCRYPTED);
  bleControlCommandCharacteristic->setCallbacks(&bleControlCommandCallbacks);

  bleControlAckCharacteristic = bleControlService->createCharacteristic(
    BLE_CONTROL_ACK_UUID, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
  );
  bleControlAckCharacteristic->setAccessPermissions(ESP_GATT_PERM_READ_ENCRYPTED);
  bleControlAckCharacteristic->setValue("{\"status\":\"ready\"}");

  bleControlTelemetryCharacteristic = bleControlService->createCharacteristic(
    BLE_CONTROL_TELEMETRY_UUID, BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
  );
  bleControlTelemetryCharacteristic->setAccessPermissions(ESP_GATT_PERM_READ_ENCRYPTED);
  bleControlTelemetryCharacteristic->setValue("{}");
  bleControlService->start();

  BLEAdvertising* advertising = BLEDevice::getAdvertising();
  // Older Arduino-ESP32 BLEDevice::deinit(false) retains the advertising
  // singleton. Add service UUIDs only when that object is new; otherwise
  // every Local/Remote cycle grows its internal UUID vector.
  if (advertising != configuredBleAdvertising) {
    advertising->addServiceUUID(BLE_PROVISIONING_SERVICE_UUID);
    advertising->addServiceUUID(BLE_CONTROL_SERVICE_UUID);
    configuredBleAdvertising = advertising;
  }
  advertising->setScanResponse(true);
  BLEDevice::startAdvertising();
  bleStackActive = true;
  Serial.println(">> BLE discovery advertising started (A-Rigator).");
  logBleHeap("after BLE startup");
  return true;
}

// Shut down the complete BLE host/controller stack before Remote Mode TLS.
// releaseControllerMemory=false is intentional: the controller must remain
// re-initializable for a later Remote -> Local transition in the same boot.
// This behavior still requires hardware validation on the target ESP32 core.
bool stopBleDiscovery() {
  if (!bleStackActive) return true;

  Serial.println(">> [BLE] Stopping advertising and deinitializing BLE stack...");
  logBleHeap("before BLE shutdown");

  // This firmware targets the legacy Arduino ESP32 BLE API. Some core versions'
  // BLEDevice::deinit(false) leave the singleton BLEServer and its GATT services
  // allocated. Remove the two services explicitly before deinit so a later
  // createService() cycle does not accumulate another GATT tree.
  BLEDevice::stopAdvertising();
  if (bleServer != nullptr) {
    if (bleControlService != nullptr) {
      BLEService* service = bleControlService;
      bleServer->removeService(service);
      // Unregister the service before releasing its characteristic objects.
      delete bleControlCommandCharacteristic;
      delete bleControlAckCharacteristic;
      delete bleControlTelemetryCharacteristic;
      // BLEService has a private destructor in Arduino-ESP32 3.3.12.
      // removeService() unregisters the native GATT service. Do not delete
      // the C++ BLEService: its destructor is private in this core version.
      bleControlService = nullptr;
      bleControlCommandCharacteristic = nullptr;
      bleControlAckCharacteristic = nullptr;
      bleControlTelemetryCharacteristic = nullptr;
    }
    if (bleProvisioningService != nullptr) {
      BLEService* service = bleProvisioningService;
      bleServer->removeService(service);
      delete bleDiscoveryCharacteristic;
      delete bleHardwareIdCharacteristic;
      delete bleWifiScanCharacteristic;
      delete bleWifiCredentialCharacteristic;
      delete bleWifiStatusCharacteristic;
      delete bleWifiConfigCharacteristic;
      // BLEService has a private destructor in Arduino-ESP32 3.3.12.
      // removeService() unregisters/deletes its native GATT service; the
      // BLE library owns the C++ BLEService object's lifetime.
      bleProvisioningService = nullptr;
      bleDiscoveryCharacteristic = nullptr;
      bleHardwareIdCharacteristic = nullptr;
      bleWifiScanCharacteristic = nullptr;
      bleWifiCredentialCharacteristic = nullptr;
      bleWifiStatusCharacteristic = nullptr;
      bleWifiConfigCharacteristic = nullptr;
    }
  }

  // Do not release controller memory: Remote -> Local must be possible in the
  // same boot. BLEDevice::deinit(false) deinitializes the host/controller but
  // preserves the controller's reusable memory region.
  BLEDevice::deinit(false);

  bleStackActive = false;
  bleClientConnected = false;
  bleClientDisconnectedPending = false;
  bleControlCommandPending = false;
  pendingBleControlCommand = "";
  bleControlAssembly = "";
  bleControlExpectedLength = -1;

  bleServer = nullptr;
  bleControlService = nullptr;
  bleControlCommandCharacteristic = nullptr;
  bleControlAckCharacteristic = nullptr;
  bleControlTelemetryCharacteristic = nullptr;
  bleProvisioningService = nullptr;
  bleDiscoveryCharacteristic = nullptr;
  bleWifiScanCharacteristic = nullptr;
  bleWifiCredentialCharacteristic = nullptr;
  bleWifiStatusCharacteristic = nullptr;
  bleWifiConfigCharacteristic = nullptr;
  bleHardwareIdCharacteristic = nullptr;

  Serial.println(">> [BLE] Stack stopped; controller memory retained for restart.");
  logBleHeap("after BLE shutdown");
  return true;
}

// ============================================================================
// 2. PIN DEFINITIONS
// ============================================================================
#define SDA_PIN             21    // WeMos Shield D2 (SDA)
#define SCL_PIN             22    // WeMos Shield D1 (SCL)
#define SHIELD_RST_PIN      23    // WeMos Shield RST (moved off boot-strapping GPIO5)

#define PUMP_RELAY_PIN      4     // Relay IN (D4 on ESP32)
#define STEER_SERVO_PIN     13    // MG996R Steering Servo (D13 on ESP32)
#define NOZZLE_SERVO_PIN    33    // Nozzle Sweep Servo (moved off boot-strapping GPIO12)

#define LINE_LEFT_PIN       14    // TCRT5000 Left Digital (D14)
#define LINE_RIGHT_PIN      27    // TCRT5000 Right Digital (D27)

// Front obstacle-detection sonar
#define OBSTACLE_TRIG_PIN   18    // JSN-B02 Trigger (D18)
#define OBSTACLE_ECHO_PIN   19    // JSN-B02 Echo (D19)

// Reservoir water-level JSN-B02 sonar.
#define WATER_TRIG_PIN      25
#define WATER_ECHO_PIN      26
static const float WATER_EMPTY_DISTANCE_CM = 13.0f;
static const float WATER_FULL_DISTANCE_CM = 2.0f;
static const unsigned long WATER_SENSOR_INTERVAL_MS = 1000;
static const unsigned long WATER_SENSOR_TIMEOUT_US = 25000;
float waterDistanceCm = 0.0f;
float waterLevelPercent = 0.0f;
bool waterSensorValid = false;
unsigned long lastWaterSensorReadAt = 0;

// Added peripherals (ESP32-WROOM-32U)
#define DFPLAYER_RX_PIN     16    // ESP32 RX2 <- DFPlayer TX
#define DFPLAYER_TX_PIN     17    // ESP32 TX2 -> DFPlayer RX
#define LED_MOSFET_PIN      32    // F5305S module signal input
#define BATTERY_ADC_PIN     35    // Voltage sensor analog output (ADC1, input-only)

// ============================================================================
// 3. CONSTANTS & FULL-POWER SETTINGS
// ============================================================================
#define SHIELD_ADDR         0x30
#define MOTOR_A             0x00
#define MOTOR_B             0x01

#define CMD_BRAKE           0x00
#define CMD_CW               0x01
#define CMD_CCW              0x02
#define CMD_STOP            0x03

#define FULL_POWER          100.0

// The factory firmware on some WeMos V1 motor shields can lock its I2C
// interface after ~10 seconds without a command. Refresh the last output
// every 4 seconds to keep the shield responsive without changing motor state.
static const unsigned long SHIELD_KEEPALIVE_INTERVAL_MS = 4000;
static const unsigned long SHIELD_RECOVERY_RETRY_MS = 5000;
static const uint32_t MOTOR_PWM_FREQUENCY_HZ = 1000;
unsigned long lastShieldKeepAlive = 0;
unsigned long lastShieldRecoveryAttemptAt = 0;
uint32_t motorShieldI2cErrorCount = 0;
uint32_t motorShieldRecoveryAttempts = 0;
bool motorShieldFaultActive = false;
bool i2cBusInitialized = false;
bool motorShieldInitialized = false;
uint8_t lastShieldMotorDirection = CMD_BRAKE;
float lastShieldMotorSpeed = 0.0;

#define RELAY_ON            LOW
#define RELAY_OFF           HIGH

int steeringLeftAngle = 15;
int steeringCenterAngle = 90;
int steeringRightAngle = 165;
int nozzleMinimumAngle = 30;
int nozzleCenterAngle = 90;
int nozzleMaximumAngle = 150;
int nozzleLeftSectorMaximumAngle = 70;
int nozzleRightSectorMinimumAngle = 110;
#define STEER_CENTER steeringCenterAngle
#define STEER_LEFT steeringLeftAngle
#define STEER_RIGHT steeringRightAngle
#define NOZZLE_CENTER nozzleCenterAngle
#define NOZZLE_MIN_SWEEP nozzleMinimumAngle
#define NOZZLE_MAX_SWEEP nozzleMaximumAngle
#define NOZZLE_LEFT_SECTOR_MAX nozzleLeftSectorMaximumAngle
#define NOZZLE_RIGHT_SECTOR_MIN nozzleRightSectorMinimumAngle

bool isRobotHardwareConfigurationValid(
  int steerLeft, int steerCenter, int steerRight,
  int nozzleMin, int nozzleCenter, int nozzleMax,
  int nozzleLeft, int nozzleRight) {
  return steerLeft >= 0 && steerLeft < steerCenter && steerCenter < steerRight && steerRight <= 180 &&
         nozzleMin >= 0 && nozzleMin < nozzleLeft && nozzleLeft <= nozzleCenter &&
         nozzleCenter < nozzleRight && nozzleRight < nozzleMax && nozzleMax <= 180;
}

void loadRobotHardwareConfiguration() {
  robotHardwarePreferences.begin("arig-hw", false);
  steeringLeftAngle = robotHardwarePreferences.getInt("st_left", 15);
  steeringCenterAngle = robotHardwarePreferences.getInt("st_center", 90);
  steeringRightAngle = robotHardwarePreferences.getInt("st_right", 165);
  nozzleMinimumAngle = robotHardwarePreferences.getInt("nz_min", 15);
  nozzleCenterAngle = robotHardwarePreferences.getInt("nz_center", 90);
  nozzleMaximumAngle = robotHardwarePreferences.getInt("nz_max", 165);
  nozzleLeftSectorMaximumAngle = robotHardwarePreferences.getInt("nz_left", 70);
  nozzleRightSectorMinimumAngle = robotHardwarePreferences.getInt("nz_right", 110);

  // Migrate only the previous factory-default nozzle calibration. Preserve any
  // user-customized calibration already stored on the robot.
  const int hardwareConfigVersion = robotHardwarePreferences.getInt("cfg_ver", 1);
  if (hardwareConfigVersion < 2) {
    if (nozzleMinimumAngle == 30 && nozzleCenterAngle == 90 &&
        nozzleMaximumAngle == 150 && nozzleLeftSectorMaximumAngle == 70 &&
        nozzleRightSectorMinimumAngle == 110) {
      nozzleMinimumAngle = 15;
      nozzleMaximumAngle = 165;
    }
    robotHardwarePreferences.putInt("cfg_ver", 2);
  }

  if (!isRobotHardwareConfigurationValid(steeringLeftAngle, steeringCenterAngle, steeringRightAngle,
      nozzleMinimumAngle, nozzleCenterAngle, nozzleMaximumAngle,
      nozzleLeftSectorMaximumAngle, nozzleRightSectorMinimumAngle)) {
    steeringLeftAngle = 15; steeringCenterAngle = 90; steeringRightAngle = 165;
    nozzleMinimumAngle = 15; nozzleCenterAngle = 90; nozzleMaximumAngle = 165;
    nozzleLeftSectorMaximumAngle = 70; nozzleRightSectorMinimumAngle = 110;
    Serial.println(">> [CONFIG] Invalid saved servo calibration; using safe defaults.");
  }
}

bool saveRobotHardwareConfiguration(
  int steerLeft, int steerCenter, int steerRight,
  int nozzleMin, int nozzleCenter, int nozzleMax,
  int nozzleLeft, int nozzleRight) {
  if (!isRobotHardwareConfigurationValid(steerLeft, steerCenter, steerRight,
      nozzleMin, nozzleCenter, nozzleMax, nozzleLeft, nozzleRight)) return false;
  // Persist every field before changing the live configuration. Preferences::putInt
  // returns the number of bytes written; do not report success on a partial NVS write.
  const bool saved =
      robotHardwarePreferences.putInt("st_left", steerLeft) == sizeof(int) &&
      robotHardwarePreferences.putInt("st_center", steerCenter) == sizeof(int) &&
      robotHardwarePreferences.putInt("st_right", steerRight) == sizeof(int) &&
      robotHardwarePreferences.putInt("nz_min", nozzleMin) == sizeof(int) &&
      robotHardwarePreferences.putInt("nz_center", nozzleCenter) == sizeof(int) &&
      robotHardwarePreferences.putInt("nz_max", nozzleMax) == sizeof(int) &&
      robotHardwarePreferences.putInt("nz_left", nozzleLeft) == sizeof(int) &&
      robotHardwarePreferences.putInt("nz_right", nozzleRight) == sizeof(int) &&
      robotHardwarePreferences.putInt("cfg_ver", 2) == sizeof(int);
  if (!saved) {
    Serial.println(">> [CONFIG] Hardware calibration could not be fully persisted; live values were not changed.");
    return false;
  }

  steeringLeftAngle = steerLeft; steeringCenterAngle = steerCenter; steeringRightAngle = steerRight;
  nozzleMinimumAngle = nozzleMin; nozzleCenterAngle = nozzleCenter; nozzleMaximumAngle = nozzleMax;
  nozzleLeftSectorMaximumAngle = nozzleLeft; nozzleRightSectorMinimumAngle = nozzleRight;
  Serial.printf(">> [CONFIG] Servo calibration saved | steering %d/%d/%d | nozzle %d/%d/%d | sectors %d/%d\n",
    steeringLeftAngle, steeringCenterAngle, steeringRightAngle,
    nozzleMinimumAngle, nozzleCenterAngle, nozzleMaximumAngle,
    nozzleLeftSectorMaximumAngle, nozzleRightSectorMinimumAngle);
  return true;
}

#define OBSTACLE_STOP_CM    25

// ============================================================================
// 4. STATE VARIABLES
// ============================================================================
enum RobotMode {
  MODE_MANUAL,
  MODE_AUTONOMOUS
};

RobotMode currentMode = MODE_MANUAL;
enum AutonomousMode { AUTO_NONE, AUTO_GENERIC, AUTO_PATHWAY, AUTO_TERRAIN };
AutonomousMode activeAutonomousMode = AUTO_NONE;
int terrainBias = 0; // -1 = left, 0 = neutral, 1 = right
const int TERRAIN_BIAS_OFFSET_DEGREES = 10;
const unsigned long TERRAIN_STEERING_INTERVAL_MS = 650;
const int TERRAIN_STEERING_PATTERN[4] = { STEER_LEFT, STEER_CENTER, STEER_RIGHT, STEER_CENTER };
int terrainPatternIndex = 0;
unsigned long lastTerrainSteeringStep = 0;
uint8_t manualMotorDir = CMD_STOP;
bool pumpState = false;
// Emergency-stop latch is controlled by firmware commands; the chassis reset
// buttons are wired directly to ESP32 EN and do not consume a GPIO.
bool emergencyStopLatched = false;
bool nozzleSweepActive = false;
bool manualTerrainModeActive = false;
int manualTerrainSteeringAngle = STEER_LEFT;
unsigned long lastManualTerrainSteeringStep = 0;
int irrigationLeftSeconds = 3;
int irrigationBackSeconds = 3;
int irrigationRightSeconds = 3;
int irrigationRepeatCount = 1;
bool irrigationSequenceActive = false;
bool irrigationSequenceManual = false;
String serialCommandBuffer;
bool irrigationSequenceSpraying = false;
bool irrigationZoneLatched = false;
uint8_t irrigationSequencePhase = 0;
int irrigationSequencesCompleted = 0;
unsigned long irrigationPhaseStartedAt = 0;
int nozzleSweepAngle = NOZZLE_MIN_SWEEP;
int nozzleSweepMinimumAngle = NOZZLE_MIN_SWEEP;
int nozzleSweepMaximumAngle = NOZZLE_MAX_SWEEP;
int nozzleSweepDirection = 1;
unsigned long lastNozzleSweepStep = 0;
unsigned long lastMotorRefresh = 0;
unsigned long lastManualControlRefresh = 0;
bool manualControlLeaseActive = false;
bool controlsEnabled = false;

// Added peripherals: DFPlayer Mini, LED power switch, and battery telemetry.
// Requires the "DFRobotDFPlayerMini" Arduino library.
HardwareSerial audioSerial(2);
DFRobotDFPlayerMini audioPlayer;
bool audioAvailable = false;
uint8_t audioVolume = 25;

// Root-directory DFPlayer catalog. Startup is 0001; idle clips are 0008-0010;
// victory is 0023; music occupies 0024-0033.
enum RobotSoundEffect : uint8_t {
  SFX_STARTUP=1, SFX_READY=2, SFX_SHUTDOWN=3, SFX_APP_CONNECTED=4,
  SFX_APP_DISCONNECTED=5, SFX_IRRIGATION_START=6, SFX_WATER_SPRAY=7,
  SFX_IDLE_1=8, SFX_IDLE_2=9, SFX_IDLE_3=10,
  SFX_IRRIGATION_COMPLETE=11, SFX_AUTONOMOUS_START=12,
  SFX_AUTONOMOUS_STOP=13, SFX_OBSTACLE_DETECTED=14,
  SFX_OBSTACLE_CLEARED=15, SFX_NAVIGATION_COMPLETE=16,
  SFX_WATER_LOW=17, SFX_BATTERY_LOW=18, SFX_SYSTEM_ERROR=19,
  SFX_EMERGENCY_STOP=20, SFX_FUNNY_CONFIRMATION=21, SFX_VICTORY=23
};
static const uint16_t MUSIC_ROOT_FIRST_FILE=24;
static const uint8_t MUSIC_TRACK_COUNT=10;
static const uint16_t MUSIC_ROOT_LAST_FILE=MUSIC_ROOT_FIRST_FILE + MUSIC_TRACK_COUNT - 1;
bool waterLowAudioWarningActive=false;
bool userMusicPlaybackActive = false;
bool victoryAudioPending=false;
unsigned long victoryAudioDueAt=0;
bool ledOutputEnabled = false;
bool ledManualOverride = false;
enum LedEffectMode : uint8_t { LED_EFFECT_OFF, LED_EFFECT_SOLID, LED_EFFECT_PULSE, LED_EFFECT_FLASH };
LedEffectMode ledEffectMode = LED_EFFECT_OFF;
unsigned long ledEffectStartedAt = 0;
uint8_t selectedMusicTrack = 0;
unsigned long ledControllerStartedAt = 0;
bool idleGatorLedPulseActive = false;
unsigned long idleGatorLedPulseStartedAt = 0;
static const unsigned long IDLE_GATOR_LED_PULSE_MS = 120UL;
bool readyAnnouncementPending = false;
unsigned long startupAnnouncementAt = 0;
unsigned long idleSoundStartedAt = 0;
unsigned long idleSoundIntervalMs = 0;
unsigned long lastPersonalitySoundAt = 0;
bool wasRobotMoving = false;
bool wasAutonomousIrrigating = false;
static const unsigned long IDLE_SOUND_MIN_INTERVAL_MS = 15000UL;
static const unsigned long IDLE_SOUND_MAX_INTERVAL_MS = 120000UL;
static const unsigned long MOVEMENT_SOUND_COOLDOWN_MS = 45000UL;
static const unsigned long IRRIGATION_CHATTER_INTERVAL_MS = 75000UL;
float batteryVoltage = 0.0f;
bool batteryVoltageValid = false;
unsigned long lastBatteryRead = 0;
static const unsigned long BATTERY_SAMPLE_INTERVAL_MS = 100;
static const uint8_t BATTERY_AVERAGE_SAMPLE_COUNT = 20;
uint16_t batteryVoltageSamples[BATTERY_AVERAGE_SAMPLE_COUNT] = {};
uint8_t batteryVoltageSampleIndex = 0;
uint8_t batteryVoltageSampleCount = 0;
uint32_t batteryVoltageSampleTotal = 0;
bool batterySerialMonitorEnabled = false;
unsigned long lastBatterySerialPrintAt = 0;
static const unsigned long BATTERY_SERIAL_PRINT_INTERVAL_MS = 1000;
static const float BATTERY_DIVIDER_RATIO = 5.0f; // Standard 0-25V sensor module
// User-calibrated 2S LiFePO4 alert thresholds. Verify the voltage sensor
// against a multimeter under load and confirm the pack BMS cutoff separately.
static const float BATTERY_LOW_WARNING_V = 5.6f;
static const float BATTERY_CRITICAL_V = 4.9f;
static const float BATTERY_LOW_CLEAR_V = 5.8f;
static const float BATTERY_CRITICAL_CLEAR_V = 5.1f;
static const bool BATTERY_CRITICAL_STOP_ENABLED = false; // Enable only after meter calibration
static const unsigned long BATTERY_WARNING_REPEAT_MS = 60000;
bool lowBatteryWarningActive = false;
bool criticalBatteryWarningActive = false;
unsigned long lastBatteryWarningAt = 0;
bool obstacleWasDetected = false;
unsigned long lastObstacleAlertAt = 0;
static const unsigned long OBSTACLE_AUDIO_COOLDOWN_MS = 10000;
static const unsigned long WARNING_AUDIO_PRIORITY_MS = 8000;
unsigned long warningAudioPriorityUntil = 0;

void publishBleControlAck(const String& commandId, const char* status,
                          const char* code, const char* message) {
  if (bleControlAckCharacteristic == nullptr) return;
  StaticJsonDocument<384> doc;
  doc["commandId"] = commandId;
  doc["status"] = status;
  doc["code"] = code;
  doc["message"] = message;
  doc["musicTrack"] = selectedMusicTrack;
  doc["musicFileNumber"] = selectedMusicTrack == 0 ? 0 :
      (MUSIC_ROOT_FIRST_FILE + selectedMusicTrack - 1);
  String payload;
  serializeJson(doc, payload);
  bleControlAckCharacteristic->setValue(payload.c_str());
}

void serviceBleControlCommands() {
  if (!bleControlCommandPending) return;

  String raw = pendingBleControlCommand;
  pendingBleControlCommand = "";
  bleControlCommandPending = false;

  StaticJsonDocument<512> doc;
  if (deserializeJson(doc, raw) || !doc.is<JsonObject>()) {
    publishBleControlAck("", "rejected", "INVALID_JSON", "Command JSON is invalid");
    return;
  }

  const int version = doc["version"] | 0;
  const String commandId = doc["commandId"] | "";
  const String command = doc["command"] | "";
  if (version != 1 || commandId.length() < 8 || commandId.length() > 64 || command.length() == 0) {
    publishBleControlAck(commandId, "rejected", "INVALID_ENVELOPE", "Command envelope is invalid");
    return;
  }

  if (emergencyStopLatched && command != "stop" && command != "pump_off" &&
      command != "factory_reset" && command != "led_output" &&
      command != "switch_local" && command != "switch_remote") {
    publishBleControlAck(commandId, "rejected", "ESTOP_LATCHED", "Emergency stop is latched");
    return;
  }

  if (command == "factory_reset") {
    publishBleControlAck(commandId, "accepted", "FACTORY_RESET", "Factory reset accepted; robot is restarting");
    delay(300);
    performFactoryReset();
    return;
  }

  if (command == "switch_remote" || command == "switch_local") {
    if (command == "switch_remote" && !savedWifiCredentialsAvailable) {
      publishBleControlAck(commandId, "rejected", "WIFI_NOT_CONFIGURED", "Save Wi-Fi credentials before switching to Remote Mode");
      return;
    }
    // A BLE-initiated mode switch transfers manual-control ownership away from MQTT.
    manualControlViaMqtt = false;
    publishBleControlAck(commandId, "accepted", "MODE_SWITCHING", "Operating mode transition accepted");
    requestOperatingMode(command == "switch_remote" ? ROBOT_MODE_REMOTE : ROBOT_MODE_LOCAL);
    return;
  }
  if (command != "heartbeat" && command != "irrigation_profile" &&
      command != "audio_volume" && command != "led_output" &&
      command != "music_track" && command != "led_effect")
    manualControlViaMqtt = false;
  bool supported = true;
  bleCommandRejected = false;
  bleCommandExecution = true;
  if (command == "robot_config") {
    JsonObjectConst payload = doc["payload"].as<JsonObjectConst>();
    const int sl = payload["steeringLeft"] | -1;
    const int sc = payload["steeringCenter"] | -1;
    const int sr = payload["steeringRight"] | -1;
    const int nmin = payload["nozzleMinimum"] | -1;
    const int nc = payload["nozzleCenter"] | -1;
    const int nmax = payload["nozzleMaximum"] | -1;
    const int nl = payload["nozzleLeftSectorMaximum"] | -1;
    const int nr = payload["nozzleRightSectorMinimum"] | -1;
    if (currentMode == MODE_AUTONOMOUS || irrigationSequenceActive || nozzleSweepActive ||
        manualTerrainModeActive || manualMotorDir != CMD_STOP || pumpState ||
        !isRobotHardwareConfigurationValid(sl, sc, sr, nmin, nc, nmax, nl, nr)) {
      bleCommandExecution = false;
      publishBleControlAck(commandId, "rejected", "INVALID_ROBOT_CONFIG",
                           "Configuration is invalid or a motion/irrigation task is active");
      return;
    }
    if (!saveRobotHardwareConfiguration(sl, sc, sr, nmin, nc, nmax, nl, nr)) {
      bleCommandExecution = false;
      publishBleControlAck(commandId, "rejected", "CONFIG_SAVE_FAILED", "Could not persist robot configuration");
      return;
    }
  } else if (command == "audio_volume") {
    JsonObjectConst payload = doc["payload"].as<JsonObjectConst>();
    const int requestedVolume = payload["volume"] | -1;
    if (!setAudioVolume(requestedVolume)) {
      bleCommandExecution = false;
      publishBleControlAck(commandId, "rejected", "INVALID_AUDIO_VOLUME", "Volume must be 0-30 and could not be saved");
      return;
    }
  } else if (command == "led_output") {
    JsonObjectConst payload = doc["payload"].as<JsonObjectConst>();
    const bool enabled = payload["enabled"] | false;
    if (enabled && emergencyStopLatched) {
      bleCommandExecution = false;
      publishBleControlAck(commandId, "rejected", "ESTOP_LATCHED", "LEDs cannot be enabled while emergency stop is latched");
      return;
    }
    ledManualOverride = true;
    ledEffectMode = enabled ? LED_EFFECT_SOLID : LED_EFFECT_OFF;
    ledEffectStartedAt = millis();
    setLedOutput(enabled);
  } else if (command == "led_effect") {
    JsonObjectConst payload = doc["payload"].as<JsonObjectConst>();
    const String effect = payload["effect"] | "off";
    if (!setLedEffect(effect)) {
      bleCommandExecution = false;
      publishBleControlAck(commandId, "rejected", "LED_EFFECT_REJECTED", "LED effect is invalid or blocked by emergency stop");
      return;
    }
  } else if (command == "music_track") {
    JsonObjectConst payload = doc["payload"].as<JsonObjectConst>();
    const int track = payload["track"] | -1;
    if (!setMusicTrack(track)) {
      bleCommandExecution = false;
      publishBleControlAck(commandId, "rejected", "MUSIC_TRACK_UNAVAILABLE", "Select No Music or a valid track; verify the DFPlayer and root microSD files 0024-0033");
      return;
    }
  } else if (command == "irrigation_profile") {
    JsonObjectConst payload = doc["payload"].as<JsonObjectConst>();
    const int left = payload["left"] | -1;
    const int back = payload["back"] | -1;
    const int right = payload["right"] | -1;
    const int repeat = payload["repeat"] | -1;
    if (currentMode == MODE_AUTONOMOUS || irrigationSequenceActive ||
        left < 0 || left > 60 || back < 0 || back > 60 ||
        right < 0 || right > 60 || repeat < 1 || repeat > 20 ||
        (left == 0 && back == 0 && right == 0)) {
      bleCommandExecution = false;
      publishBleControlAck(commandId, "rejected", "INVALID_PROFILE",
                           "Profile values are invalid or irrigation is currently active");
      return;
    }
    irrigationLeftSeconds = left;
    irrigationBackSeconds = back;
    irrigationRightSeconds = right;
    irrigationRepeatCount = repeat;
  } else if (command == "forward") {
    setManualMotorDirection(CMD_CW, "forward");
  } else if (command == "reverse") {
    setManualMotorDirection(CMD_CCW, "reverse");
  } else if (command == "stop") {
    handleStop();
  } else if (command == "pump_on") {
    handlePumpOn();
  } else if (command == "pump_off") {
    handlePumpOff();
  } else if (command == "heartbeat") {
    handleHeartbeat();
  } else if (command == "steer_left") {
    handleSteerLeft();
  } else if (command == "steer_right") {
    handleSteerRight();
  } else if (command == "steer_center") {
    handleSteerCenter();
  } else if (command == "nozzle_sweep" || command == "nozzle_sweep_full") {
    handleFullNozzleSweep();
  } else if (command == "nozzle_sweep_left") {
    handleLeftNozzleSweep();
  } else if (command == "nozzle_sweep_back") {
    handleBackNozzleSweep();
  } else if (command == "nozzle_sweep_right") {
    handleRightNozzleSweep();
  } else if (command == "nozzle_sweep_stop") {
    handleNozzleSweepStop();
  } else if (command == "irrigation_start") {
    handleIrrigationStart();
  } else if (command == "irrigation_stop") {
    handleIrrigationStop();
  } else if (command == "autonomous_start") {
    handleAutonomousStart();
  } else if (command == "autonomous_stop") {
    handleAutonomousStop();
  } else if (command == "pathway_start") {
    handlePathwayStart();
  } else if (command == "pathway_stop") {
    handlePathwayStop();
  } else if (command == "terrain_start") {
    handleTerrainStart();
  } else if (command == "terrain_bias_left") {
    handleTerrainBiasLeft();
  } else if (command == "terrain_bias_right") {
    handleTerrainBiasRight();
  } else if (command == "terrain_bias_center") {
    handleTerrainBiasCenter();
  } else if (command == "terrain_stop") {
    handleTerrainStop();
  } else if (command == "manual_terrain_start") {
    handleManualTerrainStart();
  } else if (command == "manual_terrain_stop") {
    handleManualTerrainStop();
  } else if (command == "reset_shield") {
    handleResetShield();
  } else {
    supported = false;
  }

  bleCommandExecution = false;
  if (!supported) {
    publishBleControlAck(commandId, "rejected", "UNSUPPORTED_COMMAND", "Command is not enabled over BLE yet");
  } else if (bleCommandRejected) {
    publishBleControlAck(commandId, "rejected", "COMMAND_REJECTED", "Robot safety or operating-state checks rejected the command");
  } else {
    publishBleControlAck(commandId, "executed", "OK", "Command accepted by robot");
  }
}

void publishBleTelemetryIfDue() {
  if (millis() - lastBleTelemetryAt < 1000) return;
  if (operatingMode == ROBOT_MODE_LOCAL && bleControlTelemetryCharacteristic == nullptr) return;
  lastBleTelemetryAt = millis();

  StaticJsonDocument<1536> doc;
  doc["firmwareVersion"] = ARIGATOR_FIRMWARE_VERSION;
  doc["operatingMode"] = operatingModeName();
  doc["connectionState"] = connectionStateName();
  doc["mqttConnected"] = mqttManager.connected();
  doc["state"] = currentMode == MODE_AUTONOMOUS ? (pumpState ? "Watering" : "Automatic") :
                 ((manualMotorDir == CMD_CW || manualMotorDir == CMD_CCW) ? "Manual" : "Idle");
  doc["mode"] = currentMode == MODE_AUTONOMOUS ? "Automatic" : "Manual";
  switch (activeAutonomousMode) {
    case AUTO_PATHWAY: doc["autonomousMode"] = "PATHWAY"; break;
    case AUTO_TERRAIN: doc["autonomousMode"] = "TERRAIN"; break;
    case AUTO_GENERIC: doc["autonomousMode"] = "GENERIC"; break;
    default: doc["autonomousMode"] = "NONE"; break;
  }
  doc["pumpIsOn"] = pumpState;
  doc["batteryVoltage"] = batteryVoltageValid ? batteryVoltage : 0.0f;
  doc["batteryVoltageValid"] = batteryVoltageValid;
  doc["controlsEnabled"] = controlsEnabled;  // Diagnostic only; command safety is enforced separately.
  doc["emergencyStopLatched"] = emergencyStopLatched;
  const bool wifiConnected = WiFi.status() == WL_CONNECTED;
  doc["wifiConnected"] = wifiConnected;
  if (wifiConnected) {
    doc["wifiRssi"] = WiFi.RSSI();
    doc["wifiIp"] = WiFi.localIP().toString();
  } else {
    doc["wifiRssi"] = nullptr;
    doc["wifiIp"] = "";
  }
  doc["hostname"] = "A-Rigator";
  const float obstacleDistanceCm = getObstacleDistanceCM();
  const bool obstacleEchoDetected = obstacleDistanceCm < 999.0f;
  doc["obstacleDistanceCm"] = obstacleDistanceCm;
  doc["obstacleEchoDetected"] = obstacleEchoDetected;
  doc["obstacleDetected"] = obstacleEchoDetected && obstacleDistanceCm < OBSTACLE_STOP_CM;
  doc["waterSensorValid"] = waterSensorValid;
  doc["waterDistanceCm"] = nullptr;
  if (waterSensorValid) doc["waterDistanceCm"] = waterDistanceCm;
  doc["waterLevelPercent"] = waterSensorValid ? waterLevelPercent : 0.0f;
  doc["audioVolume"] = audioVolume;
  doc["musicTrack"] = selectedMusicTrack;
  doc["musicFileNumber"] = selectedMusicTrack == 0 ? 0 :
      (MUSIC_ROOT_FIRST_FILE + selectedMusicTrack - 1);
  doc["ledOutputEnabled"] = ledOutputEnabled;
  doc["obstacleStopThresholdCm"] = OBSTACLE_STOP_CM;
  doc["manualControlTimeoutMs"] = REMOTE_MANUAL_CONTROL_TIMEOUT_MS;
  doc["steeringLeftAngle"] = STEER_LEFT;
  doc["steeringCenterAngle"] = STEER_CENTER;
  doc["steeringRightAngle"] = STEER_RIGHT;
  doc["nozzleMinimumAngle"] = NOZZLE_MIN_SWEEP;
  doc["nozzleCenterAngle"] = NOZZLE_CENTER;
  doc["nozzleMaximumAngle"] = NOZZLE_MAX_SWEEP;
  doc["nozzleLeftSectorMaximumAngle"] = NOZZLE_LEFT_SECTOR_MAX;
  doc["nozzleRightSectorMinimumAngle"] = NOZZLE_RIGHT_SECTOR_MIN;
  doc["lineGpio14"] = digitalRead(14) == HIGH;
  doc["lineGpio27"] = digitalRead(27) == HIGH;
  doc["connectionMode"] = operatingMode == ROBOT_MODE_REMOTE ? "IoT" : "BLE";
  String payload;
  serializeJson(doc, payload);
  // Keep the BLE GATT value below the 512-byte attribute limit. The full
  // snapshot remains available over MQTT; BLE carries every live sensor and
  // status field needed by the app in a compact representation.
  if (bleControlTelemetryCharacteristic != nullptr) {
    StaticJsonDocument<768> bleDoc;
    const char* bleFields[] = {
      "operatingMode", "state", "mode", "autonomousMode", "pumpIsOn",
      "batteryVoltage", "batteryVoltageValid", "wifiConnected",
      "waterSensorValid", "waterDistanceCm", "waterLevelPercent",
      "obstacleDistanceCm", "obstacleEchoDetected", "obstacleDetected",
      "obstacleStopThresholdCm", "manualControlTimeoutMs",
      "lineGpio14", "lineGpio27", "audioVolume", "musicTrack",
      "musicFileNumber", "ledOutputEnabled"
    };
    for (const char* field : bleFields) {
      if (doc.containsKey(field)) bleDoc[field] = doc[field];
    }
    String blePayload;
    serializeJson(bleDoc, blePayload);
    if (blePayload.length() <= 500) {
      bleControlTelemetryCharacteristic->setValue(blePayload.c_str());
    } else {
      Serial.printf(">> [BLE TELEMETRY] Compact payload too large: %u bytes\n",
                    (unsigned)blePayload.length());
    }
  }
  // MQTT continues to receive the complete telemetry snapshot.
  if (mqttManager.connected()) mqttManager.publishTelemetry(payload);
}


// Forget the saved router profile while preserving BLE local access.
bool forgetSavedWifiNetwork() {
  setPump(false);
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  irrigationZoneLatched = false;
  currentMode = MODE_MANUAL;
  activeAutonomousMode = AUTO_NONE;
  manualMotorDir = CMD_STOP;
  manualControlLeaseActive = false;
  driveMotor(CMD_BRAKE, 0.0);

  if (!wifiCredentialStore.clear()) {
    savedWifiCredentialsAvailable = wifiCredentialStore.load(savedWifiCredentials);
    Serial.println(">> Failed to clear saved Wi-Fi credentials.");
    return false;
  }

  savedWifiCredentials.ssid = "";
  savedWifiCredentials.password = "";
  savedWifiCredentialsAvailable = false;
  if (bleWifiConfigCharacteristic) bleWifiConfigCharacteristic->setValue("NONE");
  if (bleWifiStatusCharacteristic) bleWifiStatusCharacteristic->setValue("FORGOTTEN");
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false, true);
  requestOperatingMode(ROBOT_MODE_LOCAL);
  Serial.println(">> Saved router Wi-Fi forgotten. Returning to Local Mode; BLE remains available.");
  return true;
}


// Restore firmware-owned settings to the same state as a brand-new robot.
// Cloud account ownership and cloud-stored data are deliberately not touched.
bool performFactoryReset() {
  Serial.println(">> [FACTORY RESET] Stopping outputs and clearing robot configuration...");
  setPump(false);
  driveMotor(CMD_BRAKE, 0.0);
  setLedOutput(false);
  if (audioAvailable) audioPlayer.stop();
  playAudioTrack(SFX_SHUTDOWN);
  delay(700);

  manualControlLeaseActive = false;
  manualTerrainModeActive = false;
  nozzleSweepActive = false;
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  irrigationSequenceManual = false;
  irrigationZoneLatched = false;
  activeAutonomousMode = AUTO_NONE;
  currentMode = MODE_MANUAL;
  manualMotorDir = CMD_STOP;
  emergencyStopLatched = false;
  pendingModeTransition = false;

  mqttManager.stop();
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_OFF);

  const bool wifiCleared = wifiCredentialStore.clear();
  const bool modeCleared = connectionModeStore.clear();
  const bool hardwareConfigCleared = robotHardwarePreferences.clear();
  if (!memoryRecoveryStorageReady)
    memoryRecoveryStorageReady = memoryRecoveryPreferences.begin("arigator_rec", false);
  const bool recoveryStateCleared = memoryRecoveryStorageReady && memoryRecoveryPreferences.clear();
  if (!wifiCleared || !modeCleared || !hardwareConfigCleared || !recoveryStateCleared) {
    Serial.printf(">> [FACTORY RESET] FAILED (Wi-Fi store: %s, mode store: %s, hardware config: %s, recovery state: %s). Do not power off; retry after checking storage.\n",
      wifiCleared ? "OK" : "FAILED", modeCleared ? "OK" : "FAILED",
      hardwareConfigCleared ? "OK" : "FAILED", recoveryStateCleared ? "OK" : "FAILED");
    return false;
  }

  savedWifiCredentials.ssid = "";
  savedWifiCredentials.password = "";
  savedWifiCredentialsAvailable = false;
  operatingMode = ROBOT_MODE_LOCAL;
  requestedOperatingMode = ROBOT_MODE_LOCAL;
  connectionState = CONN_LOCAL_ACTIVE;
  if (bleWifiConfigCharacteristic) bleWifiConfigCharacteristic->setValue("NONE");
  if (bleWifiStatusCharacteristic) bleWifiStatusCharacteristic->setValue("FACTORY_RESET");

  Serial.println(">> [FACTORY RESET] Robot configuration cleared. Restarting in brand-new Local Mode...");
  delay(500);
  ESP.restart();
  return true;
}

// ============================================================================
// 5. HARDWARE DRIVERS
// ============================================================================
bool initShieldFrequency(uint32_t freq) {
  if (!i2cBusInitialized) return false;

  Wire.beginTransmission(SHIELD_ADDR);
  Wire.write(((byte)(freq >> 24)) & (byte)0x0F);
  Wire.write((byte)(freq >> 16));
  Wire.write((byte)(freq >> 8));
  Wire.write((byte)freq);

  const uint8_t err = Wire.endTransmission();
  if (err != 0) {
    Serial.printf(">> [I2C] Motor shield frequency initialization failed (error %u).\n", err);
    return false;
  }
  return true;
}

bool sendRawPacket(uint8_t channel, uint8_t dir, float speed_percent) {
  if (!i2cBusInitialized || !motorShieldInitialized) return false;

  const uint16_t pwm_val = (uint16_t)(speed_percent * 100.0);
  Wire.beginTransmission(SHIELD_ADDR);
  Wire.write(channel | 0x10);
  Wire.write(dir);
  Wire.write((uint8_t)(pwm_val >> 8));
  Wire.write((uint8_t)(pwm_val & 0xFF));

  const uint8_t err = Wire.endTransmission();
  if (err != 0) {
    motorShieldInitialized = false;
    motorShieldFaultActive = true;
    ++motorShieldI2cErrorCount;

    // Fail safe: never replay the previous movement command after a bus fault.
    lastShieldMotorDirection = CMD_BRAKE;
    lastShieldMotorSpeed = 0.0f;
    manualMotorDir = CMD_STOP;
    manualControlLeaseActive = false;
    activeAutonomousMode = AUTO_NONE;
    currentMode = MODE_MANUAL;
    irrigationSequenceActive = false;
    irrigationSequenceSpraying = false;
    irrigationSequenceManual = false;
    irrigationZoneLatched = false;
    pumpState = false;
    digitalWrite(PUMP_RELAY_PIN, RELAY_OFF);

    Serial.printf(">> [I2C] Motor shield communication lost (error %u). Outputs stopped; automatic recovery scheduled. Total errors: %lu\n",
                  err, (unsigned long)motorShieldI2cErrorCount);
    return false;
  }
  return true;
}

void driveMotor(uint8_t dir, float speed_percent) {
  // Preserve the requested state even while the optional shield is absent.
  lastShieldMotorDirection = dir;
  lastShieldMotorSpeed = speed_percent;

  if (!motorShieldInitialized) return;

  if (sendRawPacket(MOTOR_A, dir, speed_percent)) {
    lastShieldKeepAlive = millis();
  }
}

void refreshMotorShieldKeepAlive() {
  if (!motorShieldInitialized ||
      millis() - lastShieldKeepAlive < SHIELD_KEEPALIVE_INTERVAL_MS) {
    return;
  }

  // Refresh only the connected drive channel. Do not use driveMotor()
  // here because this is a refresh, not a new motor-state change.
  if (sendRawPacket(MOTOR_A, lastShieldMotorDirection, lastShieldMotorSpeed)) {
    lastShieldKeepAlive = millis();
  }
}

void serviceMotorShieldRecovery() {
  if (!motorShieldFaultActive || motorShieldInitialized) return;

  const unsigned long now = millis();
  if (lastShieldRecoveryAttemptAt != 0 &&
      now - lastShieldRecoveryAttemptAt < SHIELD_RECOVERY_RETRY_MS) return;

  lastShieldRecoveryAttemptAt = now;
  ++motorShieldRecoveryAttempts;
  Serial.printf(">> [I2C] Motor shield recovery attempt %lu (PWM %lu Hz).\n",
                (unsigned long)motorShieldRecoveryAttempts,
                (unsigned long)MOTOR_PWM_FREQUENCY_HZ);

  // Reset the shield, validate the 1 kHz PWM setup twice, and finish braked.
  initializeMotorShield();
  if (motorShieldInitialized) {
    motorShieldFaultActive = false;
    lastShieldMotorDirection = CMD_BRAKE;
    lastShieldMotorSpeed = 0.0f;
    manualMotorDir = CMD_STOP;
    currentMode = MODE_MANUAL;
    activeAutonomousMode = AUTO_NONE;
    manualControlLeaseActive = false;
    Serial.println(">> [I2C] Motor shield recovered. Robot remains stopped; issue a new movement command.");
  } else {
    if (motorShieldRecoveryAttempts == 1) playAudioTrack(SFX_SYSTEM_ERROR);
    Serial.println(">> [I2C] Motor shield recovery failed. Will retry after cooldown.");
  }
}

void initializeMotorShield() {
  motorShieldInitialized = false;

  if (!i2cBusInitialized) {
    Serial.println(">> [I2C] Bus unavailable. Skipping motor shield initialization.");
    return;
  }

  digitalWrite(SHIELD_RST_PIN, LOW);
  delay(50);
  digitalWrite(SHIELD_RST_PIN, HIGH);
  delay(250);

  const bool firstInit = initShieldFrequency(MOTOR_PWM_FREQUENCY_HZ);
  delay(80);
  const bool secondInit = initShieldFrequency(MOTOR_PWM_FREQUENCY_HZ);

  if (!firstInit || !secondInit) {
    Serial.println(">> [I2C] Motor shield not detected. Continuing without motor control.");
    return;
  }

  motorShieldInitialized = true;
  lastShieldKeepAlive = millis();
  Serial.println(">> [I2C] Motor shield initialized successfully.");
  driveMotor(CMD_BRAKE, 0.0);
}
void resetMotorShield() {
  activeAutonomousMode = AUTO_NONE;
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  irrigationZoneLatched = false;
  currentMode = MODE_MANUAL;
  manualMotorDir = CMD_STOP;
  manualControlLeaseActive = false;
  initializeMotorShield();
  Serial.println(">> Motor shield reset and initialized.");
}

void handleResetShield() {
  setPump(false);
  resetMotorShield();
  sendControlResponse("shield_reset");
}

void writeServo(int pin, int angle) {
  int pulse_us = map(constrain(angle, 0, 180), 0, 180, 550, 2450);
  for (int i = 0; i < 15; i++) {
	digitalWrite(pin, HIGH);
	delayMicroseconds(pulse_us);
	digitalWrite(pin, LOW);
	delay(20);
    // Servo routines block the main loop; service the shield here as well
    // so long nozzle sweeps cannot exceed the keep-alive interval.
    refreshMotorShieldKeepAlive();
  }
}

void initializeAudio() {
  audioSerial.begin(9600, SERIAL_8N1, DFPLAYER_RX_PIN, DFPLAYER_TX_PIN);
  audioVolume = constrain(robotHardwarePreferences.getUChar("audio_vol", 25), 0, 30);
  if (audioPlayer.begin(audioSerial, true, true)) {
    audioAvailable = true;
    audioPlayer.volume(audioVolume);
    Serial.printf(">> DFPlayer Mini initialized. Saved volume: %u/30.\n", audioVolume);
  } else {
    audioAvailable = false;
    Serial.println(">> DFPlayer Mini not detected; robot will run without audio.");
  }
}

bool setAudioVolume(int requestedVolume) {
  if (requestedVolume < 0 || requestedVolume > 30) return false;
  audioVolume = (uint8_t)requestedVolume;
  if (robotHardwarePreferences.putUChar("audio_vol", audioVolume) == 0) return false;
  if (audioAvailable) audioPlayer.volume(audioVolume);
  Serial.printf(">> [AUDIO] Volume saved: %u/30.\n", audioVolume);
  return true;
}

void playAudioTrack(uint16_t trackNumber) {
  if (!audioAvailable || trackNumber == 0) return;
  // Idle/personality clips must never take ownership away from a selected song.
  if ((userMusicPlaybackActive || selectedMusicTrack != 0) &&
      trackNumber >= SFX_IDLE_1 && trackNumber <= SFX_IDLE_3) return;
  const bool isWarning = (trackNumber == SFX_OBSTACLE_DETECTED || trackNumber == SFX_WATER_LOW || trackNumber == SFX_BATTERY_LOW || trackNumber == SFX_SYSTEM_ERROR || trackNumber == SFX_EMERGENCY_STOP);
  const unsigned long now = millis();

  // Warnings can interrupt ordinary announcements. Briefly suppress routine
  // announcements afterward so they cannot immediately overwrite the warning.
  if (!isWarning && (int32_t)(warningAudioPriorityUntil - now) > 0) return;
  if (isWarning) warningAudioPriorityUntil = now + WARNING_AUDIO_PRIORITY_MS;

  audioPlayer.play(trackNumber); // All effect and music files are stored in the SD-card root.
}

void serviceObstacleAudioAlert(float distanceCm) {
  const bool detected = distanceCm < OBSTACLE_STOP_CM;
  const unsigned long now = millis();
  if (detected && !obstacleWasDetected) {
    playAudioTrack(SFX_OBSTACLE_DETECTED);
    lastObstacleAlertAt = now;
  } else if (detected && now - lastObstacleAlertAt >= OBSTACLE_AUDIO_COOLDOWN_MS) {
    playAudioTrack(SFX_OBSTACLE_DETECTED);
    lastObstacleAlertAt = now;
  } else if (!detected && obstacleWasDetected) {
    playAudioTrack(SFX_OBSTACLE_CLEARED);
  }
  obstacleWasDetected = detected;
}

void serviceBatteryWarnings() {
  if (!batteryVoltageValid) return;
  const unsigned long now = millis();

  if (batteryVoltage <= BATTERY_CRITICAL_V) {
    if (!criticalBatteryWarningActive ||
        now - lastBatteryWarningAt >= BATTERY_WARNING_REPEAT_MS) {
      playAudioTrack(SFX_BATTERY_LOW);
      lastBatteryWarningAt = now;
    }
    criticalBatteryWarningActive = true;
    lowBatteryWarningActive = true;

    // Keep automatic stopping disabled until the voltage sensor is calibrated
    // against a multimeter under load. The hardware BMS remains the final cutoff.
    if (BATTERY_CRITICAL_STOP_ENABLED &&
        currentMode == MODE_AUTONOMOUS) {
      irrigationSequenceActive = false;
      irrigationSequenceSpraying = false;
      setPump(false);
      driveMotor(CMD_BRAKE, 0.0);
      currentMode = MODE_MANUAL;
      activeAutonomousMode = AUTO_NONE;
      manualMotorDir = CMD_STOP;
      Serial.println(">> [SAFETY] Critical battery: autonomous operation stopped.");
    }
    return;
  }

  // Hold the critical state until voltage recovers above its clear threshold.
  if (criticalBatteryWarningActive) {
    if (batteryVoltage < BATTERY_CRITICAL_CLEAR_V) {
      lowBatteryWarningActive = true;
      return;
    }
    criticalBatteryWarningActive = false;
  }

  if (batteryVoltage <= BATTERY_LOW_WARNING_V) {
    if (!lowBatteryWarningActive ||
        now - lastBatteryWarningAt >= BATTERY_WARNING_REPEAT_MS) {
      playAudioTrack(SFX_BATTERY_LOW);
      lastBatteryWarningAt = now;
    }
    lowBatteryWarningActive = true;
  } else if (batteryVoltage >= BATTERY_LOW_CLEAR_V) {
    lowBatteryWarningActive = false;
  }
}

// The LED wiring is not yet positively identified (three-wire strip, shared
// MOSFET control). Keep this as conservative binary switching: do not apply
// PWM or an addressable-LED protocol until the strip/controller labels are known.
void setLedOutput(bool enabled) {
  if (ledOutputEnabled == enabled) return;
  ledOutputEnabled = enabled;
  digitalWrite(LED_MOSFET_PIN, enabled ? HIGH : LOW);
}

bool setLedEffect(const String& requestedEffect) {
  String effect = requestedEffect;
  effect.toLowerCase();
  LedEffectMode nextMode = LED_EFFECT_OFF;
  if (effect == "solid") nextMode = LED_EFFECT_SOLID;
  else if (effect == "pulse") nextMode = LED_EFFECT_PULSE;
  else if (effect == "flash") nextMode = LED_EFFECT_FLASH;
  else if (effect != "off") return false;

  if (emergencyStopLatched && nextMode != LED_EFFECT_OFF) return false;
  ledManualOverride = true;
  ledEffectMode = nextMode;
  ledEffectStartedAt = millis();
  setLedOutput(nextMode == LED_EFFECT_SOLID ||
               nextMode == LED_EFFECT_PULSE ||
               nextMode == LED_EFFECT_FLASH);
  return true;
}

bool setMusicTrack(int track) {
  if (track < 0 || track > MUSIC_TRACK_COUNT) return false;
  if (track > 0 && !audioAvailable) return false;
  selectedMusicTrack = (uint8_t)track;
  userMusicPlaybackActive = track > 0;
  if (track == 0) {
    // No Music is a silent stop command. Never replace a stopped song with an SFX.
    if (audioAvailable) audioPlayer.stop();
    return true;
  }
  if (!audioAvailable) return false;

  // App music IDs 1-10 map to root files 0024-0033.
  // Startup is 0001; idle clips are 0008-0010; other effects occupy 0002-0022.
  playAudioTrack((uint16_t)(MUSIC_ROOT_FIRST_FILE + track - 1));
  return true;
}

void requestIdleGatorLedPulse() {
  // LEDs are reserved exclusively for the baby-alligator idle sound.
  idleGatorLedPulseActive = true;
  idleGatorLedPulseStartedAt = millis();
}

void serviceConnectionAudioEvents() {
  if (bleConnectedAudioPending) { bleConnectedAudioPending=false; playAudioTrack(SFX_APP_CONNECTED); }
  if (bleDisconnectedAudioPending) { bleDisconnectedAudioPending=false; playAudioTrack(SFX_APP_DISCONNECTED); }
}

void serviceWaterLevelAudioWarning() {
  if (!waterSensorValid) return;
  if (waterLevelPercent <= 20.0f && !waterLowAudioWarningActive) {
    waterLowAudioWarningActive=true; playAudioTrack(SFX_WATER_LOW);
  } else if (waterLevelPercent >= 25.0f && waterLowAudioWarningActive) {
    waterLowAudioWarningActive=false; // Recovery is silent; 0008-0010 are reserved for idle clips.
  }
}

void serviceVictoryAudio() {
  if (victoryAudioPending && (int32_t)(millis()-victoryAudioDueAt)>=0) {
    victoryAudioPending=false; playAudioTrack(SFX_VICTORY);
  }
}

void serviceAudioAnnouncements() {
  const unsigned long now = millis();

  // A user-selected song owns the audio channel, including over delayed
  // startup/readiness and idle/personality announcements.
  if (userMusicPlaybackActive || selectedMusicTrack != 0) {
    idleSoundStartedAt = 0;
    idleSoundIntervalMs = 0;
    readyAnnouncementPending = false; // Suppress, rather than defer, the one-time ready cue.
    return;
  }

  // Give the startup cue time to finish before announcing readiness.
  if (readyAnnouncementPending && now - startupAnnouncementAt >= 6000UL &&
      (int32_t)(warningAudioPriorityUntil - now) <= 0) {
    readyAnnouncementPending = false;
    playAudioTrack(SFX_READY);
    Serial.println(">> [AUDIO] Ready announcement triggered.");
  }

  const bool moving = !irrigationSequenceActive &&
      (manualMotorDir == CMD_CW || manualMotorDir == CMD_CCW ||
       (currentMode == MODE_AUTONOMOUS && activeAutonomousMode != AUTO_NONE));
  const bool irrigatingAutonomously =
      currentMode == MODE_AUTONOMOUS && irrigationSequenceActive;

  if (moving && !wasRobotMoving &&
      now - lastPersonalitySoundAt >= MOVEMENT_SOUND_COOLDOWN_MS) {
    playAudioTrack((uint16_t)random(SFX_IDLE_1, SFX_IDLE_3 + 1));
    lastPersonalitySoundAt = now;
  }
  wasRobotMoving = moving;

  if (irrigatingAutonomously && !wasAutonomousIrrigating) {
    playAudioTrack((uint16_t)random(SFX_IDLE_1, SFX_IDLE_3 + 1));
    lastPersonalitySoundAt = now;
  } else if (irrigatingAutonomously &&
             now - lastPersonalitySoundAt >= IRRIGATION_CHATTER_INTERVAL_MS) {
    playAudioTrack((uint16_t)random(SFX_IDLE_1, SFX_IDLE_3 + 1));
    lastPersonalitySoundAt = now;
  }
  wasAutonomousIrrigating = irrigatingAutonomously;

  const bool idle = currentMode == MODE_MANUAL && !irrigationSequenceActive &&
      manualMotorDir != CMD_CW && manualMotorDir != CMD_CCW &&
      !pumpState && !nozzleSweepActive && !manualTerrainModeActive &&
      !emergencyStopLatched;
  if (!idle) {
    idleSoundStartedAt = 0;
    idleSoundIntervalMs = 0;
  } else {
    // Choose a fresh idle interval each time the robot settles into idle and
    // after every quip. Arduino-ESP32 random() is backed by the ESP32 RNG.
    if (idleSoundStartedAt == 0) {
      idleSoundStartedAt = now;
      idleSoundIntervalMs = (unsigned long)random(
        (long)IDLE_SOUND_MIN_INTERVAL_MS,
        (long)IDLE_SOUND_MAX_INTERVAL_MS + 1L
      );
    }

    if (idleSoundIntervalMs > 0 &&
        now - idleSoundStartedAt >= idleSoundIntervalMs) {
      playAudioTrack((uint16_t)random(SFX_IDLE_1, SFX_IDLE_3 + 1));
      requestIdleGatorLedPulse(); // One brief flash synchronized with the baby-gator squeak.
      lastPersonalitySoundAt = now;
      idleSoundStartedAt = now;
      idleSoundIntervalMs = (unsigned long)random(
        (long)IDLE_SOUND_MIN_INTERVAL_MS,
        (long)IDLE_SOUND_MAX_INTERVAL_MS + 1L
      );
    }
  }
}

void serviceLedIndications() {
  const unsigned long now = millis();

  if (ledManualOverride) {
    switch (ledEffectMode) {
      case LED_EFFECT_OFF:
        setLedOutput(false);
        break;
      case LED_EFFECT_SOLID:
        setLedOutput(true);
        break;
      case LED_EFFECT_PULSE:
        setLedOutput(((now - ledEffectStartedAt) % 2000UL) < 1000UL);
        break;
      case LED_EFFECT_FLASH:
        setLedOutput(((now - ledEffectStartedAt) % 400UL) < 200UL);
        break;
    }
    return;
  }

  // No connection/status/warning blink patterns. The only automatic LED
  // indication is a short pulse requested by the baby-alligator idle sound.

  if (idleGatorLedPulseActive) {
    if (now - idleGatorLedPulseStartedAt < IDLE_GATOR_LED_PULSE_MS) {
      setLedOutput(true);
      return;
    }
    idleGatorLedPulseActive = false;
  }
  setLedOutput(false);
}

void readBatteryVoltage() {
  const unsigned long now = millis();
  if (now - lastBatteryRead < BATTERY_SAMPLE_INTERVAL_MS) return;
  lastBatteryRead = now;

  const uint32_t sampleMilliVolts = analogReadMilliVolts(BATTERY_ADC_PIN);
  // Ignore invalid ADC samples instead of allowing a single glitch to drag
  // the rolling average down or falsely indicate a depleted battery.
  if (sampleMilliVolts == 0 || sampleMilliVolts > 3300) return;

  if (batteryVoltageSampleCount == BATTERY_AVERAGE_SAMPLE_COUNT) {
    batteryVoltageSampleTotal -= batteryVoltageSamples[batteryVoltageSampleIndex];
  } else {
    ++batteryVoltageSampleCount;
  }

  batteryVoltageSamples[batteryVoltageSampleIndex] = (uint16_t)sampleMilliVolts;
  batteryVoltageSampleTotal += sampleMilliVolts;
  batteryVoltageSampleIndex =
    (batteryVoltageSampleIndex + 1) % BATTERY_AVERAGE_SAMPLE_COUNT;

  // Wait for a complete 20-sample / ~2-second window before publishing voltage.
  if (batteryVoltageSampleCount < BATTERY_AVERAGE_SAMPLE_COUNT) return;

  const float adcVoltage =
    (batteryVoltageSampleTotal / (float)BATTERY_AVERAGE_SAMPLE_COUNT) / 1000.0f;
  if (adcVoltage < 0.05f || adcVoltage > 3.30f) {
    batteryVoltageValid = false;
    return;
  }

  batteryVoltage = adcVoltage * BATTERY_DIVIDER_RATIO;
  batteryVoltageValid = true;
  serviceBatteryWarnings();
}

void setPump(bool enable) {
  if (enable && emergencyStopLatched) enable = false;
  const bool startingSpray = enable && !pumpState;
  pumpState = enable;
  digitalWrite(PUMP_RELAY_PIN, enable ? RELAY_ON : RELAY_OFF);
  if (startingSpray) playAudioTrack(SFX_WATER_SPRAY);
}

void triggerEmergencyStop(const char* source) {
  emergencyStopLatched = true;
  manualControlLeaseActive = false;
  manualTerrainModeActive = false;
  nozzleSweepActive = false;
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  irrigationSequenceManual = false;
  irrigationZoneLatched = false;
  currentMode = MODE_MANUAL;
  activeAutonomousMode = AUTO_NONE;
  manualMotorDir = CMD_STOP;
  setPump(false);
  driveMotor(CMD_BRAKE, 0.0);
  writeServo(STEER_SERVO_PIN, STEER_CENTER);
  writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
  ledManualOverride = true;
  ledEffectMode = LED_EFFECT_OFF;
  setLedOutput(false);
  if (audioAvailable) audioPlayer.stop();
  selectedMusicTrack = 0;
   userMusicPlaybackActive = false;
  playAudioTrack(SFX_EMERGENCY_STOP);
  Serial.printf(">> [EMERGENCY STOP] Latched by %s. Explicit reset required.\n", source);
}

bool resetEmergencyStop() {
  if (!emergencyStopLatched) return false;
  setPump(false);
  driveMotor(CMD_BRAKE, 0.0);
  manualMotorDir = CMD_STOP;
  currentMode = MODE_MANUAL;
  activeAutonomousMode = AUTO_NONE;
  manualControlLeaseActive = false;
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  emergencyStopLatched = false;
  ledManualOverride = false;
  ledEffectMode = LED_EFFECT_OFF;
  setLedOutput(true);
  Serial.println(">> [SAFETY] Emergency stop reset. Robot remains stopped; start commands required.");
  return true;
}

void refreshManualControlLease() {
  lastManualControlRefresh = millis();
  manualControlLeaseActive = true;
}

void markBleCommandRejected(int code) {
  if (bleCommandExecution && code >= 400) bleCommandRejected = true;
}

void sendControlResponse(const char* command) {
  // Command handlers report success through their side effects. The BLE
  // dispatcher publishes the matching command acknowledgement after return.
  (void)command;
}

void setManualMotorDirection(uint8_t direction, const char* command) {
  if (emergencyStopLatched) {
    markBleCommandRejected(423);
    return;
  }
  if (currentMode == MODE_AUTONOMOUS) {
    irrigationSequenceActive = false;
    irrigationSequenceSpraying = false;
    irrigationZoneLatched = false;
    setPump(false);
  }
  currentMode = MODE_MANUAL;
  activeAutonomousMode = AUTO_NONE;
  manualMotorDir = direction;
  driveMotor(direction, FULL_POWER);
  refreshManualControlLease();
  sendControlResponse(command);
}

void handleForward() {
  setManualMotorDirection(CMD_CW, "forward");
}

void handleReverse() {
  setManualMotorDirection(CMD_CCW, "reverse");
}

void handleSteerLeft() {
  if (currentMode == MODE_AUTONOMOUS) {
    markBleCommandRejected(409);
    return;
  }
  manualTerrainModeActive = false;
  writeServo(STEER_SERVO_PIN, STEER_LEFT);
  sendControlResponse("steer_left");
}

void handleSteerRight() {
  if (currentMode == MODE_AUTONOMOUS) {
    markBleCommandRejected(409);
    return;
  }
  manualTerrainModeActive = false;
  writeServo(STEER_SERVO_PIN, STEER_RIGHT);
  sendControlResponse("steer_right");
}

void handleSteerCenter() {
  if (currentMode == MODE_AUTONOMOUS) {
    markBleCommandRejected(409);
    return;
  }
  manualTerrainModeActive = false;
  writeServo(STEER_SERVO_PIN, STEER_CENTER);
  sendControlResponse("steer_center");
}

void handleNozzleSweep() {
  handleFullNozzleSweep();
}

void configureManualNozzleSweep(int minimumAngle, int maximumAngle) {
  if (irrigationSequenceActive) {
    irrigationSequenceActive = false;
    irrigationSequenceSpraying = false;
    irrigationSequenceManual = false;
  }
  // Nozzle sweep is independent: preserve the operator's current drive and pump commands.
  nozzleSweepMinimumAngle = minimumAngle;
  nozzleSweepMaximumAngle = maximumAngle;
  nozzleSweepAngle = minimumAngle;
  nozzleSweepDirection = 1;
  lastNozzleSweepStep = 0;
  nozzleSweepActive = true;
  if (currentMode != MODE_AUTONOMOUS) refreshManualControlLease();
}

void startManualNozzleSweep(int minimumAngle, int maximumAngle, const char* action) {
  if (currentMode == MODE_AUTONOMOUS && activeAutonomousMode != AUTO_TERRAIN) {
    markBleCommandRejected(409);
    return;
  }
  configureManualNozzleSweep(minimumAngle, maximumAngle);
  sendControlResponse(action);
}

void handleLeftNozzleSweep() {
  startManualNozzleSweep(NOZZLE_MIN_SWEEP, NOZZLE_LEFT_SECTOR_MAX, "nozzle_left_sweep_started");
}
void handleBackNozzleSweep() {
  startManualNozzleSweep(NOZZLE_LEFT_SECTOR_MAX, NOZZLE_RIGHT_SECTOR_MIN, "nozzle_back_sweep_started");
}
void handleRightNozzleSweep() {
  startManualNozzleSweep(NOZZLE_RIGHT_SECTOR_MIN, NOZZLE_MAX_SWEEP, "nozzle_right_sweep_started");
}
void handleFullNozzleSweep() {
  startManualNozzleSweep(NOZZLE_MIN_SWEEP, NOZZLE_MAX_SWEEP, "nozzle_full_sweep_started");
}
void handleNozzleSweepStop() {
  if (currentMode == MODE_AUTONOMOUS && activeAutonomousMode != AUTO_TERRAIN) {
    markBleCommandRejected(409);
    return;
  }
  nozzleSweepActive = false;
  writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
  sendControlResponse("nozzle_sweep_stopped");
}

void handleIrrigationStart() {
  if (currentMode == MODE_AUTONOMOUS || irrigationSequenceActive) {
    markBleCommandRejected(409);
    return;
  }
  if (irrigationLeftSeconds == 0 && irrigationBackSeconds == 0 && irrigationRightSeconds == 0) {
    markBleCommandRejected(400);
    return;
  }
  nozzleSweepActive = false;
  manualMotorDir = CMD_STOP;
  driveMotor(CMD_BRAKE, 0.0);
  currentMode = MODE_MANUAL;
  activeAutonomousMode = AUTO_NONE;
  refreshManualControlLease();
  startIrrigationSequence(true);
  sendControlResponse("manual_irrigation_started");
}

void handleIrrigationStop() {
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  irrigationSequenceManual = false;
  setPump(false);
  manualControlLeaseActive = false;
  writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
  sendControlResponse("manual_irrigation_stopped");
}

void handleStop() {
  manualTerrainModeActive = false;
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  nozzleSweepActive = false;
  currentMode = MODE_MANUAL;
  activeAutonomousMode = AUTO_NONE;
  manualMotorDir = CMD_STOP;
  manualControlLeaseActive = false;
  driveMotor(CMD_BRAKE, 0.0);
  setPump(false);
  writeServo(STEER_SERVO_PIN, STEER_CENTER);
  writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
  sendControlResponse("stop");
}

void handleAutonomousStart() {
  if (emergencyStopLatched) {
    markBleCommandRejected(423);
    return;
  }
  manualTerrainModeActive = false;
  nozzleSweepActive = false;
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  irrigationZoneLatched = false;
  // Cancel any manual-control lease and start the existing autonomous loop.
  manualMotorDir = CMD_STOP;
  manualControlLeaseActive = false;
  driveMotor(CMD_BRAKE, 0.0);
  setPump(false);
  writeServo(STEER_SERVO_PIN, STEER_CENTER);
  writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
  currentMode = MODE_AUTONOMOUS;
  activeAutonomousMode = AUTO_GENERIC;
  playAudioTrack(SFX_AUTONOMOUS_START);
  sendControlResponse("autonomous_start");
  Serial.println(">> [MODE] AUTONOMOUS ENGAGED over Wi-Fi API");
}

void handleAutonomousStop() {
  nozzleSweepActive = false;
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  irrigationZoneLatched = false;
  currentMode = MODE_MANUAL;
  activeAutonomousMode = AUTO_NONE;
  manualMotorDir = CMD_STOP;
  manualControlLeaseActive = false;
  driveMotor(CMD_BRAKE, 0.0);
  setPump(false);
  writeServo(STEER_SERVO_PIN, STEER_CENTER);
  writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
  playAudioTrack(SFX_AUTONOMOUS_STOP);
  sendControlResponse("autonomous_stop");
  Serial.println(">> [MODE] AUTONOMOUS STOPPED over Wi-Fi API");
}

void handlePathwayStart() {
  if (emergencyStopLatched) {
    markBleCommandRejected(423);
    return;
  }
  handleAutonomousStart();
  activeAutonomousMode = AUTO_PATHWAY;
  Serial.println(">> [PATHWAY] Line-following mode selected.");
}

void handlePathwayStop() {
  // A stale Pathway screen must never stop a different autonomous mode.
  if (currentMode != MODE_AUTONOMOUS || activeAutonomousMode != AUTO_PATHWAY) {
    markBleCommandRejected(409);
    return;
  }
  handleAutonomousStop();
  playAudioTrack(SFX_NAVIGATION_COMPLETE);
  Serial.println(">> [PATHWAY] Line-following mode stopped.");
}

void handleTerrainStart() {
  if (emergencyStopLatched) {
    markBleCommandRejected(423);
    return;
  }
  handleAutonomousStart();
  activeAutonomousMode = AUTO_TERRAIN;
  terrainBias = 0;
  terrainPatternIndex = 0;
  lastTerrainSteeringStep = 0;
  driveMotor(CMD_CW, FULL_POWER);
  Serial.println(">> [TERRAIN] Twist movement started.");
}

void setTerrainBias(int bias, const char* response) {
  if (currentMode != MODE_AUTONOMOUS || activeAutonomousMode != AUTO_TERRAIN) {
    markBleCommandRejected(409);
    return;
  }
  terrainBias = constrain(bias, -1, 1);
  sendControlResponse(response);
}

void handleTerrainBiasLeft() { setTerrainBias(-1, "terrain_bias_left"); }
void handleTerrainBiasRight() { setTerrainBias(1, "terrain_bias_right"); }
void handleTerrainBiasCenter() { setTerrainBias(0, "terrain_bias_center"); }

void handleTerrainStop() {
  // Keep mode-specific stop commands scoped to the mode they own.
  if (currentMode != MODE_AUTONOMOUS || activeAutonomousMode != AUTO_TERRAIN) {
    markBleCommandRejected(409);
    return;
  }
  handleAutonomousStop();
  Serial.println(">> [TERRAIN] Twist movement stopped.");
}

// Manual Terrain Mode is independent of autonomous terrain navigation.
// It only oscillates the steering servo; propulsion remains user-controlled.
void handleManualTerrainStart() {
  if (currentMode == MODE_AUTONOMOUS) {
    markBleCommandRejected(409);
    return;
  }
  manualTerrainModeActive = true;
  refreshManualControlLease();
  manualTerrainSteeringAngle = STEER_LEFT;
  lastManualTerrainSteeringStep = 0;
  currentMode = MODE_MANUAL;
  activeAutonomousMode = AUTO_NONE;
  writeServo(STEER_SERVO_PIN, manualTerrainSteeringAngle);
  sendControlResponse("manual_terrain_started");
  Serial.println(">> [MANUAL TERRAIN] Steering oscillation started; propulsion remains manual.");
}

void handleManualTerrainStop() {
  if (currentMode == MODE_AUTONOMOUS) {
    markBleCommandRejected(409);
    return;
  }
  manualTerrainModeActive = false;
  writeServo(STEER_SERVO_PIN, STEER_CENTER);
  sendControlResponse("manual_terrain_stopped");
  Serial.println(">> [MANUAL TERRAIN] Steering oscillation stopped and centered.");
}

void serviceManualTerrainMode() {
  if (!manualTerrainModeActive || currentMode != MODE_MANUAL) return;
  if (millis() - lastManualTerrainSteeringStep < TERRAIN_STEERING_INTERVAL_MS) return;
  lastManualTerrainSteeringStep = millis();
  manualTerrainSteeringAngle = manualTerrainSteeringAngle == STEER_LEFT ? STEER_RIGHT : STEER_LEFT;
  writeServo(STEER_SERVO_PIN, manualTerrainSteeringAngle);
}

void runTerrainStep() {
  if (millis() - lastTerrainSteeringStep < TERRAIN_STEERING_INTERVAL_MS) return;
  lastTerrainSteeringStep = millis();

  const int baseAngle = TERRAIN_STEERING_PATTERN[terrainPatternIndex];
  const int biasedAngle = constrain(
      baseAngle + (terrainBias * TERRAIN_BIAS_OFFSET_DEGREES),
      STEER_LEFT,
      STEER_RIGHT);
  writeServo(STEER_SERVO_PIN, biasedAngle);
  terrainPatternIndex = (terrainPatternIndex + 1) % 4;
}

void handlePumpOn() {
  if (emergencyStopLatched) {
    markBleCommandRejected(423);
    return;
  }

  // Terrain Mode deliberately allows operator-controlled watering while its
  // propulsion/steering sequence continues. Other autonomous modes retain
  // their irrigation-profile ownership and reject manual pump activation.
  if (currentMode == MODE_AUTONOMOUS && activeAutonomousMode != AUTO_TERRAIN) {
    markBleCommandRejected(409);
    return;
  }

  if (currentMode != MODE_AUTONOMOUS) {
    currentMode = MODE_MANUAL;
    activeAutonomousMode = AUTO_NONE;
    refreshManualControlLease();
  }
  setPump(true);
  sendControlResponse("pump_on");
}

void handlePumpOff() {
  setPump(false);
  if (manualMotorDir == CMD_CW || manualMotorDir == CMD_CCW) {
	refreshManualControlLease();
  } else {
	manualControlLeaseActive = false;
  }
  sendControlResponse("pump_off");
}

void handleHeartbeat() {
  // BLE actions are event-driven and do not need heartbeats. Remote manual
  // control uses heartbeats as a phone-session lease; autonomous work never does.
  if (currentMode == MODE_MANUAL && manualControlViaMqtt)
    refreshManualControlLease();
  sendControlResponse("heartbeat");
}


// ============================================================================
// MQTT COMMAND DISPATCHER
// The MQTT callback only enqueues payloads. All parsing and hardware actions
// happen here from loop(), preserving the ESP32 as the final safety authority.
// Initial remote command set is intentionally conservative.
static const uint8_t MQTT_RECENT_COMMAND_CAPACITY = 12;
static const unsigned long MQTT_MAX_MOVEMENT_TTL_MS = 5000;
static const unsigned long MQTT_MAX_STOP_TTL_MS = 10000;
String mqttRecentCommandIds[MQTT_RECENT_COMMAND_CAPACITY];
uint8_t mqttRecentCommandCursor = 0;
bool mqttClockSyncRequested = false;

bool mqttCommandWasProcessed(const String& commandId) {
  for (uint8_t i = 0; i < MQTT_RECENT_COMMAND_CAPACITY; ++i) {
    if (mqttRecentCommandIds[i] == commandId) return true;
  }
  return false;
}

void rememberMqttCommand(const String& commandId) {
  mqttRecentCommandIds[mqttRecentCommandCursor] = commandId;
  mqttRecentCommandCursor = (mqttRecentCommandCursor + 1) % MQTT_RECENT_COMMAND_CAPACITY;
}

void publishMqttCommandAck(const String& commandId, const char* status,
                           const char* code, const char* message) {
  if (!mqttManager.connected()) return;
  StaticJsonDocument<384> ack;
  ack["version"] = 1;
  ack["commandId"] = commandId;
  ack["status"] = status;
  ack["code"] = code;
  ack["message"] = message;
  ack["musicTrack"] = selectedMusicTrack;
  ack["musicFileNumber"] = selectedMusicTrack == 0 ? 0 :
      (MUSIC_ROOT_FIRST_FILE + selectedMusicTrack - 1);
  ack["timestamp"] = (uint32_t)time(nullptr);
  String output;
  serializeJson(ack, output);
  mqttManager.publishAck(output);
}

void serviceMqttCommands() {
  String raw;
  if (!mqttManager.takeCommand(raw)) return;

  StaticJsonDocument<768> document;
  const DeserializationError parseError = deserializeJson(document, raw);
  if (parseError || !document.is<JsonObject>()) {
    publishMqttCommandAck("", "rejected", "INVALID_JSON", "Command JSON is invalid");
    return;
  }

  const int version = document["version"] | 0;
  const String commandId = document["commandId"] | "";
  const String command = document["command"] | "";
  const uint64_t issuedAtMs = document["issuedAtMs"] | 0ULL;
  const uint32_t ttlMs = document["ttlMs"] | 0;

  if (version != 1 || commandId.length() < 8 || commandId.length() > 64 || command.length() == 0) {
    publishMqttCommandAck(commandId, "rejected", "INVALID_ENVELOPE", "Command envelope is invalid");
    return;
  }
  if (mqttCommandWasProcessed(commandId)) {
    publishMqttCommandAck(commandId, "duplicate", "DUPLICATE_ID", "Command ID was already processed");
    return;
  }
  const time_t nowEpoch = time(nullptr);
  if (nowEpoch < 1700000000) {
    publishMqttCommandAck(commandId, "rejected", "CLOCK_UNSYNCED", "Robot clock is not synchronized");
    return;
  }

  const bool ledOffCommand = command == "led_output" &&
      !document["payload"]["enabled"].as<bool>();
  const bool isStop = command == "stop" || command == "pump_off" || ledOffCommand ||
      command == "autonomous_stop" || command == "pathway_stop" ||
      command == "terrain_stop" || command == "irrigation_stop" ||
      command == "nozzle_sweep_stop" || command == "manual_terrain_stop";
  const uint32_t maxTtl = isStop ? MQTT_MAX_STOP_TTL_MS : MQTT_MAX_MOVEMENT_TTL_MS;
  struct timeval commandTime;
  gettimeofday(&commandTime, nullptr);
  const uint64_t nowEpochMs = (uint64_t)commandTime.tv_sec * 1000ULL +
      (uint64_t)commandTime.tv_usec / 1000ULL;
  if (issuedAtMs == 0 || ttlMs == 0 || ttlMs > maxTtl ||
      nowEpochMs < issuedAtMs || nowEpochMs - issuedAtMs > ttlMs) {
    rememberMqttCommand(commandId);
    publishMqttCommandAck(commandId, "expired", "COMMAND_EXPIRED", "Command has expired or has an invalid lifetime");
    return;
  }

  rememberMqttCommand(commandId);
  if (command == "autonomous_start" || command == "autonomous_stop" ||
      command == "pathway_start" || command == "pathway_stop" ||
      command == "terrain_start" || command == "terrain_stop") {
    manualControlViaMqtt = false;
  } else if (command != "heartbeat" && command != "irrigation_profile" &&
             command != "robot_config" && command != "audio_volume" &&
             command != "led_output" && command != "music_track" &&
             command != "led_effect") {
    manualControlViaMqtt = true;
  }

  if (command == "factory_reset") {
    publishMqttCommandAck(commandId, "accepted", "FACTORY_RESET", "Factory reset accepted; robot is restarting");
    delay(300);
    performFactoryReset();
    return;
  }
  if (command == "switch_local" || command == "switch_remote") {
    if (command == "switch_remote" && !savedWifiCredentialsAvailable) {
      publishMqttCommandAck(commandId, "rejected", "WIFI_NOT_CONFIGURED", "Save Wi-Fi credentials before switching to Remote Mode");
      return;
    }
    if (command == "switch_local") {
      // Prefer a live BLE session for continued manual control. If none is
      // connected, stop manual outputs before Wi-Fi is powered down.
      if (!bleClientConnected && currentMode == MODE_MANUAL) {
        manualMotorDir = CMD_STOP;
        manualControlLeaseActive = false;
        manualTerrainModeActive = false;
        irrigationSequenceActive = false;
        irrigationSequenceSpraying = false;
        irrigationSequenceManual = false;
        setPump(false);
        driveMotor(CMD_BRAKE, 0.0);
      }
      manualControlViaMqtt = false;
    }
    publishMqttCommandAck(commandId, "accepted", "MODE_SWITCHING", "Switching connection mode");
    requestOperatingMode(command == "switch_remote" ? ROBOT_MODE_REMOTE : ROBOT_MODE_LOCAL);
    return;
  }

  // Match BLE's safety gate and reuse the same hardware handlers.
  if (emergencyStopLatched && command != "stop" && command != "pump_off" &&
      command != "led_output") {
    publishMqttCommandAck(commandId, "rejected", "ESTOP_LATCHED", "Emergency stop is latched");
    return;
  }

  bool supported = true;
  bleCommandRejected = false;
  bleCommandExecution = true;
  if (command == "robot_config") {
    JsonObjectConst payload = document["payload"].as<JsonObjectConst>();
    const int sl = payload["steeringLeft"] | -1;
    const int sc = payload["steeringCenter"] | -1;
    const int sr = payload["steeringRight"] | -1;
    const int nmin = payload["nozzleMinimum"] | -1;
    const int nc = payload["nozzleCenter"] | -1;
    const int nmax = payload["nozzleMaximum"] | -1;
    const int nl = payload["nozzleLeftSectorMaximum"] | -1;
    const int nr = payload["nozzleRightSectorMinimum"] | -1;
    if (currentMode == MODE_AUTONOMOUS || irrigationSequenceActive || nozzleSweepActive ||
        manualTerrainModeActive || manualMotorDir != CMD_STOP || pumpState ||
        !isRobotHardwareConfigurationValid(sl, sc, sr, nmin, nc, nmax, nl, nr)) {
      bleCommandExecution = false;
      publishMqttCommandAck(commandId, "rejected", "INVALID_ROBOT_CONFIG",
          "Configuration is invalid or a motion/irrigation task is active");
      return;
    }
    if (!saveRobotHardwareConfiguration(sl, sc, sr, nmin, nc, nmax, nl, nr)) {
      bleCommandExecution = false;
      publishMqttCommandAck(commandId, "rejected", "CONFIG_SAVE_FAILED",
          "Could not persist robot configuration");
      return;
    }
  } else if (command == "audio_volume") {
    JsonObjectConst payload = document["payload"].as<JsonObjectConst>();
    const int requestedVolume = payload["volume"] | -1;
    if (!setAudioVolume(requestedVolume)) {
      bleCommandExecution = false;
      publishMqttCommandAck(commandId, "rejected", "INVALID_AUDIO_VOLUME", "Volume must be 0-30 and could not be saved");
      return;
    }
  } else if (command == "led_output") {
    JsonObjectConst payload = document["payload"].as<JsonObjectConst>();
    const bool enabled = payload["enabled"] | false;
    if (enabled && emergencyStopLatched) {
      bleCommandExecution = false;
      publishMqttCommandAck(commandId, "rejected", "ESTOP_LATCHED", "LEDs cannot be enabled while emergency stop is latched");
      return;
    }
    ledManualOverride = true;
    ledEffectMode = enabled ? LED_EFFECT_SOLID : LED_EFFECT_OFF;
    ledEffectStartedAt = millis();
    setLedOutput(enabled);
  } else if (command == "led_effect") {
    JsonObjectConst payload = document["payload"].as<JsonObjectConst>();
    const String effect = payload["effect"] | "off";
    if (!setLedEffect(effect)) {
      bleCommandExecution = false;
      publishMqttCommandAck(commandId, "rejected", "LED_EFFECT_REJECTED", "LED effect is invalid or blocked by emergency stop");
      return;
    }
  } else if (command == "music_track") {
    JsonObjectConst payload = document["payload"].as<JsonObjectConst>();
    const int track = payload["track"] | -1;
    if (!setMusicTrack(track)) {
      bleCommandExecution = false;
      publishMqttCommandAck(commandId, "rejected", "MUSIC_TRACK_UNAVAILABLE", "Select No Music or a valid track; verify the DFPlayer and root microSD files 0024-0033");
      return;
    }
  } else if (command == "irrigation_profile") {
    JsonObjectConst payload = document["payload"].as<JsonObjectConst>();
    const int left = payload["left"] | -1;
    const int back = payload["back"] | -1;
    const int right = payload["right"] | -1;
    const int repeat = payload["repeat"] | -1;
    if (currentMode == MODE_AUTONOMOUS || irrigationSequenceActive ||
        left < 0 || left > 60 || back < 0 || back > 60 ||
        right < 0 || right > 60 || repeat < 1 || repeat > 20 ||
        (left == 0 && back == 0 && right == 0)) {
      bleCommandExecution = false;
      publishMqttCommandAck(commandId, "rejected", "INVALID_PROFILE",
          "Profile values are invalid or irrigation is currently active");
      return;
    }
    irrigationLeftSeconds = left;
    irrigationBackSeconds = back;
    irrigationRightSeconds = right;
    irrigationRepeatCount = repeat;
  } else if (command == "forward") {
    setManualMotorDirection(CMD_CW, "forward");
  } else if (command == "reverse") {
    setManualMotorDirection(CMD_CCW, "reverse");
  } else if (command == "stop") {
    handleStop();
  } else if (command == "pump_on") {
    handlePumpOn();
  } else if (command == "pump_off") {
    handlePumpOff();
  } else if (command == "heartbeat") {
    handleHeartbeat();
  } else if (command == "steer_left") {
    handleSteerLeft();
  } else if (command == "steer_right") {
    handleSteerRight();
  } else if (command == "steer_center") {
    handleSteerCenter();
  } else if (command == "nozzle_sweep" || command == "nozzle_sweep_full") {
    handleFullNozzleSweep();
  } else if (command == "nozzle_sweep_left") {
    handleLeftNozzleSweep();
  } else if (command == "nozzle_sweep_back") {
    handleBackNozzleSweep();
  } else if (command == "nozzle_sweep_right") {
    handleRightNozzleSweep();
  } else if (command == "nozzle_sweep_stop") {
    handleNozzleSweepStop();
  } else if (command == "irrigation_start") {
    handleIrrigationStart();
  } else if (command == "irrigation_stop") {
    handleIrrigationStop();
  } else if (command == "autonomous_start") {
    handleAutonomousStart();
  } else if (command == "autonomous_stop") {
    handleAutonomousStop();
  } else if (command == "pathway_start") {
    handlePathwayStart();
  } else if (command == "pathway_stop") {
    handlePathwayStop();
  } else if (command == "terrain_start") {
    handleTerrainStart();
  } else if (command == "terrain_bias_left") {
    handleTerrainBiasLeft();
  } else if (command == "terrain_bias_right") {
    handleTerrainBiasRight();
  } else if (command == "terrain_bias_center") {
    handleTerrainBiasCenter();
  } else if (command == "terrain_stop") {
    handleTerrainStop();
  } else if (command == "manual_terrain_start") {
    handleManualTerrainStart();
  } else if (command == "manual_terrain_stop") {
    handleManualTerrainStop();
  } else if (command == "reset_shield") {
    handleResetShield();
  } else {
    supported = false;
  }

  bleCommandExecution = false;
  if (!supported) {
    publishMqttCommandAck(commandId, "rejected", "UNSUPPORTED_COMMAND", "Command is not enabled for remote execution yet");
  } else if (bleCommandRejected) {
    publishMqttCommandAck(commandId, "rejected", "COMMAND_REJECTED", "Robot safety or operating-state checks rejected the command");
  } else {
    publishMqttCommandAck(commandId, "executed", "OK", "Command accepted by robot");
  }
}

void stopManualOutputsForLinkLoss(const char* source) {
  if (currentMode != MODE_MANUAL) return;
  manualMotorDir = CMD_STOP;
  manualControlLeaseActive = false;
  manualTerrainModeActive = false;
  nozzleSweepActive = false;
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  irrigationSequenceManual = false;
  driveMotor(CMD_BRAKE, 0.0);
  setPump(false);
  writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
  writeServo(STEER_SERVO_PIN, STEER_CENTER);
  Serial.printf(">> [SAFETY] Manual outputs stopped after %s connection loss.\n", source);
}

void serviceControlLinkSafety() {
  if (bleClientDisconnectedPending) {
    bleClientDisconnectedPending = false;
    if (!manualControlViaMqtt) stopManualOutputsForLinkLoss("Bluetooth");
  }
}

void enforceRemoteManualControlTimeout() {
  if (manualControlViaMqtt && manualControlLeaseActive &&
      currentMode == MODE_MANUAL &&
      millis() - lastManualControlRefresh > REMOTE_MANUAL_CONTROL_TIMEOUT_MS) {
    stopManualOutputsForLinkLoss("Remote control session");
    manualControlViaMqtt = false;
    Serial.println(">> [SAFETY] Remote manual-control session expired; phone heartbeat was lost.");
  }
}

float getObstacleDistanceCM() {
  digitalWrite(OBSTACLE_TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(OBSTACLE_TRIG_PIN, HIGH);
  delayMicroseconds(15);
  digitalWrite(OBSTACLE_TRIG_PIN, LOW);

  long duration = pulseIn(OBSTACLE_ECHO_PIN, HIGH, 30000);
  if (duration == 0) return 999.0;
  return (duration * 0.0343) / 2.0;
}

void updateWaterLevelSensor() {
  if (millis() - lastWaterSensorReadAt < WATER_SENSOR_INTERVAL_MS) return;
  lastWaterSensorReadAt = millis();
  digitalWrite(WATER_TRIG_PIN, LOW);
  delayMicroseconds(3);
  digitalWrite(WATER_TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(WATER_TRIG_PIN, LOW);
  const unsigned long duration = pulseIn(WATER_ECHO_PIN, HIGH, WATER_SENSOR_TIMEOUT_US);
  if (duration == 0) { waterSensorValid = false; return; }

  const float measuredDistance = (duration * 0.0343f) / 2.0f;
  // Accept valid echoes beyond the calibrated empty point. Those readings
  // mean the water surface is below the tank's 13 cm empty reference.
  // A timeout/no echo is still treated as an unavailable sensor reading.
  if (!isfinite(measuredDistance) || measuredDistance < 1.0f || measuredDistance > 400.0f) {
    waterSensorValid = false;
    return;
  }

  waterDistanceCm = measuredDistance;
  if (measuredDistance >= WATER_EMPTY_DISTANCE_CM) {
    waterLevelPercent = 0.0f;
  } else {
    waterLevelPercent = constrain(
      ((WATER_EMPTY_DISTANCE_CM - measuredDistance) /
       (WATER_EMPTY_DISTANCE_CM - WATER_FULL_DISTANCE_CM)) * 100.0f,
      0.0f, 100.0f);
  }
  waterSensorValid = true;
}

void sweepNozzleOnce() {
  for (int a = NOZZLE_MIN_SWEEP; a <= NOZZLE_MAX_SWEEP; a += 15) {
	writeServo(NOZZLE_SERVO_PIN, a);
	delay(80);
  }
  for (int a = NOZZLE_MAX_SWEEP; a >= NOZZLE_MIN_SWEEP; a -= 15) {
	writeServo(NOZZLE_SERVO_PIN, a);
	delay(80);
  }
  writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
}

void startNozzleSweep() {
  // A manual nozzle sweep must not leave propulsion or irrigation running.
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  irrigationZoneLatched = false;
  manualMotorDir = CMD_STOP;
  manualControlLeaseActive = false;
  driveMotor(CMD_BRAKE, 0.0);
  setPump(false);
  currentMode = MODE_MANUAL;
  activeAutonomousMode = AUTO_NONE;
  nozzleSweepAngle = NOZZLE_MIN_SWEEP;
  nozzleSweepDirection = 1;
  lastNozzleSweepStep = 0;
  nozzleSweepActive = true;
}

void serviceNozzleSweep() {
  if (!nozzleSweepActive || millis() - lastNozzleSweepStep < 80) return;

  lastNozzleSweepStep = millis();
  writeServo(NOZZLE_SERVO_PIN, nozzleSweepAngle);

  if (nozzleSweepDirection > 0 && nozzleSweepAngle >= nozzleSweepMaximumAngle) {
    nozzleSweepAngle = nozzleSweepMaximumAngle;
    nozzleSweepDirection = -1;
  } else if (nozzleSweepDirection < 0 && nozzleSweepAngle <= nozzleSweepMinimumAngle) {
    nozzleSweepAngle = nozzleSweepMinimumAngle;
    nozzleSweepDirection = 1;
  } else {
    nozzleSweepAngle += nozzleSweepDirection * 5;
    if (nozzleSweepAngle > nozzleSweepMaximumAngle) nozzleSweepAngle = nozzleSweepMaximumAngle;
    if (nozzleSweepAngle < nozzleSweepMinimumAngle) nozzleSweepAngle = nozzleSweepMinimumAngle;
  }
}

// ============================================================================
// 6. AUTONOMOUS CONTROLLER
// ============================================================================
void beginIrrigationPhase() {
  setPump(false);
  irrigationSequenceSpraying = false;

  // Skip every direction whose duration is zero. The app sends zero for
  // directions that are not part of the selected sweep pattern.
  const int durations[] = { irrigationLeftSeconds, irrigationBackSeconds, irrigationRightSeconds };
  while (irrigationSequencePhase < 3 && durations[irrigationSequencePhase] == 0) {
    irrigationSequencePhase++;
  }

  if (irrigationSequencePhase >= 3) {
    irrigationSequencesCompleted++;
    if (irrigationSequencesCompleted >= irrigationRepeatCount) {
      irrigationSequenceActive = false;
      playAudioTrack(SFX_IRRIGATION_COMPLETE);
       victoryAudioPending = true;
       victoryAudioDueAt = millis() + 1800UL;
      writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
      if (irrigationSequenceManual) {
        driveMotor(CMD_BRAKE, 0.0);
        manualMotorDir = CMD_STOP;
        manualControlLeaseActive = false;
        Serial.println(">> [MANUAL] Irrigation sweep completed; robot remains stopped.");
      } else {
        driveMotor(CMD_CW, FULL_POWER);
        Serial.println(">> [AUTO] Irrigation profile completed.");
      }
      irrigationSequenceManual = false;
      return;
    }
    irrigationSequencePhase = 0;
    while (irrigationSequencePhase < 3 && durations[irrigationSequencePhase] == 0) {
      irrigationSequencePhase++;
    }
    if (irrigationSequencePhase >= 3) {
      irrigationSequenceActive = false;
      setPump(false);
      driveMotor(CMD_BRAKE, 0.0);
      Serial.println(">> [SAFETY] Irrigation profile contains no enabled direction.");
      return;
    }
  }

  // The nozzle is mounted at the rear. Divide the expanded 30-150 degree
  // command range into left, rear, and right arcs of approximately equal width.
  // Each phase sweeps back and forth inside its own sector.
  const int sweepMinimums[] = { NOZZLE_MIN_SWEEP, NOZZLE_LEFT_SECTOR_MAX, NOZZLE_RIGHT_SECTOR_MIN };
  const int sweepMaximums[] = { NOZZLE_LEFT_SECTOR_MAX, NOZZLE_RIGHT_SECTOR_MIN, NOZZLE_MAX_SWEEP };
  nozzleSweepAngle = sweepMinimums[irrigationSequencePhase];
  nozzleSweepDirection = 1;
  lastNozzleSweepStep = millis();
  irrigationPhaseStartedAt = millis();
  writeServo(NOZZLE_SERVO_PIN, nozzleSweepAngle);
}

void startIrrigationSequence(bool manual) {
  if (emergencyStopLatched) {
    setPump(false);
    driveMotor(CMD_BRAKE, 0.0);
    Serial.println(">> [SAFETY] Irrigation start rejected: emergency stop is latched.");
    return;
  }
  irrigationSequenceManual = manual;
  playAudioTrack(SFX_IRRIGATION_START);
  Serial.println(manual ? "\n>> [MANUAL] Running selected irrigation sweep..." : "\n>> [AUTO] Irrigation zone reached. Running selected profile...");
  driveMotor(CMD_BRAKE, 0.0);
  setPump(false);
  irrigationSequenceActive = true;
  irrigationSequencePhase = 0;
  irrigationSequencesCompleted = 0;
  beginIrrigationPhase();
}

void serviceIrrigationSequence() {
  if (!irrigationSequenceActive) return;

  const float obstacleDistance = getObstacleDistanceCM();
  serviceObstacleAudioAlert(obstacleDistance);
  if (obstacleDistance < OBSTACLE_STOP_CM) {
    irrigationSequenceActive = false;
    irrigationSequenceSpraying = false;
    irrigationSequenceManual = false;
    setPump(false);
    driveMotor(CMD_BRAKE, 0.0);
    Serial.println(">> [SAFETY] Obstacle detected during irrigation. Sequence aborted.");
    return;
  }

  const unsigned long now = millis();
  if (!irrigationSequenceSpraying) {
    if (now - irrigationPhaseStartedAt >= 300) {
      setPump(true);
      irrigationSequenceSpraying = true;
      irrigationPhaseStartedAt = now;
      lastNozzleSweepStep = now;
    }
    return;
  }

  // Sweep the nozzle continuously within the active directional arc.
  if (now - lastNozzleSweepStep >= 80) {
    lastNozzleSweepStep = now;
    const int sweepMinimums[] = { NOZZLE_MIN_SWEEP, NOZZLE_LEFT_SECTOR_MAX, NOZZLE_RIGHT_SECTOR_MIN };
    const int sweepMaximums[] = { NOZZLE_LEFT_SECTOR_MAX, NOZZLE_RIGHT_SECTOR_MIN, NOZZLE_MAX_SWEEP };
    const int low = sweepMinimums[irrigationSequencePhase];
    const int high = sweepMaximums[irrigationSequencePhase];
    nozzleSweepAngle += nozzleSweepDirection * 5;
    if (nozzleSweepAngle >= high) {
      nozzleSweepAngle = high;
      nozzleSweepDirection = -1;
    } else if (nozzleSweepAngle <= low) {
      nozzleSweepAngle = low;
      nozzleSweepDirection = 1;
    }
    writeServo(NOZZLE_SERVO_PIN, nozzleSweepAngle);
  }

  const int durations[] = { irrigationLeftSeconds, irrigationBackSeconds, irrigationRightSeconds };
  if (now - irrigationPhaseStartedAt < (unsigned long)durations[irrigationSequencePhase] * 1000UL)
    return;

  setPump(false);
  irrigationSequenceSpraying = false;
  irrigationSequencePhase++;
  beginIrrigationPhase();
}

void executeIrrigationZone() {
  if (!irrigationSequenceActive)
    startIrrigationSequence(false);
}

void runAutonomousStep() {
  if (irrigationSequenceActive) {
    serviceIrrigationSequence();
    return;
  }

  const float obstacleDistance = getObstacleDistanceCM();
  serviceObstacleAudioAlert(obstacleDistance);
  if (obstacleDistance < OBSTACLE_STOP_CM) {
	driveMotor(CMD_BRAKE, 0.0);
	setPump(false);
	return;
  }

  int leftLine = digitalRead(LINE_LEFT_PIN);
  int rightLine = digitalRead(LINE_RIGHT_PIN);

  if (!(leftLine == HIGH && rightLine == HIGH))
    irrigationZoneLatched = false;

  if (leftLine == LOW && rightLine == LOW) {
	writeServo(STEER_SERVO_PIN, STEER_CENTER);
	driveMotor(CMD_CW, FULL_POWER);
  } else if (leftLine == HIGH && rightLine == LOW) {
	writeServo(STEER_SERVO_PIN, STEER_LEFT);
	driveMotor(CMD_CW, FULL_POWER);
  } else if (leftLine == LOW && rightLine == HIGH) {
	writeServo(STEER_SERVO_PIN, STEER_RIGHT);
	driveMotor(CMD_CW, FULL_POWER);
  } else if (leftLine == HIGH && rightLine == HIGH) {
    if (!irrigationZoneLatched) {
      irrigationZoneLatched = true;
      executeIrrigationZone();
    }
  }
}

// ============================================================================
// 7. SERIAL COMMAND DISPATCHER
// ============================================================================
void printMenu() {
  Serial.println("\n==============================================");
  Serial.println("   A-RIGATOR COMMAND CONSOLE (100% POWER)     ");
  Serial.println("==============================================");
  Serial.println("  w : Forward (100% Power)  |  x : Reverse (100% Power)");
  Serial.println("  s : Stop (Coast)          |  b : Hard Brake");
  Serial.println("  a : Steer Left (15 deg)   |  d : Steer Right (165 deg)");
  Serial.println("  c : Steer Center (90 deg)");
  Serial.println("  p : Toggle Water Pump     |  r : Reset Motor Shield");
  Serial.println("  q : Forget Router Wi-Fi   |  m : Toggle Autonomous Mode");
  Serial.println("  BLE ON / BLE OFF / BLE STATUS: Diagnostic BLE stack controls");
  Serial.println("  FACTORY-RESET            : Restore brand-new robot defaults (2-step confirm)");
  Serial.println("  t : Read Sensors          |  STATUS : Print system status");
  Serial.println("  LED ON / LED OFF / LED AUTO: Test strips or resume automatic indications");
  Serial.println("  AUDIO PLAY 1-10           : Test event and personality tracks in /mp3");
  Serial.println("  AUDIO VOL 0-30            : Set DFPlayer volume");
  Serial.println("  AUDIO STOP                : Stop audio playback");
  Serial.println("  AUDIO STATUS              : Show audio module status");
  Serial.println("  L 5 : Left sweep, 5 sec   |  R 5 : Right sweep, 5 sec");
  Serial.println("  B 5 : Back sweep, 5 sec   |  D 5 : Both sides, 5 sec each");
  Serial.println("  F 5 2 : Full sweep, 5 sec each, repeat twice");
  Serial.println("  STOP : Stop irrigation and brake robot");
  Serial.println("==============================================\n");
}

void executeSerialLine(String line) {
  line.trim();
  line.toUpperCase();
  if (factoryResetConfirmationPending) {
    if (millis() - factoryResetConfirmationAt > FACTORY_RESET_CONFIRM_TIMEOUT_MS) {
      factoryResetConfirmationPending = false;
      Serial.println(">> [FACTORY RESET] Confirmation expired. No settings were changed.");
    } else if (line == "CONFIRM-FACTORY-RESET") {
      factoryResetConfirmationPending = false;
      performFactoryReset();
      return;
    } else {
      factoryResetConfirmationPending = false;
      Serial.println(">> [FACTORY RESET] Cancelled. No settings were changed.");
    }
  }
  if (line == "FACTORY-RESET") {
    factoryResetConfirmationPending = true;
    factoryResetConfirmationAt = millis();
    Serial.println(">> [FACTORY RESET] WARNING: This erases saved Wi-Fi and robot mode.");
    Serial.println(">> Type CONFIRM-FACTORY-RESET within 15 seconds to continue.");
    Serial.println(">> Cloud account ownership is not changed.");
    return;
  }
  if (line == "ESTOP" || line == "E-STOP") {
    triggerEmergencyStop("Serial console");
    return;
  }
  if (line == "RESET-ESTOP") {
    if (!resetEmergencyStop()) Serial.println(">> [SAFETY] No emergency stop is currently latched.");
    return;
  }
  if (line == "STOP") {
    manualTerrainModeActive = false;
    irrigationSequenceActive = false;
    irrigationSequenceSpraying = false;
    irrigationSequenceManual = false;
    manualControlLeaseActive = false;
    setPump(false);
    driveMotor(CMD_BRAKE, 0.0);
    manualMotorDir = CMD_STOP;
    writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
    Serial.println(">> [MANUAL] Irrigation stopped; robot remains braked.");
    return;
  }
  if (line == "BATTERY MONITOR ON") {
    batterySerialMonitorEnabled = true;
    lastBatterySerialPrintAt = 0;
    Serial.println(">> [BATTERY] Live voltage monitor ON (updates every 1 second).");
    Serial.println(">> [BATTERY] Type BATTERY MONITOR OFF to stop.");
    return;
  }
  if (line == "BATTERY MONITOR OFF") {
    batterySerialMonitorEnabled = false;
    Serial.println(">> [BATTERY] Live voltage monitor OFF.");
    return;
  }
  if (line == "BATTERY") {
    if (batteryVoltageValid)
      Serial.printf(">> [BATTERY] Measured voltage: %.3f V | ADC GPIO: %d | Divider ratio: %.2f\n",
        batteryVoltage, BATTERY_ADC_PIN, BATTERY_DIVIDER_RATIO);
    else
      Serial.println(">> [BATTERY] Reading unavailable/invalid. Check sensor wiring and ADC input.");
    return;
  }
  if (line == "STATUS") {
    Serial.printf(">> [STATUS] Mode: %s | Pump: %s | Irrigation: %s | STA: %s | IP: %s\n",
      currentMode == MODE_AUTONOMOUS ? "AUTONOMOUS" : "MANUAL", pumpState ? "ON" : "OFF",
      irrigationSequenceActive ? "RUNNING" : "IDLE", WiFi.status() == WL_CONNECTED ? "CONNECTED" : "DISCONNECTED",
      WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "none");
    return;
  }
  if (line == "BLE STATUS") {
    Serial.printf(">> [BLE][STATUS] Stack: %s | Client: %s | Operating mode: %s | Wi-Fi: %s\n",
      bleStackActive ? "ON" : "OFF",
      bleClientConnected ? "CONNECTED" : "DISCONNECTED",
      operatingModeName(),
      WiFi.status() == WL_CONNECTED ? "CONNECTED" : "OFFLINE");
    Serial.printf(">> [BLE][MEM] Free heap: %u B | Minimum free heap: %u B | Largest free block: %u B\n",
      ESP.getFreeHeap(), ESP.getMinFreeHeap(), ESP.getMaxAllocHeap());
    return;
  }
  if (line == "BLE OFF") {
    if (!bleStackActive) {
      Serial.println(">> [BLE] Already OFF (firmware stack flag).");
    } else {
      Serial.println(">> [BLE] Diagnostic shutdown requested from Serial.");
      stopBleDiscovery();
      Serial.printf(">> [BLE] OFF command complete. Free heap: %u B | Largest free block: %u B\n",
        ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    }
    return;
  }
  if (line == "BLE ON") {
    if (bleStackActive) {
      Serial.println(">> [BLE] Already ON (firmware stack flag).");
    } else if (startBleDiscovery()) {
      Serial.printf(">> [BLE] ON command complete; advertising should now be active. Free heap: %u B | Largest free block: %u B\n",
        ESP.getFreeHeap(), ESP.getMaxAllocHeap());
    } else {
      Serial.println(">> [BLE] ON command failed; see initialization diagnostics above.");
    }
    return;
  }
  if (line == "LED ON") {
    ledManualOverride = true;
    if (emergencyStopLatched) {
      Serial.println(">> [LED] Rejected: emergency stop is latched.");
    } else {
      setLedOutput(true);
      Serial.println(">> [LED] Output ON. Check strip supply voltage and wiring.");
    }
    return;
  }
  if (line == "LED OFF") {
    ledManualOverride = true;
    setLedOutput(false);
    Serial.println(">> [LED] Output OFF.");
    return;
  }
  if (line == "LED AUTO") {
    ledManualOverride = false;
    Serial.println(">> [LED] Automatic status indications resumed.");
    return;
  }
  if (line == "AUDIO STATUS") {
    Serial.printf(">> [AUDIO] DFPlayer: %s | Volume setting: %u/30 | Speaker: configured externally (8-ohm, 0.5W)\n",
      audioAvailable ? "INITIALIZED" : "NOT DETECTED", audioVolume);
    return;
  }
  if (line == "AUDIO STOP") {
    if (!audioAvailable) {
      Serial.println(">> [AUDIO] DFPlayer is not initialized.");
    } else {
      audioPlayer.stop();
      Serial.println(">> [AUDIO] Stop command sent.");
    }
    return;
  }
  if (line.startsWith("AUDIO ")) {
    String args = line.substring(6);
    args.trim();
    const int separator = args.indexOf(' ');
    const String action = separator < 0 ? args : args.substring(0, separator);
    String value = separator < 0 ? "" : args.substring(separator + 1);
    value.trim();
    if (action == "PLAY") {
      const int track = value.toInt();
      if (!audioAvailable) {
        Serial.println(">> [AUDIO] DFPlayer is not initialized; check 5V, GND, RX/TX, and SD card.");
      } else if (track < 1 || track > 99) {
        Serial.println(">> [AUDIO] Track must be 1-99 (root file: 0001.mp3, etc.).");
      } else {
        audioPlayer.play(track);
        Serial.printf(">> [AUDIO] Play request sent for root file %04d.mp3.\n", track);
      }
    } else if (action == "VOL") {
      const int requestedVolume = value.toInt();
      if (value.length() == 0 || requestedVolume < 0 || requestedVolume > 30) {
        Serial.println(">> [AUDIO] Volume must be between 0 and 30.");
      } else if (!audioAvailable) {
        Serial.println(">> [AUDIO] DFPlayer is not initialized.");
      } else if (!setAudioVolume(requestedVolume)) {
        Serial.println(">> [AUDIO] Could not save volume to NVS.");
      }
    } else {
      Serial.println(">> [AUDIO] Use AUDIO PLAY <track>, AUDIO VOL <0-30>, AUDIO STOP, or AUDIO STATUS.");
    }
    return;
  }
  const int split = line.indexOf(' ');
  if (split < 1) { Serial.println(">> [SERIAL] Use L/R/B/D/F <seconds> [repeat], STOP, or STATUS."); return; }
  const String pattern = line.substring(0, split);
  String args = line.substring(split + 1); args.trim();
  const int second = args.indexOf(' ');
  const int seconds = (second < 0 ? args : args.substring(0, second)).toInt();
  const int repeats = second < 0 ? 1 : args.substring(second + 1).toInt();
  if (seconds < 1 || seconds > 60 || repeats < 1 || repeats > 20) {
    Serial.println(">> [SERIAL] Duration must be 1-60 seconds; repeat must be 1-20."); return;
  }
  if (pattern != "L" && pattern != "R" && pattern != "B" && pattern != "D" && pattern != "F") {
    Serial.println(">> [SERIAL] Unknown pattern. Use L, R, B, D, or F."); return;
  }
  irrigationLeftSeconds = (pattern == "L" || pattern == "D" || pattern == "F") ? seconds : 0;
  irrigationBackSeconds = (pattern == "B" || pattern == "F") ? seconds : 0;
  irrigationRightSeconds = (pattern == "R" || pattern == "D" || pattern == "F") ? seconds : 0;
  irrigationRepeatCount = repeats;
  manualControlLeaseActive = false;
  Serial.printf(">> [MANUAL] Pattern %s, %d sec per selected direction, %d pass(es).\n", pattern.c_str(), seconds, repeats);
  startIrrigationSequence(true);
}
void executeCommand(char cmd) {
  if (emergencyStopLatched) {
    Serial.println(">> [SAFETY] Command rejected: emergency stop is latched. Use RESET-ESTOP first.");
    return;
  }
  switch (cmd) {
	case 'w': case 'W':
	  currentMode = MODE_MANUAL;
	  manualMotorDir = CMD_CW;
	  driveMotor(CMD_CW, FULL_POWER);
	  Serial.println(">> [CMD] Motor: FORWARD (100% Power)");
	  break;

	case 'x': case 'X':
	  currentMode = MODE_MANUAL;
	  manualMotorDir = CMD_CCW;
	  driveMotor(CMD_CCW, FULL_POWER);
	  Serial.println(">> [CMD] Motor: REVERSE (100% Power)");
	  break;

	case 's': case 'S':
	  currentMode = MODE_MANUAL;
	  manualMotorDir = CMD_STOP;
	  driveMotor(CMD_STOP, 0.0);
	  Serial.println(">> [CMD] Motor: STOP");
	  break;

	case 'b': case 'B':
	  currentMode = MODE_MANUAL;
	  manualMotorDir = CMD_BRAKE;
	  driveMotor(CMD_BRAKE, 0.0);
	  Serial.println(">> [CMD] Motor: BRAKE");
	  break;

	case 'a': case 'A':
      manualTerrainModeActive = false;
	  Serial.println(">> [CMD] Steer: LEFT (15 deg)");
	  writeServo(STEER_SERVO_PIN, STEER_LEFT);
	  break;

	case 'c': case 'C':
      manualTerrainModeActive = false;
	  Serial.println(">> [CMD] Steer: CENTER (90 deg)");
	  writeServo(STEER_SERVO_PIN, STEER_CENTER);
	  break;

	case 'd': case 'D':
      manualTerrainModeActive = false;
	  Serial.println(">> [CMD] Steer: RIGHT (165 deg)");
	  writeServo(STEER_SERVO_PIN, STEER_RIGHT);
	  break;

	case 'p': case 'P':
	  setPump(!pumpState);
	  Serial.printf(">> [CMD] Water Pump: %s\n", pumpState ? "ON" : "OFF");
	  break;

	case 'r': case 'R':
	  resetMotorShield();
	  break;

	case 'n': case 'N':
	  Serial.println(">> [CMD] Sweeping Nozzle...");
      if (currentMode != MODE_AUTONOMOUS)
        configureManualNozzleSweep(NOZZLE_MIN_SWEEP, NOZZLE_MAX_SWEEP);
	  break;

	case 'm': case 'M':
      manualTerrainModeActive = false;
	  if (currentMode == MODE_MANUAL) {
		currentMode = MODE_AUTONOMOUS;
		manualMotorDir = CMD_STOP;
		Serial.println(">> [MODE] AUTONOMOUS ENGAGED");
	  } else {
		currentMode = MODE_MANUAL;
        activeAutonomousMode = AUTO_NONE;
		manualMotorDir = CMD_STOP;
		driveMotor(CMD_BRAKE, 0.0);
		setPump(false);
		writeServo(STEER_SERVO_PIN, STEER_CENTER);
        writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
		Serial.println(">> [MODE] MANUAL CONTROL ENGAGED");
	  }
	  break;

	case 'q': case 'Q':
	  if (forgetSavedWifiNetwork()) {
	    Serial.println(">> [CMD] Router Wi-Fi reset complete. BLE provisioning remains available.");
	  } else {
	    Serial.println(">> [CMD] Router Wi-Fi reset failed.");
	  }
	  break;

	case 't': case 'T':
	  Serial.printf(">> [SENSORS] Sonar: %.1f cm | Left Line: %d | Right Line: %d | Pump: %s\n",
					getObstacleDistanceCM(), digitalRead(LINE_LEFT_PIN), digitalRead(LINE_RIGHT_PIN), pumpState ? "ON" : "OFF");
	  break;

	default:
	  printMenu();
	  break;
  }
}

// A recovery reboot restores the already-persisted app-selected operating mode.
// The pending marker remains set until MQTT/TLS successfully reconnects, which
// prevents repeated allocation failures during one recovery boot from rebooting
// the robot indefinitely.
void serviceAutomaticMemoryRecovery() {
  if (!mqttManager.takeMemoryAllocationFailure()) return;

  if (!memoryRecoveryStorageReady) {
    Serial.println(">> [MEMORY RECOVERY] NVS unavailable; automatic restart cancelled to avoid an unguarded reboot loop.");
    connectionState = CONN_REMOTE_RECOVERY;
    return;
  }

  if (memoryRecoveryRebootUsed) {
    Serial.println(">> [MEMORY RECOVERY] A recovery reboot has already been used in this connection episode. Remaining safely disconnected.");
    mqttManager.stop();
    connectionState = CONN_REMOTE_RECOVERY;
    return;
  }

  // Persist the one-shot guard before restarting. The operating mode itself is
  // already persisted by RobotConnectionModeStore when the app switch is accepted.
  if (memoryRecoveryPreferences.putBool("pending", true) != sizeof(uint8_t)) {
    Serial.println(">> [MEMORY RECOVERY] Could not persist reboot guard; restart cancelled.");
    connectionState = CONN_REMOTE_RECOVERY;
    return;
  }
  memoryRecoveryRebootUsed = true;

  Serial.println(">> [MEMORY RECOVERY] Confirmed TLS allocation failure. Stopping outputs and restarting ESP32 once...");
  setPump(false);
  irrigationSequenceActive = false;
  irrigationSequenceSpraying = false;
  irrigationSequenceManual = false;
  irrigationZoneLatched = false;
  nozzleSweepActive = false;
  manualTerrainModeActive = false;
  manualMotorDir = CMD_STOP;
  manualControlLeaseActive = false;
  currentMode = MODE_MANUAL;
  activeAutonomousMode = AUTO_NONE;
  driveMotor(CMD_BRAKE, 0.0);

  mqttManager.stop();
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false, false);
  WiFi.mode(WIFI_OFF);
  delay(150);
  Serial.println(">> [MEMORY RECOVERY] Restarting into the previously selected operating mode.");
  Serial.flush();
  ESP.restart();
}

void clearAutomaticMemoryRecoveryGuardAfterMqttSuccess() {
  if (!memoryRecoveryRebootUsed || !memoryRecoveryStorageReady) return;
  if (memoryRecoveryPreferences.putBool("pending", false) == sizeof(uint8_t)) {
    memoryRecoveryRebootUsed = false;
    Serial.println(">> [MEMORY RECOVERY] MQTT/TLS recovered successfully; one-shot restart guard cleared.");
  }
}

// ============================================================================
// 8. SETUP & LOOP
// ============================================================================
void setup() {
  Serial.begin(115200);
  delay(BOOT_POWER_SETTLE_MS);

  memoryRecoveryStorageReady = memoryRecoveryPreferences.begin("arigator_rec", false);
  if (memoryRecoveryStorageReady) {
    memoryRecoveryRebootUsed = memoryRecoveryPreferences.getBool("pending", false);
    if (memoryRecoveryRebootUsed) {
      Serial.println(">> [MEMORY RECOVERY] Recovery restart detected. Preserving the previously selected operating mode; reboot loop protection is active until MQTT connects.");
    }
  } else {
    Serial.println(">> [MEMORY RECOVERY] Could not open recovery NVS; automatic recovery restart is disabled.");
  }

  Serial.println();
  Serial.println(">> [POWER] Staggered startup sequence beginning.");

  // STAGE 1: Establish safe GPIO states before energizing peripherals.
  pinMode(PUMP_RELAY_PIN, OUTPUT);
  digitalWrite(PUMP_RELAY_PIN, RELAY_OFF);
  pinMode(LED_MOSFET_PIN, OUTPUT);
  digitalWrite(LED_MOSFET_PIN, LOW);
  pinMode(SHIELD_RST_PIN, OUTPUT);
  digitalWrite(SHIELD_RST_PIN, LOW);
  pinMode(LINE_LEFT_PIN, INPUT);
  pinMode(LINE_RIGHT_PIN, INPUT);
  pinMode(OBSTACLE_TRIG_PIN, OUTPUT);
  digitalWrite(OBSTACLE_TRIG_PIN, LOW);
  pinMode(OBSTACLE_ECHO_PIN, INPUT);
  pinMode(WATER_TRIG_PIN, OUTPUT);
  digitalWrite(WATER_TRIG_PIN, LOW);
  pinMode(WATER_ECHO_PIN, INPUT);
  pinMode(BATTERY_ADC_PIN, INPUT);

  // Load persisted calibration only after Serial and safe output states are ready.
  loadRobotHardwareConfiguration();

  analogReadResolution(12);
  analogSetPinAttenuation(BATTERY_ADC_PIN, ADC_11db);
  readBatteryVoltage();
  if (batteryVoltageValid) {
    Serial.printf(">> [POWER] Initial battery reading: %.2f V\n", batteryVoltage);
  } else {
    Serial.println(">> [POWER] Initial battery reading unavailable; voltage-based load decisions are disabled.");
  }
  delay(400);

  // STAGE 2: Bring up the motor controller with propulsion explicitly stopped.
  i2cBusInitialized = Wire.begin(SDA_PIN, SCL_PIN);
  if (i2cBusInitialized) {
    Wire.setClock(10000);
    delay(150);
    initializeMotorShield();
    driveMotor(CMD_BRAKE, 0.0);
  } else {
    motorShieldInitialized = false;
    Serial.println(">> [I2C] Bus initialization failed. Continuing without motor shield.");
  }
  delay(500);

  // STAGE 3: Initialize each servo separately to avoid simultaneous startup motion.
  pinMode(STEER_SERVO_PIN, OUTPUT);
  digitalWrite(STEER_SERVO_PIN, LOW);
  writeServo(STEER_SERVO_PIN, STEER_CENTER);
  Serial.println(">> [POWER] Steering servo initialized.");
  delay(500);

  pinMode(NOZZLE_SERVO_PIN, OUTPUT);
  digitalWrite(NOZZLE_SERVO_PIN, LOW);
  writeServo(NOZZLE_SERVO_PIN, NOZZLE_CENTER);
  Serial.println(">> [POWER] Nozzle servo initialized.");
  delay(500);

  // STAGE 4: Audio is optional and starts only after the drive/servo loads settle.
  initializeAudio();
  delay(300);

  // STAGE 5: Read persisted connectivity settings before enabling radios.
  if (wifiCredentialStore.begin()) {
    savedWifiCredentialsAvailable = wifiCredentialStore.load(savedWifiCredentials);
    Serial.println(savedWifiCredentialsAvailable
      ? ">> Saved Wi-Fi credentials found in NVS."
      : ">> No saved Wi-Fi credentials. Configure router Wi-Fi over BLE.");
  } else {
    Serial.println(">> Could not open Wi-Fi credential storage. BLE local control remains available.");
  }

  const RobotOperatingMode defaultMode = savedWifiCredentialsAvailable
    ? ROBOT_MODE_REMOTE : ROBOT_MODE_LOCAL;
  if (!connectionModeStore.begin(defaultMode)) {
    Serial.println(">> [BOOT] Connection-mode NVS unavailable; using safe Local Mode.");
    operatingMode = ROBOT_MODE_LOCAL;
  } else {
    operatingMode = connectionModeStore.mode();
  }
  if (!savedWifiCredentialsAvailable && operatingMode != ROBOT_MODE_LOCAL) {
    operatingMode = ROBOT_MODE_LOCAL;
    connectionModeStore.save(ROBOT_MODE_LOCAL);
  }

  mqttConfig = makeRobotMqttConfig();
  mqttConfigured = false;

  // STAGE 6: Radio ownership is exclusive.
  // Local starts BLE only. Remote starts Wi-Fi only; MQTT/TLS is deferred
  // until NTP is valid and BLE is fully deinitialized.
  if (operatingMode == ROBOT_MODE_LOCAL) {
    if (!startBleDiscovery())
      Serial.println(">> BLE startup failed; local serial control remains available.");
    WiFi.mode(WIFI_OFF);
    mqttConfigured = false;
    connectionState = CONN_LOCAL_ACTIVE;
  } else {
    mqttConfigured = false;
    WiFi.mode(WIFI_STA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(savedWifiCredentials.ssid.c_str(), savedWifiCredentials.password.c_str());
    connectionState = CONN_WIFI_CONNECTING;
  }
  delay(300);

  // STAGE 7: Publish readiness only after essential hardware and local controls exist.
  controlsEnabled = true;
  driveMotor(CMD_BRAKE, 0.0);
  // LED indications are enabled by the loop only after a short post-boot quiet
  // period; never turn the shared LED load fully on during startup.
  setLedOutput(false);
  printMenu();
  playAudioTrack(1); // 0001.mp3 — startup sound is always the first root file.
  startupAnnouncementAt = millis();
  readyAnnouncementPending = audioAvailable;

  Serial.println();
  Serial.println("==============================================");
  Serial.printf(" A-RIGATOR FIRMWARE %s | BUILD %s\n",
                ARIGATOR_FIRMWARE_VERSION, ARIGATOR_BUILD_ID);
  Serial.printf(" Operating mode : %s\n", operatingModeName());
  Serial.printf(" Connection state: %s\n", connectionStateName());
  Serial.printf(" Wi-Fi provisioned: %s\n", savedWifiCredentialsAvailable ? "YES" : "NO");
  Serial.printf(" MQTT configured : %s\n", mqttConfigured ? "YES" : "NO");
  Serial.printf(" Motor shield    : %s\n", motorShieldInitialized ? "READY" : "UNAVAILABLE");
  Serial.printf(" Audio           : %s\n", audioAvailable ? "READY" : "UNAVAILABLE");
  Serial.println(">> [POWER] Startup sequence complete; robot remains stopped.");
  Serial.println("==============================================");
  ledControllerStartedAt = millis();
}

void loop() {
  readBatteryVoltage();
  if (batterySerialMonitorEnabled &&
      millis() - lastBatterySerialPrintAt >= BATTERY_SERIAL_PRINT_INTERVAL_MS) {
    lastBatterySerialPrintAt = millis();
    if (batteryVoltageValid) {
      Serial.printf(">> [BATTERY] %.3f V | ADC GPIO %d | %s\n",
        batteryVoltage, BATTERY_ADC_PIN, pumpState ? "PUMP ON" : "PUMP OFF");
    } else {
      Serial.println(">> [BATTERY] Invalid reading - check voltage sensor wiring.");
    }
  }
  updateWaterLevelSensor();
  serviceAudioAnnouncements();
  serviceConnectionAudioEvents();
  serviceWaterLevelAudioWarning();
  serviceVictoryAudio();
  serviceLedIndications();
  const time_t currentEpoch = time(nullptr);
  const bool mqttTlsClockReady = currentEpoch >= NTP_VALID_EPOCH;

  if (operatingMode == ROBOT_MODE_REMOTE) {
    if (WiFi.status() != WL_CONNECTED) {
      connectionState = CONN_WIFI_CONNECTING;
    } else if (!mqttTlsClockReady || !ntpSyncConfirmed) {
      connectionState = CONN_TIME_SYNC;
    } else {
      // The first TLS handshake is deliberately delayed until BLE has been
      // deinitialized. Do not use deinit(true): Remote -> Local must restart BLE.
      if (bleStackActive) {
        if (!stopBleDiscovery()) {
          connectionState = CONN_REMOTE_RECOVERY;
        }
      }

      if (!bleStackActive && !mqttConfigured) {
        mqttConfigured = mqttManager.begin(mqttConfig);
        if (!mqttConfigured) {
          connectionState = CONN_REMOTE_RECOVERY;
          Serial.println(">> [CONNECTION] MQTT client initialization failed; Remote Mode will remain selected.");
        }
      }

      if (mqttConfigured) {
        mqttManager.loop(mqttTlsClockReady);
        serviceAutomaticMemoryRecovery();
        const bool mqttConnected = mqttManager.connected();
        if (mqttConnected) clearAutomaticMemoryRecoveryGuardAfterMqttSuccess();
        connectionState = mqttConnected ? CONN_REMOTE_ACTIVE : CONN_MQTT_CONNECTING;
        serviceMqttCommands();
      }
    }
  }
  if (bleStackActive) {
    serviceBleWifiScan();
    serviceBleWifiProvisioning();
    serviceBleControlCommands();
  }
  publishBleTelemetryIfDue();

  if (pendingModeTransition && millis() - modeTransitionAt >= MODE_TRANSITION_ACK_GRACE_MS) {
    pendingModeTransition = false;

    const RobotOperatingMode targetMode = requestedOperatingMode;
    if (!connectionModeStore.save(targetMode)) {
      connectionState = operatingMode == ROBOT_MODE_REMOTE ? CONN_REMOTE_RECOVERY : CONN_LOCAL_ACTIVE;
      Serial.println(">> [CONNECTION] Mode persistence failed; transition cancelled.");
    } else if (targetMode == ROBOT_MODE_LOCAL) {
      // MQTT acknowledgement has already had its grace period. Stop TLS/MQTT
      // first, then shut down Wi-Fi, and only then bring BLE back.
      operatingMode = ROBOT_MODE_LOCAL;
      mqttManager.stop();
      mqttConfigured = false;
      WiFi.setAutoReconnect(false);
      WiFi.disconnect(false, false);
      WiFi.mode(WIFI_OFF);
      delay(100);

      if (!startBleDiscovery()) {
        connectionState = CONN_REMOTE_RECOVERY;
        Serial.println(">> [CONNECTION] Wi-Fi/MQTT stopped, but BLE initialization failed.");
      } else {
        connectionState = CONN_LOCAL_ACTIVE;
        Serial.println(">> [CONNECTION] Local Mode active; MQTT/TLS and Wi-Fi are off, BLE is on.");
      }
    } else if (!savedWifiCredentialsAvailable) {
      connectionModeStore.save(ROBOT_MODE_LOCAL);
      operatingMode = ROBOT_MODE_LOCAL;
      connectionState = CONN_REMOTE_RECOVERY;
      if (!bleStackActive) startBleDiscovery();
      Serial.println(">> [CONNECTION] Cannot enter Remote Mode without saved Wi-Fi credentials.");
    } else {
      // Keep BLE available while Wi-Fi connects and NTP synchronizes. The
      // BLE acknowledgement is sent before this transition is allowed to run.
      operatingMode = ROBOT_MODE_REMOTE;
      mqttManager.stop();
      mqttConfigured = false;
      WiFi.mode(WIFI_STA);
      WiFi.setAutoReconnect(true);
      WiFi.begin(savedWifiCredentials.ssid.c_str(), savedWifiCredentials.password.c_str());
      mqttClockSyncRequested = false;
      ntpSyncConfirmed = false;
      stationWasConnected = false;
      connectionState = CONN_WIFI_CONNECTING;
      Serial.println(">> [CONNECTION] Remote Mode requested; connecting Wi-Fi before BLE shutdown and TLS.");
    }
  }

  // Report station connectivity transitions without exposing the password.
  const bool stationConnected = operatingMode == ROBOT_MODE_REMOTE && WiFi.status() == WL_CONNECTED;
  if (stationConnected && !mqttClockSyncRequested) {
    Serial.println(">> [NTP] Starting time synchronization (pool.ntp.org, time.google.com).");
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    mqttClockSyncRequested = true;
    ntpSyncConfirmed = false;
    lastNtpDiagnosticAt = 0;
  }

  if (stationConnected && mqttClockSyncRequested && !ntpSyncConfirmed) {
    const time_t epoch = time(nullptr);
    if (epoch >= NTP_VALID_EPOCH) {
      struct tm utcTime;
      gmtime_r(&epoch, &utcTime);
      char timestamp[24];
      strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%SZ", &utcTime);
      Serial.printf(">> [NTP] Clock synchronized: %s (epoch=%ld). TLS certificate checks may proceed.\n",
                    timestamp, (long)epoch);
      ntpSyncConfirmed = true;
    } else if (millis() - lastNtpDiagnosticAt >= NTP_DIAGNOSTIC_INTERVAL_MS) {
      lastNtpDiagnosticAt = millis();
      Serial.printf(">> [NTP] Waiting for valid clock; current epoch=%ld. TLS remains blocked.\n",
                    (long)epoch);
    }
  }
  if (stationConnected && !stationWasConnected) {
    Serial.printf(">> Router Wi-Fi connected. IP: %s\n",
                  WiFi.localIP().toString().c_str());
  } else if (!stationConnected && stationWasConnected) {
    // A reconnect needs a fresh NTP synchronization before TLS certificate checks.
    mqttClockSyncRequested = false;
    ntpSyncConfirmed = false;
    lastNtpDiagnosticAt = 0;
    Serial.println(">> Router Wi-Fi disconnected. ESP32 will attempt to reconnect.");
  }
  stationWasConnected = stationConnected;

  const bool mqttConnectedNow = operatingMode == ROBOT_MODE_REMOTE && mqttManager.connected();
  if (mqttConnectedNow && !mqttWasConnected) playAudioTrack(SFX_APP_CONNECTED);
  else if (!mqttConnectedNow && mqttWasConnected) playAudioTrack(SFX_APP_DISCONNECTED);
  mqttWasConnected = mqttConnectedNow;

  serviceControlLinkSafety();
  enforceRemoteManualControlTimeout();
  serviceNozzleSweep();
  serviceManualTerrainMode();
  if (irrigationSequenceActive && irrigationSequenceManual && currentMode == MODE_MANUAL)
    serviceIrrigationSequence();
  refreshMotorShieldKeepAlive();
  serviceMotorShieldRecovery();

  while (Serial.available() > 0) {
    const char ch = (char)Serial.read();
    if (ch == '\r') continue;
    if (ch == '\n') {
      serialCommandBuffer.trim();
      if (serialCommandBuffer.length() == 1) executeCommand(serialCommandBuffer[0]);
      else if (serialCommandBuffer.length() > 1) executeSerialLine(serialCommandBuffer);
      serialCommandBuffer = "";
    } else if (serialCommandBuffer.length() < 48) {
      serialCommandBuffer += ch;
    } else {
      serialCommandBuffer = "";
      Serial.println(">> [SERIAL] Command too long; input cleared.");
    }
  }

  if (currentMode == MODE_MANUAL) {
	if (millis() - lastMotorRefresh >= 100) {
	  lastMotorRefresh = millis();
	  if (manualMotorDir == CMD_CW || manualMotorDir == CMD_CCW) {
		driveMotor(manualMotorDir, FULL_POWER);
	  }
	}
  } else if (currentMode == MODE_AUTONOMOUS) {
    if (activeAutonomousMode == AUTO_TERRAIN) runTerrainStep();
    else runAutonomousStep();
  }
}
