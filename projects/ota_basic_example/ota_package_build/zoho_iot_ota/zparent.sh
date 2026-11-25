#!/bin/bash
# Result of the OTA, read back by the application after it restarts. Kept outside /tmp
STATUS_FILE="/zoho_iot_ota_status.txt"

STAGING_DIR="$1"
CORRELATION_ID="$2"
PACKAGE_DIR="$STAGING_DIR/zoho_iot_ota"

# Define variables
# Your application name
APPLICATION_NAME=ota_basic
# Your application directory path
APPLICATION_PATH=/home/admin/ota_basic
# time to sleep after service restart
SLEEP_TIME=20

if [ -z "$STAGING_DIR" ] || [ ! -d "$STAGING_DIR" ]; then
    echo "Staging directory argument missing or invalid"
    exit 1
fi

LOG_DIR="/var/log/zoho-iot"
LOG_FILE="$LOG_DIR/zoho_ota_parent.log"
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
log_message "Parent Script execution started."

#Check if the service file exists
log_message "Checking service file"
if [ ! -f "/etc/systemd/system/$APPLICATION_NAME.service" ]; then
    log_message "Service file not found"
    echo "$APPLICATION_NAME.service not found"
    log_message "Parent Script execution ended."
    exit 1
fi

#Check if the application exists
if [ ! -f "$APPLICATION_PATH/$APPLICATION_NAME" ]; then
    log_message "$APPLICATION_NAME not found"
    echo "$APPLICATION_PATH/$APPLICATION_NAME not found"
    log_message "Parent Script execution ended."
    exit 1
fi

#Check if the application exists in ota package
if [ ! -f "$PACKAGE_DIR/$APPLICATION_NAME" ]; then
    log_message "$PACKAGE_DIR/$APPLICATION_NAME not found"
    echo "$PACKAGE_DIR/$APPLICATION_NAME not found"
    log_message "Parent Script execution ended."
    exit 1
fi

#check sleep time is a number
if ! [[ "$SLEEP_TIME" =~ ^[0-9]+$ ]]; then
    log_message "SLEEP_TIME is not a number"
    echo "SLEEP_TIME is not a number"
    log_message "Parent Script execution ended."
    exit 1
fi

# Command to update the application name
sed_command="sed -i \"s/APPLICATION_NAME=.*/APPLICATION_NAME=$APPLICATION_NAME/g\" $PACKAGE_DIR/zupdate.sh"
# Execute the command
eval "$sed_command"
# Check the status
if [ ! $? -eq 0 ]; then
    echo "Failed to update application name"
    log_message "Failed to update application name"
    log_message "Parent Script execution ended."
    exit 1
fi


#Command to update the application path
sed_command="sed -i \"s@APPLICATION_PATH=.*@APPLICATION_PATH=$APPLICATION_PATH@g\" $PACKAGE_DIR/zupdate.sh"
# Execute the command
eval "$sed_command"
# Check the status
if [ ! $? -eq 0 ]; then
    echo "Failed to update application path"
    log_message "Failed to update application path"
    log_message "Parent Script execution ended."
    exit 1
fi

# Command to update the sleep time
sed_command="sed -i \"s/SLEEP_TIME=.*/SLEEP_TIME=$SLEEP_TIME/g\" $PACKAGE_DIR/zupdate.sh"
# Execute the command
eval "$sed_command"
# Check the status
if [ ! $? -eq 0 ]; then
    echo "Failed to update sleep time"
    log_message "Failed to update sleep time"
    log_message "Parent Script execution ended."
    exit 1
fi


sed_command="sed -i \"s@STAGING_DIR=.*@STAGING_DIR=$STAGING_DIR@g\" $PACKAGE_DIR/zupdate.sh"
eval "$sed_command"
if [ ! $? -eq 0 ]; then
    echo "Failed to update staging directory"
    log_message "Failed to update staging directory"
    log_message "Parent Script execution ended."
    exit 1
fi

# Remove the file if it exists
if [ -f "$STATUS_FILE" ]; then
    rm "$STATUS_FILE"
fi

log_message "Creating status file"
# Create the file
touch "$STATUS_FILE"

log_message "Appending correlation_id to status file"
# Append the correlation_id to the file
echo "$CORRELATION_ID" >> "$STATUS_FILE"
sync
log_message "Correlation_id : $CORRELATION_ID"

# Ensure zupdate.sh is executable
chmod +x "$PACKAGE_DIR/zupdate.sh"
chmod 0644 "$PACKAGE_DIR/zoho_iot_ota.service"

sed -i "s@^ExecStart=.*@ExecStart= $PACKAGE_DIR/zupdate.sh@" "$PACKAGE_DIR/zoho_iot_ota.service"
sed -i "s@^WorkingDirectory=.*@WorkingDirectory= $PACKAGE_DIR@" "$PACKAGE_DIR/zoho_iot_ota.service"

log_message "Starting zoho_iot_ota.service"
cp "$PACKAGE_DIR/zoho_iot_ota.service" /etc/systemd/system/
systemctl daemon-reload
systemctl start zoho_iot_ota.service

# Log message indicating zoho_iot_ota.service has been started
log_message "zoho_iot_ota.service started."

# Log script execution end
log_message "Parent Script execution ended."   