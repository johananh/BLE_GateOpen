#include <Arduino.h>
#include <NimBLEDevice.h>
#include <Preferences.h> 
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

// ==========================================
//      USER SELECTION
// ==========================================
// #define BOARD_S3_NEOPIXEL    
#define BOARD_CUSTOM_PCB  

// ==========================================
//      CONFIGURATION
// ==========================================
#define DEVICE_NAME         "Garage-Smart"
#define SERVICE_UUID        "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define CHAR_CMD_UUID       "beb5483e-36e1-4688-b7f5-ea07361b26a8" 
#define CHAR_READ_UUID      "d73f322d-a34d-4522-921c-d7b3ca312345" 

#define PULSE_DURATION_MS   500 
#define PAIRING_TIMEOUT_MS  15000 

// ==========================================
//      HARDWARE SETTINGS
// ==========================================
#ifdef BOARD_S3_NEOPIXEL
    #include <Adafruit_NeoPixel.h>
    #define RGB_PIN 48
    Adafruit_NeoPixel pixels(1, RGB_PIN, NEO_GRB + NEO_KHZ800);
    #define PIN_RELAY      12  
    #define PIN_BUTTON 0 
#endif

#ifdef BOARD_CUSTOM_PCB
    #define PIN_LED_STATUS 26  
    #define PIN_LED_ACTION 27  
    #define PIN_RELAY      12 
    #define PIN_BUTTON     15 
#endif

// --- GLOBALS ---
NimBLEServer* pServer = nullptr;
NimBLECharacteristic* pReadChar = nullptr;
Preferences preferences;

// State Variables
bool triggerPulse = false;
bool deviceConnected = false;
bool isPairingMode = false;
bool stopPairingReq = false; // <--- NEW FLAG
String secretPin = "";

unsigned long previousMillis = 0;
unsigned long pairingStartTime = 0;

int lastButtonState = HIGH;
unsigned long lastDebounceTime = 0;

#ifdef BOARD_S3_NEOPIXEL
    bool ledState = false;
#endif

// --- HELPERS ---
String generateRandomPin() {
    int r = random(100000, 999999); 
    return String(r);
}

void setLedColor(uint8_t r, uint8_t g, uint8_t b) {
    #ifdef BOARD_S3_NEOPIXEL
        pixels.setPixelColor(0, pixels.Color(r, g, b));
        pixels.show();
    #endif
}

// --- CALLBACKS ---
class MyServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo) override {
        Serial.printf("Connected: %s\n", connInfo.getAddress().toString().c_str());
        deviceConnected = true;
        if (!isPairingMode) setLedColor(0, 0, 255); // Blue if normal
    };

    void onDisconnect(NimBLEServer* pServer, NimBLEConnInfo& connInfo, int reason) override {
        Serial.println("Disconnected.");
        deviceConnected = false;
        NimBLEDevice::startAdvertising(); 
    }
};

class MyCharacteristicCallbacks : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic* pCharacteristic, NimBLEConnInfo& connInfo) override {
        std::string value = pCharacteristic->getValue();
        if (value.length() > 0) {
            String rxString = String(value.c_str());
            if (rxString == secretPin) {
                Serial.println("PIN ACCEPTED! Opening...");
                triggerPulse = true; 
            } else {
                Serial.println("WRONG PIN! Disconnecting...");
                pServer->disconnect(connInfo.getConnHandle());
            }
        }
    }

    // --- NEW: DETECT WHEN PIN IS READ ---
    void onRead(NimBLECharacteristic* pCharacteristic, NimBLEConnInfo& connInfo) override {
        // Only trigger stop if we are actually in pairing mode
        if (isPairingMode) {
            Serial.println(">> PIN was read by client! Closing pairing window.");
            stopPairingReq = true;
        }
    }
};

bool rstFlg = true;
void setup() {
    WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0); 
    Serial.begin(115200);
    delay(1000); 

    // Hardware Init
    #ifdef BOARD_S3_NEOPIXEL
        pixels.begin();
        pixels.setBrightness(50); 
        pixels.clear(); pixels.show();
        pinMode(PIN_BUTTON, INPUT_PULLUP); 
        pinMode(PIN_RELAY, OUTPUT);
        digitalWrite(PIN_RELAY, LOW); 
    #endif

    #ifdef BOARD_CUSTOM_PCB
        pinMode(PIN_LED_STATUS, OUTPUT);
        pinMode(PIN_LED_ACTION, OUTPUT);
        pinMode(PIN_RELAY, OUTPUT);
        pinMode(PIN_BUTTON, INPUT_PULLUP);
        digitalWrite(PIN_LED_STATUS, HIGH);
        digitalWrite(PIN_LED_ACTION, HIGH);
        digitalWrite(PIN_RELAY, LOW); 
    #endif

    // Load Secret
    preferences.begin("garage-app", false);
    secretPin = preferences.getString("pin", ""); 
    if (secretPin == "") {
        secretPin = generateRandomPin();
        preferences.putString("pin", secretPin);
    }
    preferences.end();
    Serial.println("Secret PIN: " + secretPin);

    // BLE Init
    NimBLEDevice::init(DEVICE_NAME);
    NimBLEDevice::setPower(ESP_PWR_LVL_P9);
    pServer = NimBLEDevice::createServer();
    pServer->setCallbacks(new MyServerCallbacks());

    NimBLEService* pService = pServer->createService(SERVICE_UUID);
    
    // Write Char
    NimBLECharacteristic* pCmdChar = pService->createCharacteristic(
                        CHAR_CMD_UUID, NIMBLE_PROPERTY::WRITE);
    pCmdChar->setCallbacks(new MyCharacteristicCallbacks());

    // Read Char (With Callback now)
    pReadChar = pService->createCharacteristic(
                        CHAR_READ_UUID, NIMBLE_PROPERTY::READ);
    pReadChar->setValue("LOCKED"); 
    pReadChar->setCallbacks(new MyCharacteristicCallbacks()); // <--- Added Callback

    pService->start();

    // Advertising
    NimBLEAdvertising* pAdvertising = NimBLEDevice::getAdvertising();
    NimBLEAdvertisementData mainAd;
    mainAd.setFlags(0x06); 
    mainAd.setCompleteServices(NimBLEUUID(SERVICE_UUID));
    NimBLEAdvertisementData scanAd;
    scanAd.setName(DEVICE_NAME);
    pAdvertising->setAdvertisementData(mainAd);
    pAdvertising->setScanResponseData(scanAd);
    
    NimBLEDevice::startAdvertising();
    Serial.println("Ready.");

}

void loop() {
    unsigned long currentMillis = millis();

    // 1. BUTTON CHECK (Enter Pairing Mode)
    int reading = digitalRead(PIN_BUTTON);
    if (reading == LOW && lastButtonState == HIGH) lastDebounceTime = currentMillis;
    
    if (reading == LOW && (currentMillis - lastDebounceTime > 50) || rstFlg) {
        rstFlg = false;
        if (!isPairingMode) {
            Serial.println("Entering Pairing Mode!");
            isPairingMode = true;
            stopPairingReq = false; // Reset request
            pairingStartTime = currentMillis;
            pReadChar->setValue(secretPin); // Unlock
        }
    }
    lastButtonState = reading;

    // 2. PAIRING LOGIC
    if (isPairingMode) {
        
        // A. TIMEOUT CHECK
        if (currentMillis - pairingStartTime > PAIRING_TIMEOUT_MS) {
            Serial.println("Timeout. Locking.");
            stopPairingReq = true; 
        }

        // B. SUCCESS CHECK (App read the PIN)
        if (stopPairingReq) {
            // Wait 500ms to ensure the phone got the packet before we lock
            delay(500); 
            isPairingMode = false;
            pReadChar->setValue("LOCKED");
            setLedColor(0,0,0); // LED Off
            stopPairingReq = false;
            
            // Optional: Blink Green once to show success?
            setLedColor(0, 255, 0); delay(500); setLedColor(0,0,0);
        }
        else {
            // C. BLINK PURPLE (Wait Mode)
            if (currentMillis - previousMillis >= 100) {
                previousMillis = currentMillis;
                 #ifdef BOARD_S3_NEOPIXEL
                ledState = !ledState;
                if (ledState) setLedColor(255, 0, 255); 
                else setLedColor(0, 0, 0);
                #endif
                #ifdef BOARD_CUSTOM_PCB  
                unsigned long cyclePosition = currentMillis % 200;
                if (cyclePosition < 100) digitalWrite(PIN_LED_STATUS, LOW);
                else digitalWrite(PIN_LED_STATUS, HIGH);    
                #endif
            }
        }
    }
    
    // 3. ACTION TRIGGERED
    else if (triggerPulse) {
        Serial.println(">> OPENING");
        #ifdef BOARD_S3_NEOPIXEL
            setLedColor(0, 255, 0);  
            digitalWrite(PIN_RELAY, HIGH); 
            delay(PULSE_DURATION_MS);
            digitalWrite(PIN_RELAY, LOW); 
            setLedColor(0, 0, 0);
        #endif
        #ifdef BOARD_CUSTOM_PCB
            digitalWrite(PIN_RELAY, HIGH); digitalWrite(PIN_LED_ACTION, LOW);
            delay(PULSE_DURATION_MS);
            digitalWrite(PIN_RELAY, LOW); digitalWrite(PIN_LED_ACTION, HIGH);
        #endif

        auto peerList = pServer->getPeerDevices();
        for(auto& clientID : peerList) pServer->disconnect(clientID);
        triggerPulse = false;
    }

    // 4. IDLE BLINK
    else if (!deviceConnected && !isPairingMode) {
        #ifdef BOARD_S3_NEOPIXEL
            if (currentMillis - previousMillis >= 1000) {
                previousMillis = currentMillis;
                ledState = !ledState;
                if(ledState) setLedColor(0, 0, 255); else setLedColor(0, 0, 0);
            }
        #endif
        #ifdef BOARD_CUSTOM_PCB
            unsigned long cyclePosition = currentMillis % 1500;
            if (cyclePosition < 100) digitalWrite(PIN_LED_STATUS, LOW);
            else digitalWrite(PIN_LED_STATUS, HIGH);
        #endif
    }

    delay(10);
}