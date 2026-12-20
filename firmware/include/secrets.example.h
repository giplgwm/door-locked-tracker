// Copy this file to include/secrets.h and fill in your values.
// secrets.h is git-ignored so your Wi-Fi password never gets committed.
#pragma once

#define WIFI_SSID     "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"

// Full URL of the C# server's ingest endpoint. Use the PC's LAN IP (give the PC
// a DHCP reservation in your router so it doesn't change). The server must listen
// on 0.0.0.0 / the LAN IP, not just localhost, and Windows Firewall must allow
// inbound traffic on the port.
#define SERVER_URL "http://192.168.1.50:5000/api/door/readings"

// Optional shared secret sent as the "X-Api-Key" header. Leave empty to omit.
#define API_KEY ""
