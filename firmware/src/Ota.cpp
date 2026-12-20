#include "Ota.h"

#include <ArduinoOTA.h>
#include <WiFi.h>
#include <esp_ota_ops.h>

#include "StatusLed.h"
#include "config.h"

// Arduino-ESP32 marks a pending image valid during init unless this returns true (the
// prebuilt bootloader has CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE). We confirm it ourselves,
// once the image has shown it can still be reached for the next update.
extern "C" bool verifyRollbackLater() { return true; }

namespace ota {
namespace {

bool started = false;
bool pendingVerify = false;
uint32_t wifiUpSinceMs = 0;  // 0 = not connected
volatile bool updating = false;

void confirm(const char *why) {
  if (!pendingVerify) return;
  if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) {
    pendingVerify = false;
    Serial.printf("[ota] new firmware confirmed (%s)\n", why);
  } else {
    Serial.println("[ota] could not mark the firmware valid");
  }
}

void startListener(const char *hostname) {
  ArduinoOTA.setHostname(hostname);  // mDNS: <hostname>.local
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.onStart([] {
    // Reaching us for an update is exactly what confirmation is meant to prove. It also
    // keeps the image valid before a further update replaces the other slot.
    confirm("an update started");
    updating = true;
    statusled::set(statusled::Pattern::Updating);  // the loop is blocked until it ends
    Serial.println("[ota] receiving firmware...");
  });
  ArduinoOTA.onProgress([](unsigned int done, unsigned int total) {
    static unsigned int lastPct = 101;
    const unsigned int pct = total ? done * 100 / total : 0;
    if (pct / 10 != lastPct / 10) Serial.printf("[ota] %u%%\n", pct);
    lastPct = pct;
  });
  ArduinoOTA.onEnd([] { Serial.println("[ota] done, rebooting"); });
  ArduinoOTA.onError([](ota_error_t e) {
    updating = false;  // the main loop restores the LED pattern
    Serial.printf("[ota] failed (error %u); still running the current firmware\n", (unsigned)e);
  });
  ArduinoOTA.begin();
  started = true;
  Serial.printf("[ota] listening as %s.local\n", hostname);
}

const char *gHostname = nullptr;

}  // namespace

void begin(const char *hostname) {
  gHostname = hostname;
  const esp_partition_t *running = esp_ota_get_running_partition();
  esp_ota_img_states_t state;
  pendingVerify = running && esp_ota_get_state_partition(running, &state) == ESP_OK &&
                  state == ESP_OTA_IMG_PENDING_VERIFY;
  Serial.printf("[ota] running from %s%s\n", running ? running->label : "?",
                pendingVerify ? ", new firmware pending confirmation" : "");
}

void loop(uint32_t now) {
  const bool wifiUp = WiFi.status() == WL_CONNECTED;
  if (!wifiUp) {
    wifiUpSinceMs = 0;
  } else if (wifiUpSinceMs == 0) {
    wifiUpSinceMs = now ? now : 1;
  }

  // The UDP listener is bound to any address and mDNS follows the interface, so it only
  // needs starting once; it survives Wi-Fi reconnects.
  if (!started && wifiUp) startListener(gHostname);
  if (started) ArduinoOTA.handle();  // blocks for the whole transfer during an update

  if (pendingVerify) {
    if (wifiUpSinceMs && now - wifiUpSinceMs >= OTA_CONFIRM_AFTER_MS) {
      confirm("Wi-Fi up long enough");
    } else if (now >= OTA_ROLLBACK_AFTER_MS) {
      Serial.println("[ota] new firmware never got onto Wi-Fi; rolling back to the previous one");
      Serial.flush();
      esp_ota_mark_app_invalid_rollback_and_reboot();  // only returns if there's nothing to go back to
      Serial.println("[ota] rollback impossible (no previous firmware); keeping this one");
      pendingVerify = false;
    }
  }
}

bool busy() { return updating; }

}  // namespace ota
