#include "zoho_iot_client.h"
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <ctype.h>
#include <spawn.h>
#include <sys/wait.h>
#include <pthread.h>
#include <time.h>

extern char **environ;
#if defined(Z_SECURE_CONNECTION)
#if defined(EMBED_MODE)
#include "zclient_certificates.h"
#endif
#endif

//version will be sent in the telemetry as dummy data
#define VERSION "1.0.0"
volatile int ctrl_flag = 0;

// Zoho client struct to handle the Communication with the HUB
ZohoIOTclient client;

#define MQTT_USER_NAME "<MQTT User Name>"
#define MQTT_PASSWORD "<MQTT Password/Token>"

// Frequency in which the data needs to be published
#define POLL_FREQUENCY 5 // publish data every 5 sec

//Adjust the size based on the expected terminal output
#define SHELL_MAX_BUFFER_SIZE 5120


int executeCommand(char *const argv[], char *response, size_t responseSize)
{
    int pipefd[2];
    pid_t pid;
    posix_spawn_file_actions_t fa;

    if (response == NULL || responseSize == 0)
    {
        return -1;
    }
    response[0] = '\0';
    if (pipe(pipefd) != 0)
    {
        snprintf(response, responseSize, "Error creating pipe");
        return -1;
    }
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&fa, pipefd[0]);
    posix_spawn_file_actions_addclose(&fa, pipefd[1]);
    int rc = posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(pipefd[1]);
    if (rc != 0)
    {
        snprintf(response, responseSize, "Error starting %s: %s", argv[0], strerror(rc));
        close(pipefd[0]);
        return -1;
    }

    size_t used = 0;
    char discard[256];
    for (;;)
    {
        ssize_t n;
        if (used < responseSize - 1)
        {
            n = read(pipefd[0], response + used, responseSize - 1 - used);
            if (n > 0)
            {
                used += (size_t)n;
            }
        }
        else
        {
            n = read(pipefd[0], discard, sizeof(discard)); // drain so the child never blocks
        }
        if (n > 0 || (n < 0 && errno == EINTR))
        {
            continue;
        }
        break;
    }
    response[used] = '\0';
    close(pipefd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
    {
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -1;
}

// OTA will be executed in the following sequence
// 1. Download the package from the given url
// 2. Validate the hash of the downloaded package(optional)
// 3. Extract the package
// 4. Execute the zparent.sh
// 5. Publish the OTA acknowledgment message

#define OTA_MAX_URL_LEN 2048
#define OTA_MAX_HASH_LEN 128

#define OTA_DOWNLOAD_DIR_TEMPLATE "/tmp/zoho_iot_ota.XXXXXX"
static char downloadDir[sizeof(OTA_DOWNLOAD_DIR_TEMPLATE)] = "";
static char packagePath[sizeof(OTA_DOWNLOAD_DIR_TEMPLATE) + 16] = "";

static void cleanupDownload(void)
{
    if (downloadDir[0] == '\0')
    {
        return;
    }
    unlink(packagePath);
    rmdir(downloadDir);
    downloadDir[0] = '\0';
    packagePath[0] = '\0';
}

// Downloading the package from the given url
int downloadPackage(char *url, char *response, size_t responseSize)
{
    if (url == NULL || strlen(url) <= 0)
    {
        log_error("OTA url null");
        snprintf(response, responseSize, "OTA url is null");
        return -1;
    }
    if (strlen(url) > OTA_MAX_URL_LEN)
    {
        log_error("OTA url too long");
        snprintf(response, responseSize, "OTA url is too long");
        return -1;
    }
    // The package is executed as root, so it must not travel over cleartext http://
    if (strncmp(url, "https://", 8) != 0)
    {
        log_error("OTA url must use https");
        snprintf(response, responseSize, "OTA url must start with https://");
        return -1;
    }
    for (const char *p = url; *p != '\0'; p++)
    {
        if (!isgraph((unsigned char)*p))
        {
            log_error("OTA url contains invalid characters");
            snprintf(response, responseSize, "OTA url contains invalid characters");
            return -1;
        }
    }

    cleanupDownload();
    snprintf(downloadDir, sizeof(downloadDir), "%s", OTA_DOWNLOAD_DIR_TEMPLATE);
    if (mkdtemp(downloadDir) == NULL)
    {
        downloadDir[0] = '\0';
        snprintf(response, responseSize, "Failed to create OTA download directory");
        return -1;
    }
    snprintf(packagePath, sizeof(packagePath), "%s/package.tar.gz", downloadDir);

    char *argv[] = {"wget", "--max-redirect=0", "-O", packagePath, url, NULL};
    log_debug("Downloading : %s", url);
    return executeCommand(argv, response, responseSize);
}

static int isHexString(const char *s, size_t maxLen)
{
    size_t len = (s == NULL) ? 0 : strlen(s);
    return len > 0 && len <= maxLen && strspn(s, "0123456789abcdefABCDEF") == len;
}

// Validating the hash of the downloaded package
int validateHash(const char *expectedHash, char *response, size_t responseSize)
{
    log_debug("Validating hash");
    if (!isHexString(expectedHash, OTA_MAX_HASH_LEN))
    {
        snprintf(response, responseSize, "Invalid hash received");
        return -1;
    }
    char output[SHELL_MAX_BUFFER_SIZE];
    char *argv[] = {"openssl", "sha256", packagePath, NULL};
    if (executeCommand(argv, output, sizeof(output)) != 0)
    {
        snprintf(response, responseSize, "Error calculating hash");
        return -1;
    }
    char *eq = strrchr(output, '=');
    if (eq == NULL)
    {
        snprintf(response, responseSize, "Error calculating hash");
        return -1;
    }
    char *h = eq + 1;
    while (*h == ' ')
    {
        h++;
    }
    size_t n = strspn(h, "0123456789abcdefABCDEF");
    if (n == 0 || n > OTA_MAX_HASH_LEN)
    {
        snprintf(response, responseSize, "Error calculating hash");
        return -1;
    }
    char hash[OTA_MAX_HASH_LEN + 1];
    memcpy(hash, h, n);
    hash[n] = '\0';
    if (strcasecmp(hash, expectedHash) != 0)
    {
        snprintf(response, responseSize, "Hash mismatch: expected %s, got %s", expectedHash, hash);
        return -1;
    }
    return 0;
}

// Package contents are extracted here
#define OTA_STAGING_TEMPLATE "/root/.zoho_ota_staging.XXXXXX"

#define OTA_STAGING_BUFSZ sizeof(OTA_STAGING_TEMPLATE)

static void removeStagingDir(const char *stagingDir)
{
    if (stagingDir[0] == '\0')
    {
        return;
    }
    char scratch[256];
    char *argv[] = {"rm", "-rf", (char *)stagingDir, NULL};
    executeCommand(argv, scratch, sizeof(scratch));
}

int extractPackage(char *stagingDir, char *response, size_t responseSize)
{
    log_debug("Extracting package");
    snprintf(stagingDir, OTA_STAGING_BUFSZ, "%s", OTA_STAGING_TEMPLATE);
    if (mkdtemp(stagingDir) == NULL)
    {
        stagingDir[0] = '\0';
        snprintf(response, responseSize, "Failed to create OTA staging directory");
        return -1;
    }

    char *tarArgv[] = {"tar", "-xzf", packagePath, "-C", stagingDir, "--no-same-owner", "--no-same-permissions", NULL};
    if (executeCommand(tarArgv, response, responseSize) != 0)
    {
        return -1;
    }
    char *chownArgv[] = {"chown", "-R", "root:root", stagingDir, NULL};
    if (executeCommand(chownArgv, response, responseSize) != 0)
    {
        return -1;
    }
    char *chmodArgv[] = {"chmod", "-R", "go-rwx", stagingDir, NULL};
    return executeCommand(chmodArgv, response, responseSize);
}

// Executing the zparent.sh for OTA.
int executeOTA(char *stagingDir, char *correlation_id, char *response, size_t responseSize)
{
    log_debug("Executing OTA");
    char script[OTA_STAGING_BUFSZ + 32];
    snprintf(script, sizeof(script), "%s/zoho_iot_ota/zparent.sh", stagingDir);
    char *argv[] = {script, stagingDir, correlation_id, NULL};
    return executeCommand(argv, response, responseSize);
}

static bool processOTA(char *url, char *hash, bool validity_check, char *correlation_id)
{
    //OTA will kill the existing process and start the new process, 
    //so take necessary action before starting the OTA process

    log_info("OTA url : %s", url);
    log_info("OTA hash : %s", hash ? hash : "(none)");
    log_info("OTA validity check : %d", validity_check);
    log_info("OTA correlation_id : %s", correlation_id);
    char response[SHELL_MAX_BUFFER_SIZE];
    char stagingDir[OTA_STAGING_BUFSZ] = "";
    int rc = downloadPackage(url, response, sizeof(response));
    if (rc != 0)
    {
        log_error("OTA download failed : %s", response);
        // publish OTA acknowledgment message
        zclient_publishOTAAck(&client, correlation_id, EXECUTION_FAILURE, response);
        cleanupDownload();
        return false;
    }
    if (validity_check)
    {
        // validate hash
        rc = validateHash(hash, response, sizeof(response));
        if (rc != 0)
        {
            log_error("OTA hash validation failed : %s", response);
            // publish OTA acknowledgment message
            zclient_publishOTAAck(&client, correlation_id, EXECUTION_FAILURE, response);
            // remove the downloaded package
            cleanupDownload();
            return false;
        }
    }
    rc = extractPackage(stagingDir, response, sizeof(response));
    if (rc != 0)
    {
        log_error("OTA extraction failed : %s", response);
        // publish OTA acknowledgment message
        zclient_publishOTAAck(&client, correlation_id, EXECUTION_FAILURE, response);
        // remove the downloaded package and the staging directory
        cleanupDownload();
        removeStagingDir(stagingDir);
        return false;
    }
    // remove the source package since it is extracted
    cleanupDownload();
    char parentScriptPath[OTA_STAGING_BUFSZ + 32];
    snprintf(parentScriptPath, sizeof(parentScriptPath), "%s/zoho_iot_ota/zparent.sh", stagingDir);
    // check zparent.sh exists
    if (access(parentScriptPath, F_OK) != -1)
    {
        // execute zparent.sh
        rc = executeOTA(stagingDir, correlation_id, response, sizeof(response));
        if (rc != 0)
        {
            log_error("OTA zparent.sh execution failed : %s", response);
            // publish OTA acknowledgment message
            zclient_publishOTAAck(&client, correlation_id, EXECUTION_FAILURE, response);
            // remove the staging directory
            removeStagingDir(stagingDir);
            return false;
        }
    }
    else
    {
        log_error("zparent.sh not found");
        // publish OTA acknowledgment message
        zclient_publishOTAAck(&client, correlation_id, EXECUTION_FAILURE, "zparent.sh not found in OTA package");
        // remove the staging directory
        removeStagingDir(stagingDir);
        return false;
    }
    return true;
}

//OTA_HANDOFF_HOLD_SEC to keep two updates from overlapping.
#define OTA_HANDOFF_HOLD_SEC 120
static pthread_mutex_t otaLock = PTHREAD_MUTEX_INITIALIZER;
static bool otaInProgress = false;
static bool otaHandedOff = false;
static struct timespec otaHandoffTime;

static bool otaTryBegin(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    bool ok = false;
    pthread_mutex_lock(&otaLock);
    if (otaHandedOff && (now.tv_sec - otaHandoffTime.tv_sec) >= OTA_HANDOFF_HOLD_SEC)
    {
        otaHandedOff = false;
    }
    if (!otaInProgress && !otaHandedOff)
    {
        otaInProgress = true;
        ok = true;
    }
    pthread_mutex_unlock(&otaLock);
    return ok;
}

static void otaEnd(bool handedOff)
{
    pthread_mutex_lock(&otaLock);
    otaInProgress = false;
    if (handedOff)
    {
        otaHandedOff = true;
        clock_gettime(CLOCK_MONOTONIC, &otaHandoffTime);
    }
    pthread_mutex_unlock(&otaLock);
}

// OTA Callback function
void message_OTA_handler(char *url, char *hash, bool validity_check, char *correlation_id)
{
    if (!otaTryBegin())
    {
        log_error("OTA rejected, another OTA is already in progress");
        zclient_publishOTAAck(&client, correlation_id, EXECUTION_FAILURE, "Another OTA is already in progress");
        return;
    }
    bool handedOff = processOTA(url, hash, validity_check, correlation_id);
    otaEnd(handedOff);
}

#define OTA_STATUS_FILE "/zoho_iot_ota_status.txt"

void check_OTA_state()
{
    if (access(OTA_STATUS_FILE, F_OK) != -1)
    {
        // Wait for 30 seconds to get the status file
        sleep(30);
        FILE *fp = fopen(OTA_STATUS_FILE, "r");
        if (fp == NULL)
        {
            log_error("Error in opening file");
            return;
        }

        char buffer[100];
        // Read first line of the file for correlation_id
        if (fgets(buffer, sizeof(buffer), fp) != NULL)
        {

            log_info("OTA correlation_id: %s", buffer);
            char correlation_id[100];
            strncpy(correlation_id, buffer, sizeof(correlation_id));
            // Remove newline character if present
            size_t len = strlen(correlation_id);
            if (len > 0 && correlation_id[len - 1] == '\n')
            {
                correlation_id[len - 1] = '\0';
            }

            // Read second line of the file for status
            if (fgets(buffer, sizeof(buffer), fp) != NULL)
            {
                log_info("OTA status: %s", buffer);
                // Publish OTA acknowledgment message based on status
                if (strcmp(buffer, "success\n") == 0)
                {
                    zclient_publishOTAAck(&client, correlation_id, SUCCESSFULLY_EXECUTED, "OTA update success");
                }
                else
                {
                    //Read third line of the file for response
                    if (fgets(buffer, sizeof(buffer), fp) != NULL)
                    {
                        zclient_publishOTAAck(&client, correlation_id, EXECUTION_FAILURE, buffer);
                    }
                    else
                    {
                        zclient_publishOTAAck(&client, correlation_id, EXECUTION_FAILURE, "OTA update failed");
                    }
                }
            }
            else
            {
                log_error("OTA status not found");
            }
        }
        fclose(fp);
        // Remove the status file
        remove(OTA_STATUS_FILE);
        //remove log file if required
        //remove("/var/log/zoho-iot/zoho_ota_parent.log");
        //remove("/var/log/zoho-iot/zoho_ota_update.log");
    }
}
void message_command_handler(char * topic,char * payload)
{
    log_debug("\n\n Got new command message on '%s'\n%s \n\n", topic, payload);
    log_debug("Second level Command Ack status : %d", zclient_publishCommandAck(&client, payload, SUCCESSFULLY_EXECUTED, "Command based task Executed."));
}

void interruptHandler(int signo)
{
    log_info("Closing connection...");
    ctrl_flag += 1;
    if (ctrl_flag >= 2)
    {
        log_fatal("Program is force killed");
        exit(0);
    }
}

// Function gets the current time in seconds
unsigned long long getTime()
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    unsigned long long seconds = (unsigned long long)(tv.tv_sec);
    return seconds;
}

int main()
{
    int rc = -1;
    unsigned long long publish_time = 0;
    signal(SIGINT, interruptHandler);
    signal(SIGTERM, interruptHandler);

    char *payload;
    char *pRootCACert = "", *pDeviceCert = "", *pDevicePrivateKey = "", *pDeviceCertParsword = "";

#if defined(Z_SECURE_CONNECTION)
    pRootCACert = CA_CRT;
#if defined(Z_USE_CLIENT_CERTS)
    pDeviceCert = CLIENT_CRT;
    pDevicePrivateKey = CLIENT_KEY;
#endif
#endif

    ZlogConfig *logConfig = getZlogger();
    logConfig->enableFileLog = 1;
    logConfig->level = LOG_DEBUG;
    logConfig->logPrefix = "ota_basic";
    logConfig->logPath = "./";
    logConfig->maxLogFileSize = 100000; // File size in bytes
    logConfig->maxRollingLogFile = 2;

    // Update your DEVICE_ID AND AUTH_TOKEN below:
    //  IF the application is used in non-TLS mode then replace all the following variables pRootCACert, pDeviceCert, pDevicePrivateKey, pDeviceCertParsword as emtpy string ;
    rc = zclient_init(&client, MQTT_USER_NAME, MQTT_PASSWORD, CRT_PARSE_MODE, pRootCACert, pDeviceCert, pDevicePrivateKey, pDeviceCertParsword, logConfig);

    if (rc != ZSUCCESS)
    {
        return 0;
    }
    rc = zclient_connect(&client);
    while (rc != ZSUCCESS && ctrl_flag == 0)
    {
        // Endless reconnection on start. No data collection happens during connection error. 
        rc = zclient_reconnect(&client);
    }

    rc = zclient_command_subscribe(&client, message_command_handler);
    // Registering the OTA callback function
    rc = zclient_ota_handler(&client, message_OTA_handler);
    // Check for OTA status file exist or not and publish the OTA acknowledgment message
    check_OTA_state();

    while (ctrl_flag == 0)
    {
        // If Connection is already available, then retryring to connect inside function is ignored
        rc = zclient_reconnect(&client);
        if (getTime() - publish_time > POLL_FREQUENCY)
        {
            if (client.current_state == CONNECTED)
            {
                // publish the version as dummy data
                rc = zclient_addString(&client, "version", VERSION);
                rc = zclient_dispatch(&client);
            }
            publish_time = getTime();
        }
        if (client.current_state == CONNECTED)
        {
            rc = zclient_yield(&client, 300);
        }
    }

    zclient_disconnect(&client);
    zclient_free(&client);
    return 0;
}