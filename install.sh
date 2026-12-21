#!/usr/bin/env bash
# Builds THREADFORGE and adds it to the Kali app menu (and the Desktop).
# Usage: ./install.sh            install
#        ./install.sh --remove   uninstall the launcher
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
MENU="$HOME/.local/share/applications/threadforge.desktop"
DESK="$(xdg-user-dir DESKTOP 2>/dev/null || echo "$HOME/Desktop")/threadforge.desktop"

if [ "$1" == "--remove" ]; then
    rm -f "$MENU" "$DESK"
    echo "Launcher removed."
    exit 0
fi

cd "$DIR"
chmod +x launch-browser.sh test.sh
if pkg-config --exists gtk+-3.0 webkit2gtk-4.1; then
    make -s server app
    EXEC="$DIR/threadforge"
    echo "Built native desktop app."
else
    make -s server
    EXEC="$DIR/launch-browser.sh"
    echo "WebKitGTK not found, using browser mode."
    echo "For the native window: sudo apt install libwebkit2gtk-4.1-dev && ./install.sh"
fi

mkdir -p "$(dirname "$MENU")"
cat > "$MENU" <<EOF
[Desktop Entry]
Type=Application
Name=THREADFORGE
Comment=Multithreaded pthread HTTP server with live dashboard
Exec=$EXEC
Path=$DIR
Icon=$DIR/www/icon.png
Terminal=false
Categories=Development;System;
StartupWMClass=threadforge
EOF
chmod +x "$MENU"

if [ -d "$(dirname "$DESK")" ]; then
    cp "$MENU" "$DESK"
    chmod +x "$DESK"
    # Xfce asks before running unknown launchers; mark it trusted.
    gio set "$DESK" metadata::trusted true 2>/dev/null || true
fi
update-desktop-database "$(dirname "$MENU")" 2>/dev/null || true
echo "Installed. Open THREADFORGE from the app menu (Development) or the Desktop."
