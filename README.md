# 🚨 Red Alert Display — Raspberry Pi 3A+ Setup Guide

## What You'll Build

A full-screen red alert display on your HDMI monitor powered by a Raspberry Pi 3A+.
- **Idle screen**: shows the current time and a "connected" status dot
- **Alert screen**: flashing red border, alert type + icon, list of alerted cities, a countdown timer to shelter, and Hebrew instructions

---

## Requirements

- Raspberry Pi 3A+ running **Raspberry Pi OS (32-bit, Desktop)**
- HDMI display connected
- Internet connection (Wi-Fi or Ethernet)
- Node.js installed on the Pi

---

## Step 1 — Install Node.js on the Pi

```bash
curl -fsSL https://deb.nodesource.com/setup_18.x | sudo -E bash -
sudo apt-get install -y nodejs
node --version   # should print v18.x.x
```

---

## Step 2 — Copy the project to the Pi

Transfer the `red-alert-display/` folder to your Pi (replace `192.168.x.x` with your Pi's IP):

```bash
scp -r red-alert-display/ pi@192.168.x.x:/home/pi/
```

Or clone / copy manually via USB.

---

## Step 3 — Install dependencies

```bash
cd /home/pi/red-alert-display
npm install
```

---

## Step 4 — Test it manually

```bash
node server.js
```

You should see:
```
🚨 Red Alert Display running at http://localhost:3000
   Polling every 5s...
```

Open Chromium on the Pi and navigate to `http://localhost:3000` — you should see the idle screen.

---

## Step 5 — Auto-start the server on boot (systemd)

```bash
sudo cp /home/pi/red-alert-display/red-alert.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable red-alert
sudo systemctl start red-alert

# Check it's running:
sudo systemctl status red-alert
```

---

## Step 6 — Auto-launch Chromium in kiosk mode on boot

This opens Chromium full-screen automatically when the Pi desktop loads.

```bash
mkdir -p /home/pi/.config/autostart
nano /home/pi/.config/autostart/red-alert-kiosk.desktop
```

Paste the following:

```ini
[Desktop Entry]
Type=Application
Name=Red Alert Kiosk
Exec=chromium-browser --kiosk --noerrdialogs --disable-infobars --incognito http://localhost:3000
X-GNOME-Autostart-enabled=true
```

Save (Ctrl+X → Y → Enter) and reboot:

```bash
sudo reboot
```

The Pi will boot directly into the full-screen alert display.

---

## Step 7 — Disable screen blanking (optional but recommended)

Prevent the monitor from going to sleep:

```bash
sudo nano /etc/lightdm/lightdm.conf
```

Under `[Seat:*]`, add or edit:
```
xserver-command=X -s 0 -dpms
```

Or add to your autostart:
```bash
xset s off
xset -dpms
xset s noblank
```

---

## File Overview

| File | Purpose |
|------|---------|
| `server.js` | Node.js server — polls Pikud Haoref API, pushes alerts via WebSocket |
| `display.html` | Full-screen browser UI — idle screen + alert screen |
| `package.json` | Node.js dependencies |
| `red-alert.service` | Systemd service to auto-start server on boot |
| `chromium-kiosk.autostart` | Reference config for Chromium kiosk autostart |

---

## Troubleshooting

**Server won't start / API unreachable**
The Pikud Haoref API is only accessible from within Israel. Make sure your Pi has an Israeli IP address.

**Chromium won't open full-screen**
Make sure the Pi is configured to auto-login to the desktop (Raspberry Pi Configuration → System → Auto Login).

**Check server logs:**
```bash
sudo journalctl -u red-alert -f
```

---

## Customisation

- **Poll interval**: change `POLL_INTERVAL_MS` in `server.js` (default: 5000ms)
- **Countdown times**: edit the `shelter` values in `ALERT_META` in `display.html`
- **City filter**: add a `MY_CITY` constant in `server.js` and only broadcast when your city appears in `alert.cities`
- **Sound**: add an `<audio>` element in `display.html` and call `.play()` in `showAlert()`
