#pragma once

#include <Arduino.h>

// Over-the-air firmware updates on the local network (ArduinoOTA / espota, password
// protected), plus rollback protection for a freshly updated image. See DESIGN.md
// section 5.10.
//
// A new image boots in the "pending verify" state. It is marked valid once it has been
// connected to Wi-Fi for OTA_CONFIRM_AFTER_MS, or as soon as another OTA starts (it was
// reachable). If it reboots before that, the bootloader goes back to the previous image;
// if it runs OTA_ROLLBACK_AFTER_MS without qualifying, it rolls back itself.
namespace ota {

void begin(const char *hostname);  // call once in setup(), before Wi-Fi connects
void loop(uint32_t now);           // call every loop; starts the listener once Wi-Fi is up
bool busy();                       // an update is being received

}  // namespace ota
