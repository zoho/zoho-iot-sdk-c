#!/bin/bash
# Result of the OTA, read back by the application after it restarts. Kept outside /tmp
STATUS_FILE="/zoho_iot_ota_status.txt"

# Variables are defined in the parent script
APPLICATION_NAME=
APPLICATION_PATH=
SLEEP_TIME=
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

#Function to end the script
end_script() {
    log_message "Zoho ota Service execution ended."
    if [ -n "$STAGING_DIR" ]; then
        rm -rf "$STAGING_DIR"
    fi
    rm -rf /etc/systemd/system/zoho_iot_ota.service
    exit 0
}

#function to start the service
start_service() {
    systemctl start "$APPLICATION_NAME.service"
    log_message "Started $APPLICATION_NAME.service"
}

# Log script execution start
log_message "zoho ota Service execution started."

#define sleep 2 seconds for zparent.sh to end
sleep 2

# Stop the service
systemctl stop "$APPLICATION_NAME.service"
log_message "Stopped $APPLICATION_NAME.service"

# Sleep for some time to check if the service is stopped
sleep 2
#check if the service is stopped
if [ "$(systemctl is-active "$APPLICATION_NAME.service")" = "active" ]; then
    log_message "OTA failed"
    echo "fail" >> "$STATUS_FILE"
    echo "OTA failed" >> "$STATUS_FILE"
    sync
    end_script
fi

# Rename the application required for rollback
log_message "Taking backup of $APPLICATION_NAME for rollback"
mv "$APPLICATION_PATH/$APPLICATION_NAME" "$APPLICATION_PATH/$APPLICATION_NAME.backup"

# Copy the new application to the application directory.
log_message "Copying new $APPLICATION_NAME"
cp "$STAGING_DIR/zoho_iot_ota/$APPLICATION_NAME" "$APPLICATION_PATH/"

# Restart the service
start_service

# Sleep for some time to check if the service is active
sleep "$SLEEP_TIME"

# Check if the service is active
if [ "$(systemctl is-active "$APPLICATION_NAME.service")" = "active" ]; then

    # Write "success" to the file
    log_message "OTA successfull"
    echo "success" >> "$STATUS_FILE"
    echo "OTA successfull" >> "$STATUS_FILE"
    sync

    # Remove the backup application
    log_message "Removing backup $APPLICATION_NAME"
    rm "$APPLICATION_PATH/$APPLICATION_NAME.backup"
else
    # Write "fail" to the file
    log_message "OTA failed rolling back"
    echo "fail" >> "$STATUS_FILE"
    echo "OTA failed rolling back" >> "$STATUS_FILE"
    sync
    
    # Roll back the application
    rm "$APPLICATION_PATH/$APPLICATION_NAME"
    mv "$APPLICATION_PATH/$APPLICATION_NAME.backup" "$APPLICATION_PATH/$APPLICATION_NAME"

    # Restart the service
    log_message "Start roll back file"
    start_service
fi


# Log script execution end
end_script