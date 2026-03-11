#!/bin/bash
# ─────────────────────────────────────────────────────────────
# Red Alert Display — Raspberry Pi Setup Script
# Run as the 'pi' user: bash setup.sh
# ─────────────────────────────────────────────────────────────

set -e  # Exit on any error

INSTALL_DIR="/home/pi/red-alert-display"
SERVICE_NAME="red-alert"

echo ""
echo "🚨 Red Alert Display — Setup"
echo "────────────────────────────"

# ── 1. Install Node.js 18 ────────────────────────────────────
echo ""
echo "▶ Step 1: Installing Node.js 18..."
curl -fsSL https://deb.nodesource.com/setup_18.x | sudo -E bash -
sudo apt-get install -y nodejs
echo "   Node.js $(node --version) installed."

# ── 2. Create project directory & copy files ────────────────
echo ""
echo "▶ Step 2: Setting up project directory at $INSTALL_DIR..."
mkdir -p "$INSTALL_DIR"

# Copy project files from the same directory as this script
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
for f in server.js display.html package.json red-alert.service; do
  if [ -f "$SCRIPT_DIR/$f" ]; then
    cp "$SCRIPT_DIR/$f" "$INSTALL_DIR/$f"
    echo "   Copied $f"
  else
    echo "   ⚠️  Warning: $f not found next to setup.sh — skipping"
  fi
done

# ── 3. Install npm dependencies ──────────────────────────────
echo ""
echo "▶ Step 3: Installing npm dependencies..."
cd "$INSTALL_DIR"
npm install
echo "   Dependencies installed."

# ── 4. Install & enable systemd service ─────────────────────
echo ""
echo "▶ Step 4: Installing systemd service..."
sudo cp "$INSTALL_DIR/red-alert.service" /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable "$SERVICE_NAME"
sudo systemctl restart "$SERVICE_NAME"
echo "   Service enabled and started."

# ── 5. Set up Chromium kiosk autostart ──────────────────────
echo ""
echo "▶ Step 5: Configuring Chromium kiosk autostart..."
mkdir -p /home/pi/.config/autostart
cat > /home/pi/.config/autostart/red-alert-kiosk.desktop << 'EOF'
[Desktop Entry]
Type=Application
Name=Red Alert Kiosk
Exec=chromium-browser --kiosk --noerrdialogs --disable-infobars --incognito http://localhost:3000
X-GNOME-Autostart-enabled=true
EOF
echo "   Kiosk autostart configured."

# ── 6. Disable screen blanking ───────────────────────────────
echo ""
echo "▶ Step 6: Disabling screen blanking..."
mkdir -p /home/pi/.config/autostart
cat > /home/pi/.config/autostart/no-screensaver.desktop << 'EOF'
[Desktop Entry]
Type=Application
Name=Disable Screensaver
Exec=bash -c "xset s off; xset -dpms; xset s noblank"
X-GNOME-Autostart-enabled=true
EOF
echo "   Screen blanking disabled."

# ── Done ─────────────────────────────────────────────────────
echo ""
echo "✅ Setup complete!"
echo ""
echo "   Service status:"
sudo systemctl status "$SERVICE_NAME" --no-pager | head -5
echo ""
echo "   To check logs:    sudo journalctl -u $SERVICE_NAME -f"
echo "   To test now:      open Chromium → http://localhost:3000"
echo ""
echo "   Reboot to launch the full kiosk display:"
echo "   sudo reboot"
echo ""
