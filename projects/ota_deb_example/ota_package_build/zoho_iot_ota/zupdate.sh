#!/bin/bash
# Result of the OTA, read back by the application after it restarts. Kept outside /tmp
STATUS_FILE="/zoho_iot_ota_status.txt"

# Variables are defined in the parent script
PACKAGE_NAME=
STAGING_DIR=

LOG_DIR="/var/log/zoho-iot"
LOG_FILE="$LOG_DIR/zoho_ota_update.log"
if [ -L "$LOG_DIR" ] || { [ -e "$LOG_DIR" ] && [ ! -d "$LOG_DIR" ]; } \
   || ! (umask 077; mkdir -p "$LOG_DIR") \
   || ! chown root:root "$LOG_DIR" || ! chmod 700 "$LOG_DIR"; then
    LOG_FILE="/dev/null"
fi
if [ "$LOG_FILE" != "/dev/null" ]; then
    rm -f "$LOG_FILE"
    (umask 077; : > "$LOG_FILE")
fi

# Function to log messages
log_message() {
    local timestamp=$(date +"%Y-%m-%d %H:%M:%S")
    echo "[$timestamp] $1" >> "$LOG_FILE"
} 

# Log script execution start
log_message "zoho ota Service execution started."

# Stop the application
log_message "Stopping zoho_iot_deb.service"
systemctl stop zoho_iot_deb.service

#install application.
dpkg -i "$STAGING_DIR/zoho_iot_ota/$PACKAGE_NAME" >> "$LOG_FILE" 2>&1

# Check the installation status
if [ $? -eq 0 ]; then
    log_message "OTA successfull"
    echo "success" >> "$STATUS_FILE"
    echo "OTA successfull" >> "$STATUS_FILE"
    sync
else
    log_message "OTA fail"
    echo "fail" >> "$STATUS_FILE"
    echo "OTA failed" >> "$STATUS_FILE"
    sync
fi
# Start the application
log_message "Starting zoho_iot_deb.service"
systemctl start zoho_iot_deb.service

# Log script execution end
log_message "Zoho ota Service execution ended."
if [ -n "$STAGING_DIR" ]; then
    rm -rf "$STAGING_DIR"
fi
rm -rf /etc/systemd/system/zoho_iot_ota.service
exit 0