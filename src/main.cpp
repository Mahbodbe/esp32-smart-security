#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>

// Motion Cam module headers
#include "config.h"
#include "camera_mgr.h"
#include "motion.h"
#include "telegram.h"
#include "stream_server.h"
#include "smart_web.h"

// DoorLock module headers
#include "rfid_mgr.h"
#include "keypad_mgr.h"
#include "auth_mgr.h"
#include "sensors_mgr.h"

enum SystemMode {
  MODE_NORMAL,
  MODE_UNLOCKED,
  MODE_ADMIN_MENU,
  MODE_ADMIN_CHANGE_PASS,
  MODE_ADMIN_WRITE_RFID,
  MODE_ADMIN_CLEAR_RFID
};

enum ArmMode {
  ARM_OFF,
  ARM_DAY_PIR,
  ARM_NIGHT_LDR,
  ARM_BOTH
};

static SystemMode mode = MODE_NORMAL;
static ArmMode armMode = ARM_OFF;
static const char* RFID_TOKEN = "MahbodDoor1405";
static bool AlarmActivated = false;
static bool lastSystemArmed = false;
static bool keypadLocked = false;
static int wrongRfidAttempts = 0;
static int wrongKeyAttempts = 0;
static uint32_t armGraceUntil = 0;

void sendAlertAsync(const char* msg) {
  Serial.println(msg);
}

bool isLaserDark() {
  return digitalRead(LDR) == LOW;
}

bool connectWiFi() {
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print(F("Connecting to WiFi"));
  uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < WIFI_TIMEOUT_MS) {
    Serial.print(".");
    delay(500);
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println(F("\nConnected to WiFi!"));
    Serial.print(F("IP Address: "));
    Serial.println(WiFi.localIP());
    return true;
  }
  Serial.println(F("\nFailed to connect to WiFi."));
  return false;
}

MFRC522::MIFARE_Key getDefaultKey() {
  MFRC522::MIFARE_Key key;
  for (byte i = 0; i < 6; i++) key.keyByte[i] = 0xFF;
  return key;
}

void triggerTelegramPhoto() {
  if (WiFi.status() != WL_CONNECTED || !tgQueue) return;
  uint8_t* pendingJpg = nullptr;
  size_t pendingLen = 0;
  if (cameraMutex && xSemaphoreTake(cameraMutex, pdMS_TO_TICKS(150)) == pdTRUE) {
    camera_fb_t* fb = esp_camera_fb_get();
    if (fb) {
      if (!frame2jpg(fb, 85, &pendingJpg, &pendingLen)) {
        if (pendingJpg) { free(pendingJpg); pendingJpg = nullptr; }
      }
      esp_camera_fb_return(fb);
    }
    xSemaphoreGive(cameraMutex);
  }
  if (pendingJpg != nullptr) {
    TelegramJob job = { pendingJpg, pendingLen };
    if (xQueueSend(tgQueue, &job, 0) != pdTRUE) {
      free(pendingJpg);
    }
  }
}

const char* armModeStr() {
  if (armMode == ARM_DAY_PIR) return "DAY";
  if (armMode == ARM_NIGHT_LDR) return "NIGHT";
  if (armMode == ARM_BOTH) return "BOTH";
  return "OFF";
}

void cycleArmMode() {
  static int __armmode = 0;
  __armmode = (__armmode + 1) % 4;
  if (__armmode == 0) {
    armMode = ARM_OFF;
    systemArmed = false;
    Serial.println(F("Arm mode: OFF"));
  } else if (__armmode == 1) {
    armMode = ARM_DAY_PIR;
    systemArmed = true;
    armGraceUntil = millis() + 3000;
    Serial.println(F("Arm mode: DAY (PIR)"));
  } else if (__armmode == 2) {
    armMode = ARM_NIGHT_LDR;
    systemArmed = true;
    armGraceUntil = millis() + 3000;
    Serial.println(F("Arm mode: NIGHT (LDR/Laser)"));
  } else {
    armMode = ARM_BOTH;
    systemArmed = true;
    armGraceUntil = millis() + 3000;
    Serial.println(F("Arm mode: BOTH"));
  }
  lastSystemArmed = systemArmed;
  updateLcdStatus(String("UNLOCKED | ARM:") + armModeStr(), "Arm Mode Changed", AlarmActivated);
}

void enterUnlockedMode(const char* source) {
  if (AlarmActivated) {
    setAlarm(false);
    AlarmActivated = false;
  }
  keypadLocked = false;
  wrongRfidAttempts = 0;
  wrongKeyAttempts = 0;
  mode = MODE_UNLOCKED;
  updateLcdStatus(String("UNLOCKED | ARM:") + armModeStr(), String("Via ") + source, false);
  Serial.println(F("\n--- DOOR UNLOCKED 🔓 ---"));
  Serial.println(F("[B] Cycle Arm Mode"));
  Serial.println(F("[*] Lock Door"));
}

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println(F("ESP32 Smart Security Booting..."));

  connectWiFi();
  initCamera();
  tgQueue = xQueueCreate(1, sizeof(TelegramJob));
  xTaskCreatePinnedToCore(telegramTask, "tgTask", 8192, nullptr, 1, nullptr, 0);
  startSmartWebServer();

  initRFID();
  mfrc522.PCD_SetAntennaGain(mfrc522.RxGain_max);
  initAuth();
  pinMode(PIR, INPUT);
  pinMode(LDR, INPUT);
  pinMode(Buzzer, OUTPUT);
  digitalWrite(Buzzer, LOW);
  systemArmed = false; // Starts in ARM_OFF until armed
  Serial.println(F("Smart Security Ready (Normal Mode)"));
}

void loop() {
  // 1. WiFi reconnect check
  static uint32_t lastWiFiCheck = 0;
  if (millis() - lastWiFiCheck > 10000) {
    if (WiFi.status() != WL_CONNECTED) connectWiFi();
    lastWiFiCheck = millis();
  }

  // 2. Camera motion detection (when armed)
  static uint32_t lastMotionCheck = 0;
  static uint32_t lastSendTime = 0;
  if (millis() - lastMotionCheck > 500) {
    uint8_t* pendingJpg = nullptr;
    size_t pendingLen = 0;
    if (cameraMutex && xSemaphoreTake(cameraMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
      camera_fb_t* fb = esp_camera_fb_get();
      if (fb) {
        float changedPercent = 0.0f;
        bool motionDetected = detectMotion(fb, changedPercent);
        if (mode == MODE_NORMAL && systemArmed && motionDetected && (millis() - lastSendTime >= SEND_COOLDOWN_MS) && (WiFi.status() == WL_CONNECTED)) {
          Serial.printf("Camera Motion! %.2f%%\n", changedPercent);
          if (!frame2jpg(fb, 85, &pendingJpg, &pendingLen)) {
            if (pendingJpg) { free(pendingJpg); pendingJpg = nullptr; }
          }
        }
        esp_camera_fb_return(fb);
      }
      xSemaphoreGive(cameraMutex);
    }
    lastMotionCheck = millis();
    if (pendingJpg != nullptr) {
      TelegramJob job = { pendingJpg, pendingLen };
      if (tgQueue && xQueueSend(tgQueue, &job, 0) == pdTRUE) lastSendTime = millis();
      else free(pendingJpg);
    }
  }

  // Sync Telegram /arm and /disarm with armMode + Virtual LCD (edge-triggered)
  int cmd = tgCmdAction;
  if (cmd != 0) {
    tgCmdAction = 0;
    lastSystemArmed = systemArmed;
    if (cmd == 1) {
      armMode = ARM_BOTH;
      mode = MODE_NORMAL;
      armGraceUntil = millis() + 3000;
      Serial.println(F("Armed via Telegram (Door Locked, Mode: BOTH)"));
    } else {
      armMode = ARM_OFF;
      if (AlarmActivated) {
        setAlarm(false);
        AlarmActivated = false;
      }
      keypadLocked = false;
      wrongRfidAttempts = 0;
      wrongKeyAttempts = 0;
      Serial.println(F("Disarmed via Telegram (Mode: OFF)"));
    }
    updateLcdStatus(String(mode == MODE_UNLOCKED ? "UNLOCKED | ARM:" : "NORMAL | ARM:") + armModeStr(),
                    cmd == 1 ? "Armed via TG" : "Disarmed via TG", AlarmActivated);
  }

  // 3. DoorLock + Sensors state machine
  static String inputBuffer = "";
  MFRC522::MIFARE_Key key = getDefaultKey();
  char k = readKeypad();

  if (mode == MODE_NORMAL && armMode != ARM_OFF && millis() >= armGraceUntil) {
    static uint32_t pirHighSince = 0;
    bool pirConfirmed = false;
    if (isMotionDetected()) {
      if (pirHighSince == 0) pirHighSince = millis();
      else if (millis() - pirHighSince >= 200) pirConfirmed = true;
    } else {
      pirHighSince = 0;
    }

    bool triggered = false;
    if (armMode == ARM_DAY_PIR && pirConfirmed) triggered = true;
    else if (armMode == ARM_NIGHT_LDR && isLaserDark()) triggered = true;
    else if (armMode == ARM_BOTH && (pirConfirmed || isLaserDark())) triggered = true;

    if (triggered && !AlarmActivated) {
      setAlarm(true);
      AlarmActivated = true;
      systemArmed = true;
      lastSystemArmed = true;
      updateLcdStatus(String("ALARM! | ARM:") + armModeStr(), "Intrusion Detected", true);
      Serial.println(F("ALARM TRIGGERED! 🚨"));
      if (armMode == ARM_DAY_PIR) sendAlertAsync("🚨 ALARM: DAY (PIR Motion Detected)!");
      else if (armMode == ARM_NIGHT_LDR) sendAlertAsync("🚨 ALARM: NIGHT (Laser/LDR Broken)!");
      else if (armMode == ARM_BOTH) sendAlertAsync("🚨 ALARM: BOTH (PIR/LDR Triggered)!");
      triggerTelegramPhoto();
    }
  }

  if (mode == MODE_NORMAL) {
    if (mfrc522.PICC_IsNewCardPresent() && mfrc522.PICC_ReadCardSerial()) {
        byte readBuf[18] = {0};
        if (rfidReadBlock(4, readBuf, key) && strcmp((char*)readBuf, RFID_TOKEN) == 0) {
          Serial.println(F("RFID Unlocked ✅"));
          mfrc522.PICC_HaltA();
          mfrc522.PCD_StopCrypto1();
          enterUnlockedMode("RFID");
        } else {
          Serial.println(F("RFID Access Denied ❌"));
          wrongRfidAttempts++;
          if (wrongRfidAttempts >= 3 && !AlarmActivated) {
            setAlarm(true);
            AlarmActivated = true;
            systemArmed = true;
            lastSystemArmed = true;
            updateLcdStatus(String("ALARM! | ARM:") + armModeStr(), "3x Bad RFID", true);
            Serial.println(F("ALARM: 3 wrong RFID attempts! 🚨"));
            sendAlertAsync("🚨 ALARM: 3 wrong RFID attempts!");
            triggerTelegramPhoto();
          }
          mfrc522.PICC_HaltA();
          mfrc522.PCD_StopCrypto1();
          mfrc522.PCD_Init();
        }
        delay(400);
    }

    if (k) {
      if (keypadLocked) {
        Serial.println(F("Keypad LOCKED! Use RFID or Telegram /disarm."));
      } else if (k == '*') {
        inputBuffer = "";
        Serial.println(F("Input cleared."));
      } else if (k == '#') {
        if (verifyPassword(inputBuffer)) {
          Serial.println(F("Keypad Unlocked ✅"));
          enterUnlockedMode("Keypad");
        } else if (verifyAdminPassword(inputBuffer)) {
          if (AlarmActivated) {
            setAlarm(false);
            AlarmActivated = false;
          }
          wrongKeyAttempts = 0;
          mode = MODE_ADMIN_MENU;
          Serial.println(F("\n--- ADMIN MODE ---"));
          Serial.println(F("[1] Change User Password"));
          Serial.println(F("[2] Authorize New RFID Tag"));
          Serial.println(F("[3] De-authorize RFID Tag"));
          Serial.println(F("[*] Exit"));
        } else {
          Serial.println(F("Wrong password ❌"));
          wrongKeyAttempts++;
          if (wrongKeyAttempts >= 3 && !AlarmActivated) {
            setAlarm(true);
            AlarmActivated = true;
            keypadLocked = true;
            systemArmed = true;
            lastSystemArmed = true;
            updateLcdStatus(String("LOCKED! | ARM:") + armModeStr(), "3x Bad Pass", true);
            Serial.println(F("ALARM: 3 wrong attempts! Keypad LOCKED 🚨"));
            sendAlertAsync("🚨 ALARM: 3 wrong password attempts! Keypad LOCKED.");
            triggerTelegramPhoto();
          }
        }
        inputBuffer = "";
      } else {
        inputBuffer += k;
        Serial.print(F("Current input: "));
        Serial.println(inputBuffer);
      }
    }
  } else if (mode == MODE_UNLOCKED) {
    if (k == 'B') {
      cycleArmMode();
    } else if (k == '*') {
      mode = MODE_NORMAL;
      updateLcdStatus(String("NORMAL | ARM:") + armModeStr(), "Door Locked", AlarmActivated);
      Serial.println(F("Door Locked 🔒 (Normal Mode)"));
    } else if (k) {
      Serial.println(F("Door is UNLOCKED. Press [*] to Lock or [B] to Cycle Arm Mode."));
    }
  } else if (mode == MODE_ADMIN_MENU) {
    if (k == '1') {
      inputBuffer = "";
      mode = MODE_ADMIN_CHANGE_PASS;
      Serial.println(F("Enter new user password + #:"));
    } else if (k == '2') {
      mode = MODE_ADMIN_WRITE_RFID;
      Serial.println(F("Tap RFID card to authorize (or * to cancel)..."));
    } else if (k == '3') {
      mode = MODE_ADMIN_CLEAR_RFID;
      Serial.println(F("Tap RFID card to DE-AUTHORIZE (or * to cancel)..."));
    } else if (k == '*') {
      mode = MODE_NORMAL;
      Serial.println(F("Exited Admin Mode."));
    }
  } else if (mode == MODE_ADMIN_CHANGE_PASS) {
    if (k) {
      if (k == '*') {
        inputBuffer = "";
        mode = MODE_NORMAL;
        Serial.println(F("Cancelled. Back to Normal Mode."));
      } else if (k == '#') {
        if (inputBuffer.length() > 0) {
          changePassword(inputBuffer);
          Serial.println(F("User password updated ✅"));
        }
        inputBuffer = "";
        mode = MODE_NORMAL;
      } else {
        inputBuffer += k;
        Serial.print(F("New pass: "));
        Serial.println(inputBuffer);
      }
    }
  } else if (mode == MODE_ADMIN_WRITE_RFID) {
    if (k == '*') {
      mode = MODE_NORMAL;
      Serial.println(F("Cancelled. Back to Normal Mode."));
    } else if (mfrc522.PICC_IsNewCardPresent() && mfrc522.PICC_ReadCardSerial()) {
      byte writeData[16] = {0};
      strncpy((char*)writeData, RFID_TOKEN, 16);
      if (rfidWriteBlock(4, writeData, key)) {
        Serial.println(F("RFID Card Authorized ✅"));
      } else {
        Serial.println(F("RFID Write Failed ❌"));
      }
      mfrc522.PICC_HaltA();
      mfrc522.PCD_StopCrypto1();
      mfrc522.PCD_Init();
      delay(400);
      mode = MODE_NORMAL;
    }
  } else if (mode == MODE_ADMIN_CLEAR_RFID) {
    if (k == '*') {
      mode = MODE_NORMAL;
      Serial.println(F("Cancelled. Back to Normal Mode."));
    } else if (mfrc522.PICC_IsNewCardPresent() && mfrc522.PICC_ReadCardSerial()) {
      byte zeroData[16] = {0};
      if (rfidWriteBlock(4, zeroData, key)) {
        Serial.println(F("RFID Card De-authorized ✅"));
      } else {
        Serial.println(F("RFID Clear Failed ❌"));
      }
      mfrc522.PICC_HaltA();
      mfrc522.PCD_StopCrypto1();
      mfrc522.PCD_Init();
      delay(400);
      mode = MODE_NORMAL;
    }
  }
  delay(2);
}
