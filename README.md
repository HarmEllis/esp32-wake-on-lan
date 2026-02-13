# ESP32 Wake-on-LAN

A self-hosted Wake-on-LAN controller using an ESP32 and a Progressive Web App.

**Live App:** [https://harmellis.github.io/esp32-wake-on-lan/](https://harmellis.github.io/esp32-wake-on-lan/)

Flash firmware via USB, configure WiFi over serial (Improv protocol), then wake machines from any browser on your LAN or VPN.

## Architecture

| Component | Technology |
|-----------|-----------|
| Firmware | ESP-IDF 5.3, C, FreeRTOS |
| Communication | REST API over HTTP |
| Auth | HMAC-SHA256 challenge/response, session tokens |
| WiFi Provisioning | Improv WiFi Serial |
| Web App | Preact + Vite + TypeScript (PWA) |
| Hosting | GitHub Pages (HTTPS) |
| Discovery | mDNS (`esp32-wol.local`) + manual IP |

## Quick Start

### 1. Flash Firmware

Open the PWA and use the **Flash** page to flash firmware via USB (Web Serial).

### 2. Configure WiFi

After flashing, click **Set up WiFi** to provision WiFi via the Improv Serial protocol.
The ESP32 connects to your network and reports its IP address.

### 3. Connect & Authenticate

Enter the device IP in the **Setup** page. Set a Pre-Shared Key (PSK) to secure the device.

### 4. Add Targets & Wake

Add MAC addresses of machines you want to wake. Press **Wake** to send magic packets.

## REST API

All endpoints are at `http://<device-ip>/api/v1/`.

| Method | Path | Auth | Description |
|--------|------|------|-------------|
| GET | `/health` | No | Status, uptime, RSSI, free heap, IP |
| POST | `/auth/challenge` | No | Get challenge nonce |
| POST | `/auth/login` | No | HMAC login, returns session token |
| GET | `/targets` | Yes | List all WoL targets |
| POST | `/targets` | Yes | Add target `{name, mac}` |
| PUT | `/targets/:id` | Yes | Update target |
| DELETE | `/targets/:id` | Yes | Delete target |
| POST | `/wol/:id` | Yes | Wake specific target |
| POST | `/wol/all` | Yes | Wake all targets |
| GET | `/settings` | Yes | Device hostname, WiFi SSID, IP |
| PUT | `/settings/wifi` | Yes | Update WiFi credentials |
| PUT | `/settings/psk` | Yes | Change PSK |

Auth: `Authorization: Bearer <token>` header on protected endpoints.

## Factory Reset

Hold the **BOOT** button (GPIO 0) for 10 seconds to erase all stored data (WiFi credentials, PSK, targets) and reboot to a clean state. The LED provides feedback:

- **2 seconds**: Fast blink warning — release to cancel
- **10 seconds**: Reset confirmed — LED goes solid, NVS is erased, device reboots

After reset, re-flash or re-provision WiFi and set a new PSK.

## Development

### Firmware

```bash
cd firmware
idf.py set-target esp32
idf.py build
idf.py flash
```

Requires ESP-IDF 5.3. Use the devcontainer for a pre-configured environment.

### Web App

```bash
cd webapp
npm install
npm run dev
```

### VPN Usage

The PWA works over VPN. Chrome's Local Network Access (142+) classifies by destination IP space, not subnet. Enter the ESP32's VPN-accessible IP directly in the Setup page (mDNS won't work over VPN).

## Security Model

- **HMAC-SHA256 challenge/response**: PSK never sent over the wire
- **Session tokens**: 4 concurrent sessions, 1-hour expiry, LRU eviction
- **Rate limiting**: 5 failures in 60s triggers 5-minute lockout
- **CORS**: Allows all origins (device is on private network)
- **No TLS on ESP32**: Relies on Chrome Local Network Access for HTTPS-to-HTTP permission. Acceptable for LAN/VPN device control.

## Project Structure

```
firmware/
  main/
    main.c          # App entry point
    storage.c/h     # NVS storage (WiFi, targets, config)
    led.c/h         # LED status indicator
    wifi.c/h        # WiFi STA with reconnect
    wol.c/h         # Wake-on-LAN magic packets
    improv.c/h      # Improv WiFi Serial provisioning
    auth.c/h        # HMAC auth + session management
    http_server.c/h # REST API (12 endpoints)
webapp/
  src/
    components/
      Dashboard.tsx        # Main screen: target list + wake buttons
      TargetManager.tsx    # CRUD for MAC targets
      DeviceSetup.tsx      # IP entry + PSK authentication
      WifiProvisioning.tsx # Improv WiFi Serial flow
      FirmwareFlash.tsx    # USB firmware flashing
      Settings.tsx         # Device info, WiFi/PSK management
    utils/
      api.ts     # HTTP client with HMAC auth
      storage.ts # localStorage for endpoint/token/PSK
      nav.ts     # Preact router navigation
    types/
      api.ts     # TypeScript interfaces
```
