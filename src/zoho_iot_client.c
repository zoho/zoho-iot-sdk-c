#define _GNU_SOURCE
#include "zoho_iot_client.h"
#include "sdk_version.h"
#include "zoho_message_handler.h"
#include "sys/socket.h"
#include "unistd.h"
#include <stdbool.h>
#include <string.h>
#include <sys/time.h>
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <netdb.h>
#include <limits.h>
#include <time.h>
#define MQTT_EMB_LOGGING

char agentName[100] = "";
char agentVersion[100] = "";
char platform[100] = "";

bool paho_debug = false;
bool TLS_MODE = true;
bool TLS_CLIENT_CERTS = true;
extern Z_log Zlog;


#if defined(Z_HTTP_PUBLISH_ENABLE)
extern int numberOfLinesRead;
extern long sizeOfLogRead;
#endif

#if defined(Z_SECURE_CONNECTION)
int ZPORT = 8883;
#else
int ZPORT = 1883;
#endif

bool get_cloud_logging_status(ZohoIOTclient *client){
    pthread_mutex_lock(&client->lock);
    bool result = (client->CLOUD_LOGGING == true && client->cloud_logging_in_processing == false);
    pthread_mutex_unlock(&client->lock);
    return result;
}

//TODO: Add idle methods when socket is busy as in ssl_client_2.

cJSON* generateACKPayload(ZohoIOTclient *client, char* payload, ZcommandAckResponseCodes status_code, char *responseMessage);
cJSON* generateProcessedACK(ZohoIOTclient *client, char* payload, ZcommandAckResponseCodes status_code, char *responseMessage);

void zclient_enable_paho_debug(bool state){
    paho_debug = state;
}
void zclient_set_tls(bool state){
    TLS_MODE = state;
}
void zclient_set_client_certs(bool state){
    TLS_CLIENT_CERTS = state;
}
bool get_OTA_status(ZohoIOTclient *client)
{
    pthread_mutex_lock(&client->lock);
    bool status = client->OTA_RECEIVED;
    pthread_mutex_unlock(&client->lock);
    return status;
}

#if defined(Z_PAHO_C) && defined(Z_SECURE_CONNECTION)
// Callback invoked by Paho-C for every OpenSSL error during TLS handshake.
static int ssl_error_log(const char *str, size_t len, void *u)
{
    (void)u;
    (void)len;
    log_error("SSL error: %s", str);
    return 1;
}
#endif

int populateConfigObject(char *MQTTUserName, Zconfig *config)
{
    size_t len = strlen(MQTTUserName);
    if (len >= 64) {
        log_error("MQTTUserName is too long");
        return ZFAILURE;
    }
    int itr_cnt = 0;
    char *delim = "/";
    char *userName = malloc(len + 1);
    if (userName == NULL) {
        log_error("Failed to allocate memory for username parsing");
        return ZFAILURE;
    }
    memcpy(userName, MQTTUserName, len + 1);
    char *saveptr;
    char *ptr = strtok_r(userName, delim, &saveptr);
    cloneString(&config->hostname, ptr);
    while (ptr != NULL)
    {
        ptr = strtok_r(NULL, delim, &saveptr);
        itr_cnt++;
        if (itr_cnt == 3)
        {
            cloneString(&config->client_id, ptr);
        }
    }
    free(userName);
    if (itr_cnt != 5)
    {
        log_error("populating config object failed");
        free(config->hostname);
        config->hostname  = NULL;
        free(config->client_id);
        config->client_id = NULL;
        return ZFAILURE;
    }
    return ZSUCCESS;
}

static void zclient_init_cleanup(ZohoIOTclient *c)
{
    free(c->config.hostname);
    free(c->config.client_id);
    free(c->config.MqttUserName);
    free(c->config.auth_token);
    cJSON_Delete(c->message.data);
    cJSON_Delete(c->eventDataObject);
#if defined(Z_SECURE_CONNECTION)
    free(c->certs.ca_crt);
    free(c->certs.client_cert);
    free(c->certs.client_key);
    free(c->certs.cert_password);
#endif
    memset(c, 0, sizeof(*c));
}

int zclient_init(ZohoIOTclient *iot_client, char *MQTTUserName, char *MQTTPassword, certsParseMode mode, char *ca_crt, char *client_cert, char *client_key, char *cert_password, ZlogConfig *logConfig)
{
    static bool sdk_banner_printed = false;

    if (logConfig != NULL)
    {
        log_initialize(logConfig);
    }
    else if (!is_log_initialized())
    {
        log_initialize(NULL);
    }

    if (!sdk_banner_printed)
    {
        log_info("\n\n\tZoho IoT SDK Version:\033[35m %s \033[0m\n", Z_SDK_VERSION);
        #if defined(Z_HTTP_PUBLISH_ENABLE)
            log_info("Cloud_Logging is enabled");
        #endif
        #if defined(Z_SECURE_CONNECTION)
            #if defined(Z_USE_CLIENT_CERTS)
                log_info("Build type: \033[35m TLS build with client certs \033[0m");
            #else
                log_info("Build type: \033[35m TLS build \033[0m");
            #endif
        #else
            log_info("Build type: \033[35m NON_TLS build \033[0m");
        #endif
        #if defined(Z_PAHO_C)
            log_info("Paho type: \033[35m Paho_C \033[0m");
        #else
            log_info("Paho type: \033[35m Embeded Paho \033[0m");
        #endif
        sdk_banner_printed = true;
    }

    #if defined(Z_HTTP_PUBLISH_ENABLE)
        initialize_cloud_log();
    #endif

    if (iot_client == NULL)
    {
        log_error("Client object is NULL");
        return ZFAILURE;
    }
    memset(iot_client, 0, sizeof(*iot_client));
    #if(Z_USE_CLIENT_CERTS)
    if(!TLS_CLIENT_CERTS){
        if (!isStringValid(MQTTUserName) || !isStringValid(MQTTPassword))
        {
            log_error("Device Credentials can't be NULL or Empty");
            return ZFAILURE;
        }
    }
    else
    {
        if(TLS_MODE)
        {
            if (!isStringValid(MQTTUserName))
            {
                log_error("Device UserName can't be NULL or Empty");
                return ZFAILURE;
            }
        }
        else
        {
            if (!isStringValid(MQTTUserName) || !isStringValid(MQTTPassword))
            {
                log_error("Device Credentials can't be NULL or Empty");
                return ZFAILURE;
            }
        }
    }
    #else
    if (!isStringValid(MQTTUserName) || !isStringValid(MQTTPassword))
    {
        log_error("Device Credentials can't be NULL or Empty");
        return ZFAILURE;
    }
    #endif
    Zconfig config = {NULL, NULL, "", "", 0};
    char *trimmedUserName = trim(MQTTUserName);
    if (trimmedUserName == NULL)
    {
        log_error("Failed to allocate memory for the username");
        return ZFAILURE;
    }
    if (populateConfigObject(trimmedUserName, &config) == ZFAILURE)
    {
        log_error("MQTTUsername is Malformed.");
        free(trimmedUserName);
        return ZFAILURE;
    }
    iot_client->ZretryInterval = MIN_RETRY_INTERVAL;

    cloneString(&config.MqttUserName, trimmedUserName);
    free(trimmedUserName);

    #if defined(Z_USE_CLIENT_CERTS)
    if(!TLS_CLIENT_CERTS){
        char *trimmedPassword = trim(MQTTPassword);
        cloneString(&config.auth_token, trimmedPassword);
        cJSON_free(trimmedPassword);
    }
    else{
        cloneString(&config.auth_token, "");
    }
    #else
    char *trimmedPassword = trim(MQTTPassword);
    cloneString(&config.auth_token, trimmedPassword);
    cJSON_free(trimmedPassword);
    #endif
    
    config.retry_limit = 5;
    config.payload_size = DEFAULT_PAYLOAD_SIZE;
    iot_client->config = config;
    log_debug("client_id:%s", config.client_id);
    log_debug("hostname:%s", config.hostname);
    if (snprintf(iot_client->dataTopic,       sizeof(iot_client->dataTopic),       "%s/%s%s", TOPIC_PRE, config.client_id, DATA_TOPIC)       >= (int)sizeof(iot_client->dataTopic)       ||
        snprintf(iot_client->commandTopic,    sizeof(iot_client->commandTopic),    "%s/%s%s", TOPIC_PRE, config.client_id, COMMAND_TOPIC)    >= (int)sizeof(iot_client->commandTopic)    ||
        snprintf(iot_client->commandAckTopic, sizeof(iot_client->commandAckTopic), "%s/%s%s", TOPIC_PRE, config.client_id, COMMAND_ACK_TOPIC)>= (int)sizeof(iot_client->commandAckTopic) ||
        snprintf(iot_client->eventTopic,      sizeof(iot_client->eventTopic),      "%s/%s%s", TOPIC_PRE, config.client_id, EVENT_TOPIC)      >= (int)sizeof(iot_client->eventTopic)      ||
        snprintf(iot_client->configTopic,     sizeof(iot_client->configTopic),     "%s/%s%s", TOPIC_PRE, config.client_id, CONFIG_TOPIC)     >= (int)sizeof(iot_client->configTopic)     ||
        snprintf(iot_client->configAckTopic,  sizeof(iot_client->configAckTopic),  "%s/%s%s", TOPIC_PRE, config.client_id, CONFIG_ACK_TOPIC) >= (int)sizeof(iot_client->configAckTopic))
    {
        log_error("[%s] client_id is too long to build MQTT topic strings", config.client_id);
        zclient_init_cleanup(iot_client);
        return ZFAILURE;
    }

    iot_client->parse_mode = mode;
#if defined(Z_SECURE_CONNECTION)
    if(TLS_MODE){
        if (ca_crt == NULL || (mode == REFERENCE && access(ca_crt, F_OK) == -1))
        {
            log_error("[%s] RootCA file is not found/can't be accessed", iot_client->config.client_id);
            zclient_init_cleanup(iot_client);
            return ZFAILURE;
        }
        iot_client->certs.ca_crt = strdup(ca_crt);
#if defined(Z_USE_CLIENT_CERTS)
        if(TLS_CLIENT_CERTS){
            if (client_cert == NULL || client_key == NULL || cert_password == NULL || (mode == REFERENCE && (access(client_cert, F_OK) == -1)) || (mode == REFERENCE && (access(client_key, F_OK) == -1)))
            {
                log_error("[%s] Client key or Client certificate is not found/can't be accessed", iot_client->config.client_id);
                zclient_init_cleanup(iot_client);
                return ZFAILURE;
            }
            iot_client->certs.client_cert = strdup(client_cert);
            iot_client->certs.client_key = strdup(client_key);
            iot_client->certs.cert_password = strdup(cert_password);
        }
#endif
    }
    else{
        log_info("[%s]\033[35m TLS_MODE is disabled \033[0m", iot_client->config.client_id);
        ZPORT = 1883;
    }
#endif

    iot_client->message.data = cJSON_CreateObject();
    if (iot_client->message.data == NULL)
    {
        log_error("[%s] Can't create cJSON object", iot_client->config.client_id);
        zclient_init_cleanup(iot_client);
        return ZFAILURE;
    }

    iot_client->eventDataObject = cJSON_CreateObject();
    // Initialize per-client state fields
    iot_client->start_time = 0;
    iot_client->retryCount = 0;
    iot_client->retryACK = false;
    iot_client->retryEvent = false;
    iot_client->yield_time = 0;
    iot_client->yield_interval = 1;
    iot_client->OTA_RECEIVED = false;
    iot_client->on_OTA_handler = NULL;
    iot_client->cloud_logging_in_processing = false;
    iot_client->CLOUD_LOGGING = false;
    iot_client->on_command_message_handler = NULL;
    iot_client->on_config_message_handler = NULL;
    memset(&iot_client->failedACK, 0, sizeof(ZfailedACK));
    memset(&iot_client->failedEvent, 0, sizeof(ZfailedEvent));
    iot_client->connectionStringBuff[0] = '\0';
    iot_client->userConnectionParams[0] = '\0';
    if (pthread_mutex_init(&iot_client->lock, NULL) != 0) {
        log_error("[%s] Mutex initialization failed", iot_client->config.client_id);
        zclient_init_cleanup(iot_client);
        return ZFAILURE;
    }
    iot_client->active_threads = 0;
    if (pthread_mutex_init(&iot_client->threads_lock, NULL) != 0 || pthread_cond_init(&iot_client->threads_cond, NULL) != 0) {
        log_error("[%s] Thread counter initialization failed", iot_client->config.client_id);
        pthread_mutex_destroy(&iot_client->lock);
        zclient_init_cleanup(iot_client);
        return ZFAILURE;
    }
    if (initMessageHandler(iot_client) != ZSUCCESS) {
        log_error("[%s] Too many clients registered for message handling", iot_client->config.client_id);
        #ifndef Z_PAHO_C
        pthread_cond_destroy(&iot_client->threads_cond);
        pthread_mutex_destroy(&iot_client->threads_lock);
        pthread_mutex_destroy(&iot_client->lock);
        zclient_init_cleanup(iot_client);
        return ZFAILURE;
        #endif
    }
    iot_client->current_state = INITIALIZED;
    log_info("[%s] Client Initialized!", iot_client->config.client_id);
    return ZSUCCESS;
}

int zclient_setMaxPayloadSize(ZohoIOTclient *iot_client,int size)
{
    if(size > MAX_PAYLOAD_SIZE)
    {
        iot_client->config.payload_size = MAX_PAYLOAD_SIZE;
        log_error("[%s] Message payload size %d is greater than max size %d ,continuing on max payload size",iot_client->config.client_id,size,MAX_PAYLOAD_SIZE);
        return -1;
    }
    else if(size<1)
    {
        iot_client->config.payload_size = DEFAULT_PAYLOAD_SIZE;
        log_error("[%s] Message payload size %d can't be less than 1 ,continuing on default payload size %d",iot_client->config.client_id,size,DEFAULT_PAYLOAD_SIZE);
        return -1;
    }
    else
    {
        iot_client->config.payload_size = size;
        log_debug("[%s] Message payload size updated to %d",iot_client->config.client_id,iot_client->config.payload_size);
        return 0;
    }
}
 bool zclient_setAgentNameandVersion(char * name,char * version){
    if(!isStringValid(name) || !isStringValid(version)){
        log_error("Agent name or version is invalid");
        return false;
    }
    strncpy(agentName, name, sizeof(agentName) - 1);
    agentName[sizeof(agentName) - 1] = '\0';
    strncpy(agentVersion, version, sizeof(agentVersion) - 1);
    agentVersion[sizeof(agentVersion) - 1] = '\0';
    return true;
}

bool zclient_setPlatformName(char * platformName){
    if(!isStringValid(platformName)){
        log_error("Platform name is invalid");
        return false;
    }
    strncpy(platform, platformName, sizeof(platform) - 1);
    platform[sizeof(platform) - 1] = '\0';
    return true;
}

static bool appendConnectionParam(char *buf, size_t cap, const char *key, const char *value)
{
    size_t used = strlen(buf);
    size_t need = strlen(key) + 1 + strlen(value) + 1;
    if (used + need >= cap)
    {
        return false;
    }
    snprintf(buf + used, cap - used, "%s=%s&", key, value);
    return true;
}

void zclient_addConnectionParameter(ZohoIOTclient *client, char *connectionParamKey, char *connectionParamValue)
{
    if (client == NULL)
    {
        log_error("Client object can't be NULL");
        return;
    }
    if (!isStringValid(connectionParamKey) || connectionParamValue == NULL)
    {
        log_error("[%s] Connection parameter key/value can't be NULL or empty", client->config.client_id);
        return;
    }
    if (strpbrk(connectionParamKey, "&=?") != NULL || strpbrk(connectionParamValue, "&?") != NULL)
    {
        log_error("[%s] Connection parameter '%s' contains a reserved character (& = ?)", client->config.client_id, connectionParamKey);
        return;
    }
    if (!appendConnectionParam(client->userConnectionParams, sizeof(client->userConnectionParams), connectionParamKey, connectionParamValue))
    {
        log_error("[%s] Connection parameter '%s' not added: no space left", client->config.client_id, connectionParamKey);
    }
}
void addOsdetailstoConnectionParameters(ZohoIOTclient *client){
    char osname[50];
    char osversion[50];
    if(!getOsnameOsversion(osname, sizeof(osname), osversion, sizeof(osversion))){
        log_error("[%s] failed to get os details", client->config.client_id);
        return;
    }
    appendConnectionParam(client->connectionStringBuff, sizeof(client->connectionStringBuff), "os_name", osname);
    appendConnectionParam(client->connectionStringBuff, sizeof(client->connectionStringBuff), "os_version", osversion);
}

char *formConnectionString(ZohoIOTclient *client, char *username)
{
    char *buf = client->connectionStringBuff;
    size_t cap = sizeof(client->connectionStringBuff);
    buf[0] = '\0';
    strncat(buf, username, cap - 1);
    strncat(buf, "?", cap - strlen(buf) - 1);
    appendConnectionParam(buf, cap, "sdk_name", "zoho-iot-sdk-c");
    appendConnectionParam(buf, cap, "sdk_version", Z_SDK_VERSION);
    if(isStringValid(agentName) && isStringValid(agentVersion)){
        appendConnectionParam(buf, cap, "agent_name", agentName);
        appendConnectionParam(buf, cap, "agent_version", agentVersion);
    }
    if(isStringValid(platform)){
        appendConnectionParam(buf, cap, "agent_platform", platform);
    }
    addOsdetailstoConnectionParameters(client);
    size_t userLen = strlen(client->userConnectionParams);
    if (userLen > 0)
    {
        if (strlen(buf) + userLen < cap)
        {
            strcat(buf, client->userConnectionParams);
        }
        else
        {
            log_warn("[%s] Connection string too long, application connection parameters not sent", client->config.client_id);
        }
    }
    size_t len = strlen(buf);
    if (len > 0 && buf[len - 1] == '&') {
        buf[len - 1] = '\0';
    }
    return buf;
}

int validateClientState(ZohoIOTclient *client)
{
    if (client == NULL)
    {
        log_error("Client object can't be NULL");
        return ZFAILURE;
    }

    if (client->current_state == INITIALIZED ||
        client->current_state == CONNECTED   ||
        client->current_state == DISCONNECTED)
    {
        return ZSUCCESS;
    }
    log_error("[%s] Client should be initialized", client->config.client_id ? client->config.client_id : "?");
    return -2;
}

int zclient_connect(ZohoIOTclient *client)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    //TODO: verify the buff size on real device. and flush the buffer at end of connection.
    if (client->current_state == CONNECTED)
    {
        log_info("[%s] Client already Connected", client->config.client_id);
        return ZSUCCESS;
    }

#if defined(Z_PAHO_C)
    if(client->current_state == INITIALIZED)
    {
        #if defined(Z_SECURE_CONNECTION)
            if(TLS_MODE){
                sprintf(client->address, "ssl://%s:%d", client->config.hostname, ZPORT);
            }
            else{
                sprintf(client->address, "tcp://%s:%d", client->config.hostname, ZPORT);
            }
        #else
            sprintf(client->address, "tcp://%s:%d", client->config.hostname, ZPORT);
        #endif
        if ((rc = MQTTClient_create(&client->mqtt_client,  client->address,  client->config.client_id,
            MQTTCLIENT_PERSISTENCE_NONE, NULL)) != MQTTCLIENT_SUCCESS)
        {
            log_error("[%s] Failed to create client, return code %d\n", client->config.client_id, rc);
            return ZFAILURE;
        }
        rc = MQTTClient_setCallbacks(client->mqtt_client, client, NULL, onMessageReceived, NULL);
        if (rc != ZSUCCESS)
        {
            log_error("[%s] Error setting callback. Error code: %d", client->config.client_id, rc);
            return rc;
        }
    }

    MQTTClient_connectOptions conn_opts = MQTTClient_connectOptions_initializer;
    conn_opts.MQTTVersion = MQTTVERSION_3_1_1;
    conn_opts.connectTimeout = 30;  // seconds
    conn_opts.cleansession = 1;
    conn_opts.keepAliveInterval = 60;
    conn_opts.username = formConnectionString(client, client->config.MqttUserName);
    conn_opts.password = client->config.auth_token;
    MQTTClient_setCommandTimeout(client->mqtt_client,30);
    #if defined(Z_SECURE_CONNECTION)
    MQTTClient_SSLOptions ssl_opts = MQTTClient_SSLOptions_initializer;
    if(TLS_MODE){
        conn_opts.ssl = &ssl_opts;
        ssl_opts.keyStore = client->certs.client_cert;
        ssl_opts.trustStore = client->certs.ca_crt;
        ssl_opts.privateKey = client->certs.client_key;
        ssl_opts.privateKeyPassword = client->certs.cert_password;
        ssl_opts.ssl_error_cb = ssl_error_log;
        ssl_opts.ssl_error_context = NULL;
        ssl_opts.enableServerCertAuth = 1;
        ssl_opts.verify = 1;
    }
    #endif
    log_info("[%s] Connection paho connect", client->config.client_id);
    rc = MQTTClient_connect(client->mqtt_client, &conn_opts);

#else
    unsigned const int buff_size = client->config.payload_size;
    if(client->config.mqttBuff != NULL)
    {
        free(client->config.mqttBuff);
    }
    if(client->config.mqttReadBuff != NULL)
    {
        free(client->config.mqttReadBuff);
    }
    client->config.mqttBuff = (char*)malloc(buff_size);
    client->config.mqttReadBuff = (char*)malloc(buff_size);

    log_info("[%s] Preparing Network..", client->config.client_id);
    NetworkInit(&client->network);

#if defined(Z_SECURE_CONNECTION)
    if(TLS_MODE){
        rc = NetworkConnectTLS(&client->network, client->config.hostname, ZPORT, client->parse_mode, client->certs.ca_crt, client->certs.client_cert, client->certs.client_key, client->certs.cert_password);
    }
    else
    {
        rc = NetworkConnect(&client->network, client->config.hostname, ZPORT);
    }
#else
    rc = NetworkConnect(&client->network, client->config.hostname, ZPORT);
#endif
    if (rc != ZSUCCESS)
    {
        log_error("[%s] Error Connecting Network.. %d ", client->config.client_id, rc);
        if(rc == -11)
        {
            log_fatal("[%s] Device time got changed, disconnecting client", client->config.client_id);
            zclient_disconnect(client);
            client->start_time = 0;
        }
        return ZFAILURE;
    }

    //TODO: Handle the rc of ConnectNetwork().
    log_info("[%s] Connecting to \x1b[32m %s : %d \x1b[0m", client->config.client_id, client->config.hostname, ZPORT);

    // Lock the mutex
    log_trace("[%s] Getting client lock for init", client->config.client_id);
    pthread_mutex_lock(&client->lock);
    log_trace("[%s] Got client lock for init", client->config.client_id);
    MQTTClientInit(&client->mqtt_client, &client->network, 30000, client->config.mqttBuff, buff_size, client->config.mqttReadBuff, buff_size);
    // Unlock the mutex
    log_trace("[%s] Releasing client lock for init", client->config.client_id);
    pthread_mutex_unlock(&client->lock);
    log_trace("[%s] Released client lock for init", client->config.client_id);
    MQTTPacket_connectData conn_data = MQTTPacket_connectData_initializer;

    conn_data.MQTTVersion = 4;
    conn_data.cleansession = 1; 
    conn_data.keepAliveInterval = 60;
    conn_data.clientID.cstring = client->config.client_id;
    conn_data.willFlag = 0;

    conn_data.username.cstring = formConnectionString(client, client->config.MqttUserName);
    conn_data.password.cstring = client->config.auth_token;

    // Lock the mutex
    log_trace("[%s] Getting client lock for connect", client->config.client_id);
    pthread_mutex_lock(&client->lock);
    log_trace("[%s] Got client lock for connect", client->config.client_id);
    rc = MQTTConnect(&client->mqtt_client, &conn_data);
    // Unlock the mutex
    log_trace("[%s] Releasing client lock for connect", client->config.client_id);
    pthread_mutex_unlock(&client->lock);
    log_trace("[%s] Released client lock for connect", client->config.client_id);
#endif
    if (rc == 0)
    {
        log_info("[%s] Connected!", client->config.client_id);
        client->current_state = CONNECTED;
    }
    else
    {
        // Lock the mutex
        log_trace("[%s] Getting client lock for network disconnect", client->config.client_id);
        pthread_mutex_lock(&client->lock);
        log_trace("[%s] Got client lock for network disconnect", client->config.client_id);
        #if defined(Z_PAHO_C)
        if(client->current_state == INITIALIZED)
        {
            MQTTClient_destroy(&client->mqtt_client);
        }
        #else
        NetworkDisconnect(client->mqtt_client.ipstack);
        #endif
        // Unlock the mutex
        log_trace("[%s] Releasing client lock for network disconnect", client->config.client_id);
        pthread_mutex_unlock(&client->lock);
        log_trace("[%s] Released client lock for network disconnect", client->config.client_id);
        if (rc == 1)
        {
            log_error("[%s] Error while establishing connection, unacceptable protocol version. Error code: %d", client->config.client_id, rc);
        }
        else if (rc == 2)
        {
            log_error("[%s] Error while establishing connection, Invalid ClientId . Error code: %d", client->config.client_id, rc);
        }
        else if (rc == 3)
        {
            log_error("[%s] Error while establishing connection, Server unavailable . Error code: %d", client->config.client_id, rc);
        }
        else if (rc == 4)
        {
            log_error("[%s] Error while establishing connection, due to invalid credentials. Error code: %d", client->config.client_id, rc);
        }
        else if (rc == 5)
        {
            log_error("[%s] Error while establishing connection, Connection refused,as device is not authorized. Error code: %d", client->config.client_id, rc);
        }
        else
        {
            log_error("[%s] Error while establishing connection. Error code: %d", client->config.client_id, rc);
        }
    }
    return rc;
}

unsigned long long getCurrentTime()
{

    struct timespec currentTime;
    if (clock_gettime(CLOCK_REALTIME, &currentTime) == -1) {
     return 0;
    }
    return (unsigned long long)(currentTime.tv_sec);

}

int zclient_reconnect(ZohoIOTclient *client)
{
    int rc = validateClientState(client);
    int subscribe_rc = ZSUCCESS;
    if (rc != 0)
    {
        return rc;
    }

    if (client->current_state == CONNECTED)
    {
        return ZSUCCESS;
    }
    if (client->start_time == 0)
    {
        client->start_time = getCurrentTime();
    }
    int delay = client->ZretryInterval;
    if (getCurrentTime() - client->start_time > delay)
    {
        if(client->current_state != INITIALIZED)
        {
            // Lock the mutex
            log_trace("[%s] Getting client lock for network disconnect", client->config.client_id);
            pthread_mutex_lock(&client->lock);
            log_trace("[%s] Got client lock for network disconnect", client->config.client_id);
            #if defined(Z_PAHO_C)
            MQTTClient_destroy(&client->mqtt_client);
            #else
            NetworkDisconnect(client->mqtt_client.ipstack);
            #endif
            // Unlock the mutex
            log_trace("[%s] Releasing client lock for network disconnect", client->config.client_id);
            pthread_mutex_unlock(&client->lock);
            log_trace("[%s] Released client lock for network disconnect", client->config.client_id);
            client->current_state = INITIALIZED;
        }
        rc = zclient_connect(client);
        if (rc == ZSUCCESS)
        {
            client->current_state = CONNECTED;
            client->retryCount = 0;
            client->start_time = 0;
            client->ZretryInterval = MIN_RETRY_INTERVAL;
            if(client->on_command_message_handler != NULL)
            {
                subscribe_rc = zclient_command_subscribe(client, client->on_command_message_handler);
                if (subscribe_rc != ZSUCCESS)
                {
                    log_error("[%s] Command subscribe failed during reconnect. Error code: %d", client->config.client_id, subscribe_rc);
                    return ZFAILURE;
                }
            }
            if(client->on_config_message_handler != NULL)
            {
                subscribe_rc = zclient_config_subscribe(client, client->on_config_message_handler);
                if (subscribe_rc != ZSUCCESS)
                {
                    log_error("[%s] Config subscribe failed during reconnect. Error code: %d", client->config.client_id, subscribe_rc);
                    return ZFAILURE;
                }
            }
            pthread_mutex_lock(&client->lock);
            bool do_retry_ack = client->retryACK;
            pthread_mutex_unlock(&client->lock);
            if(do_retry_ack)
            {
                log_debug("[%s] Attempting to resend the ACK message that previously failed", client->config.client_id);
                pthread_mutex_lock(&client->lock);
                char *payload = cJSON_Print(client->failedACK.ackPayload);
                pthread_mutex_unlock(&client->lock);
                if (payload == NULL) {
                    log_error("[%s] Failed to serialize ACK payload", client->config.client_id);
                    return ZFAILURE;
                }
                rc = publishMessage(client, client->failedACK.topic, payload);
                if(rc == ZSUCCESS)
                {
                    log_debug("[%s]\x1b[36m Failed ACK published \x1b[0m", client->config.client_id);
                    log_trace("[%s] ACK published \x1b[32m '%s' \x1b[0m on \x1b[36m '%s' \x1b[0m", client->config.client_id, payload, client->failedACK.topic);
                    pthread_mutex_lock(&client->lock);
                    cJSON_Delete(client->failedACK.ackPayload);
                    client->failedACK.ackPayload = NULL;
                    client->retryACK = false;
                    pthread_mutex_unlock(&client->lock);
                }
                else{
                    log_error("[%s] Error publishing Ack, Error code: %d", client->config.client_id, rc);
                }
                free(payload);
            }
            pthread_mutex_lock(&client->lock);
            bool do_retry_event = client->retryEvent;
            pthread_mutex_unlock(&client->lock);
            if(do_retry_event)
            {
                pthread_mutex_lock(&client->lock);
                bool event_expired = (client->failedEvent.eventPayloadTime + 300 < getCurrentTime());
                pthread_mutex_unlock(&client->lock);
                if(event_expired)
                {
                    log_debug("[%s] Event is expired, so not attempting to resend the Event message that previously failed", client->config.client_id);
                    pthread_mutex_lock(&client->lock);
                    cJSON_Delete(client->failedEvent.eventPayload);
                    client->failedEvent.eventPayload = NULL;
                    client->retryEvent = false;
                    pthread_mutex_unlock(&client->lock);
                }
                else
                {
                    log_debug("[%s] Attempting to resend the Event message that previously failed", client->config.client_id);
                    pthread_mutex_lock(&client->lock);
                    char *payload = cJSON_Print(client->failedEvent.eventPayload);
                    pthread_mutex_unlock(&client->lock);
                    if (payload == NULL) {
                        log_error("[%s] Failed to serialize Event payload", client->config.client_id);
                        return ZFAILURE;
                    }
                    rc = publishMessage(client, client->eventTopic, payload);
                    if(rc == ZSUCCESS)
                    {
                        log_debug("[%s]\x1b[36m Failed Event published \x1b[0m", client->config.client_id);
                        log_trace("[%s] Event published \x1b[32m '%s' \x1b[0m on \x1b[36m '%s' \x1b[0m", client->config.client_id, payload, client->eventTopic);
                        pthread_mutex_lock(&client->lock);
                        cJSON_Delete(client->failedEvent.eventPayload);
                        client->failedEvent.eventPayload = NULL;
                        client->retryEvent = false;
                        pthread_mutex_unlock(&client->lock);
                    }
                    else{
                        log_error("[%s] Error publishing Event, Error code: %d", client->config.client_id, rc);
                    }
                    free(payload);
                }
            }
            return ZSUCCESS;
        }
        client->start_time = getCurrentTime();
        client->ZretryInterval = getRetryInterval(client->ZretryInterval);
        client->retryCount++;
        log_info("[%s] retryCount :%d", client->config.client_id, client->retryCount);
        log_info("[%s] Trying to reconnect \x1b[32m %s : %d \x1b[0m in %d sec ", client->config.client_id, client->config.hostname, ZPORT, client->ZretryInterval);
        if (client->current_state != DISCONNECTED && client->current_state != CONNECTED)
        {
            log_info("[%s] Retrying indefinitely", client->config.client_id);
            return ZCONNECTION_ERROR;
        }
    }
    usleep(200000);
    return ZFAILURE;
}

int zclient_publish(ZohoIOTclient *client, char *payload)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    if (client->current_state != CONNECTED)
    {
        log_debug("[%s] Can not publish, since connection is lost/not established", client->config.client_id);
        return ZFAILURE;
    }
    rc = ZFAILURE;
    rc = publishMessage(client, client->dataTopic, payload);
    //TODO: check for connection and retry to send the message once the conn got restroed.
    if (rc == ZSUCCESS)
    {
        log_debug("[%s]\x1b[36m Telemetry Message Published \x1b[0m", client->config.client_id);
        log_trace("[%s] Published \x1b[32m '%s' \x1b[0m on \x1b[36m '%s' \x1b[0m", client->config.client_id, payload, client->dataTopic);
    }
    #if defined(Z_PAHO_C)
        else if ( MQTTClient_isConnected(client->mqtt_client) == 0)
    #else
        else if (client->mqtt_client.isconnected == 0)
    #endif
    {
        client->current_state = DISCONNECTED;
        log_error("[%s] Error on Publish due to lost connection. Error code: %d", client->config.client_id, rc);
    }
    else
    {
        log_error("[%s] Error on Publish. Error code: %d", client->config.client_id, rc);
    }
    return rc;
}

int zclient_dispatch(ZohoIOTclient *client)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    if (client->current_state != CONNECTED)
    {
        log_debug("[%s] Can not dispatch, since connection is lost/not established", client->config.client_id);
        return ZFAILURE;
    }
    
    char *payload = NULL;
    payload = cJSON_Print(client->message.data);
    if (payload == NULL) {
        log_error("[%s] Failed to serialize JSON payload", client->config.client_id);
        return ZFAILURE;
    }
    int status = zclient_publish(client, payload);
    free(payload);
    cJSON_Delete(client->message.data);
    client->message.data= NULL;
    return status;
    }

int zclient_addEventDataNumber(ZohoIOTclient *client, char *key, double val_number)
{
    if (client->eventDataObject == NULL)
    {
        client->eventDataObject = cJSON_CreateObject();
    }

    if (!isStringValid(key))
    {
        log_error("[%s] Key Can't be NULL", client->config.client_id);
        return -1;
    }
    int rc = ZSUCCESS;
    if (!cJSON_HasObjectItem(client->eventDataObject, key))
    {
        if (cJSON_AddNumberToObject(client->eventDataObject, key, val_number) == NULL)
        {
            log_error("[%s] Adding Number attribute failed\n", client->config.client_id);
            rc = ZFAILURE;
        }
    }
    else
    {
        cJSON_ReplaceItemInObject(client->eventDataObject, key, cJSON_CreateNumber(val_number));
    }
    return rc;
}

int zclient_addEventDataObject(ZohoIOTclient *client, char *key, cJSON* Object)
{
    if (client->eventDataObject == NULL)
    {
        client->eventDataObject = cJSON_CreateObject();
    }

    if (!isStringValid(key))
    {
        log_error("[%s] Key Can't be NULL", client->config.client_id);
        return -1;
    }
    int rc = ZSUCCESS;
    cJSON* event_object_copy = cJSON_Duplicate(Object, 1);
    if (!cJSON_HasObjectItem(client->eventDataObject, key))
    {
       cJSON_AddItemToObject(client->eventDataObject, key, event_object_copy);
    }
    else
    {
        cJSON_ReplaceItemInObject(client->eventDataObject, key,event_object_copy);
    }
    return rc;
}

int zclient_addEventDataString(ZohoIOTclient *client, char *key, char *val_string)
{
    if (client->eventDataObject == NULL)
    {
        client->eventDataObject = cJSON_CreateObject();
    }
    if (!isStringValid(key) || !isStringValid(val_string))
    {
        log_error("[%s] Key or Value Can't be NULL", client->config.client_id);
        return -1;
    }
    int rc = ZSUCCESS;
    if (!cJSON_HasObjectItem(client->eventDataObject, key))
    {
        if (cJSON_AddStringToObject(client->eventDataObject, key, val_string) == NULL)
        {
            log_error("[%s] Adding String attribute failed\n", client->config.client_id);
            rc = ZFAILURE;
        }
    }
    else
    {
        cJSON_ReplaceItemInObject(client->eventDataObject, key, cJSON_CreateString(val_string));
    }
    return rc;
}

int zclient_dispatchEventFromEventDataObject(ZohoIOTclient *client, char *eventType, char *eventDescription, char *assetName)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    char *eventDataJSONString = NULL;
    eventDataJSONString = cJSON_Print(client->eventDataObject);
    rc = zclient_dispatchEventFromJSONString(client, eventType, eventDescription, eventDataJSONString, assetName);
    cJSON_Delete(client->eventDataObject);
    free(eventDataJSONString);
    client->eventDataObject = cJSON_CreateObject();
    return rc;
}

int zclient_dispatchEventFromJSONString(ZohoIOTclient *client, char *eventType, char *eventDescription, char *eventDataJSONString, char *assetName)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    if (client->current_state != CONNECTED)
    {
        log_debug("[%s] Can not dispatch, since connection is lost/not established", client->config.client_id);
        return ZFAILURE;
    }
    if (!isStringValid(eventType) || eventDescription == NULL)
    {
        log_error("[%s] Can not dispatch Event with Empty EventType or Description.", client->config.client_id);
        return ZFAILURE;
    }
    cJSON *dataObject = cJSON_Parse(eventDataJSONString);
    if (dataObject == NULL)
    {
        log_error("[%s] Can not dispatch Event as Event Data JSON string is not parsable.", client->config.client_id);
        return ZFAILURE;
    }
    time_t curtime;
    char *payload = NULL;
    time(&curtime);
    char timeBuf[32] = "";
    char *timeSave = NULL;
    ctime_r(&curtime, timeBuf);
    char *time_val = strtok_r(timeBuf, "\n", &timeSave);
    if (time_val == NULL)
    {
        time_val = "";
    }
    cJSON *eventObject = cJSON_CreateObject();
    if (eventObject == NULL
        || cJSON_AddStringToObject(eventObject, "event_type", eventType) == NULL
        || cJSON_AddStringToObject(eventObject, "event_desc", eventDescription) == NULL
        || cJSON_AddStringToObject(eventObject, "event_timestamp", time_val) == NULL)
    {
        log_error("[%s] Can not dispatch Event: out of memory", client->config.client_id);
        cJSON_Delete(eventObject);
        cJSON_Delete(dataObject);
        return ZFAILURE;
    }
    if (!cJSON_AddItemToObject(eventObject, "event_data", dataObject))
    {
        log_error("[%s] Can not dispatch Event: out of memory", client->config.client_id);
        cJSON_Delete(eventObject);
        cJSON_Delete(dataObject);
        return ZFAILURE;
    }
    if (!isStringValid(assetName))
    {
        payload = cJSON_Print(eventObject);
    }
    else
    {
        cJSON *eventDispatchObject = cJSON_CreateObject();
        cJSON_AddItemReferenceToObject(eventDispatchObject, assetName, eventObject);
        payload = cJSON_Print(eventDispatchObject);
        cJSON_Delete(eventDispatchObject);
    }
    if (payload == NULL)
    {
        log_error("[%s] Can not dispatch Event: failed to serialize the payload", client->config.client_id);
        cJSON_Delete(eventObject);
        return ZFAILURE;
    }
    rc = publishMessage(client, client->eventTopic, payload);
    
    if (rc == ZSUCCESS)
    {
        log_debug("[%s]\x1b[36m Event Message Published \x1b[0m", client->config.client_id);
        log_trace("[%s] Event dispatched \x1b[32m '%s' \x1b[0m on \x1b[36m '%s' \x1b[0m", client->config.client_id, payload, client->eventTopic);
    }
    #if defined(Z_PAHO_C)
        else if ( MQTTClient_isConnected(client->mqtt_client) == 0)
    #else
        else if (client->mqtt_client.isconnected == 0)
    #endif
    {
        client->current_state = DISCONNECTED;
        log_error("[%s] Error on dispatchEvent due to lost connection. Error code: %d", client->config.client_id, rc);
        pthread_mutex_lock(&client->lock);
        if(client->failedEvent.eventPayload != NULL) { cJSON_Delete(client->failedEvent.eventPayload); }
        client->failedEvent.eventPayload = cJSON_Duplicate(eventObject, 1);
        client->failedEvent.eventPayloadTime = getCurrentTime();
        client->retryEvent = true;
        pthread_mutex_unlock(&client->lock);
    }
    else
    {
        log_error("[%s] Error on dispatchEvent. Error code: %d", client->config.client_id, rc);
        pthread_mutex_lock(&client->lock);
        if(client->failedEvent.eventPayload != NULL) { 
            cJSON_Delete(client->failedEvent.eventPayload); 
        }
        client->failedEvent.eventPayload = cJSON_Duplicate(eventObject, 1);
        client->failedEvent.eventPayloadTime = getCurrentTime();
        client->retryEvent = true;
        pthread_mutex_unlock(&client->lock);
    }
    free(payload);
    cJSON_Delete(eventObject);
    return rc;
}

int zclient_publishCommandAck(ZohoIOTclient *client, char *payload, ZcommandAckResponseCodes status_code, char *responseMessage)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    cJSON* Ack_payload = generateProcessedACK(client, payload, status_code, responseMessage);
    if (Ack_payload == NULL) {
        log_error("[%s] Error on generating command Acknowledgement", client->config.client_id);
        return ZFAILURE;
    }
    char *command_ack_payload = NULL;
    command_ack_payload = cJSON_Print(Ack_payload);
    if (command_ack_payload == NULL)
    {
        log_error("[%s] Error on serializing command Acknowledgement", client->config.client_id);
        cJSON_Delete(Ack_payload);
        return ZFAILURE;
    }
    rc = publishMessage(client, client->commandAckTopic, command_ack_payload);
    if (rc == ZSUCCESS)
    {
        log_debug("[%s]\x1b[36m Command ACK Published \x1b[0m", client->config.client_id);
        log_trace("[%s] Command Ack published \x1b[32m '%s' \x1b[0m on \x1b[36m '%s' \x1b[0m", client->config.client_id, command_ack_payload, client->commandAckTopic);
    }
    #if defined(Z_PAHO_C)
        else if ( MQTTClient_isConnected(client->mqtt_client) == 0)
    #else
        else if (client->mqtt_client.isconnected == 0)
    #endif
    {
        client->current_state = DISCONNECTED;
        log_error("[%s] Error on publishing command ACK due to lost connection. Error code: %d", client->config.client_id, rc);
        pthread_mutex_lock(&client->lock);
        if (client->failedACK.ackPayload != NULL) { cJSON_Delete(client->failedACK.ackPayload); }
        client->failedACK.ackPayload = cJSON_Duplicate(Ack_payload, 1);
        client->failedACK.topic = client->commandAckTopic;
        client->retryACK = true;
        pthread_mutex_unlock(&client->lock);
    }
    else
    {
        log_error("[%s] Error on publishing command Ack. Error code: %d", client->config.client_id, rc);
    }
    cJSON_Delete(Ack_payload);
    free(command_ack_payload);
    return rc;
}

int zclient_publishConfigAck(ZohoIOTclient *client, char *payload, ZcommandAckResponseCodes status_code, char *responseMessage)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    cJSON* Ack_payload = generateProcessedACK(client, payload, status_code, responseMessage);
    if (Ack_payload == NULL) {
        log_error("[%s] Error on generating config Acknowledgement", client->config.client_id);
        return ZFAILURE;
    }
    char *config_ack_payload = NULL;
    config_ack_payload = cJSON_Print(Ack_payload);
    if (config_ack_payload == NULL)
    {
        log_error("[%s] Error on serializing config Acknowledgement", client->config.client_id);
        cJSON_Delete(Ack_payload);
        return ZFAILURE;
    }
    rc = publishMessage(client, client->configAckTopic, config_ack_payload);
    if (rc == ZSUCCESS)
    {
        log_debug("[%s]\x1b[36m Config ACK Published \x1b[0m", client->config.client_id);
        log_trace("[%s] Config Ack published \x1b[32m '%s' \x1b[0m on \x1b[36m '%s' \x1b[0m", client->config.client_id, config_ack_payload, client->configAckTopic);
    }
    #if defined(Z_PAHO_C)
        else if ( MQTTClient_isConnected(client->mqtt_client) == 0)
    #else
        else if (client->mqtt_client.isconnected == 0)
    #endif
    {
        client->current_state = DISCONNECTED;
        log_error("[%s] Error on publishing config ack due to lost connection. Error code: %d", client->config.client_id, rc);
        pthread_mutex_lock(&client->lock);
        if (client->failedACK.ackPayload != NULL) { 
            cJSON_Delete(client->failedACK.ackPayload); 
        }
        client->failedACK.ackPayload = cJSON_Duplicate(Ack_payload, 1);
        client->failedACK.topic = client->configAckTopic;
        client->retryACK = true;
        pthread_mutex_unlock(&client->lock);
    }
    else
    {
        log_error("[%s] Error on publishing config Ack. Error code: %d", client->config.client_id, rc);
    }
    cJSON_Delete(Ack_payload);
    free(config_ack_payload);
    return rc;
}

int zclient_command_subscribe(ZohoIOTclient *client, SubscribeMessageHandler on_message)
{
    if (client == NULL)
    {
        log_error("Client object can't be NULL");
        return ZFAILURE;
    }

    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    if (on_message == NULL)
    {
        log_error("[%s] Message handler can't be NULL", client->config.client_id);
        return ZFAILURE;
    }
    setCommandMessageHandler(client, on_message);
    if (client->current_state != CONNECTED)
    {
        log_error("[%s] Can not subscribe, since connection is lost/not established", client->config.client_id);
        return ZFAILURE;
    }
    // Lock the mutex
    log_trace("[%s] Getting client lock for subscribe", client->config.client_id);
    pthread_mutex_lock(&client->lock);
    log_trace("[%s] Got client lock for subscribe", client->config.client_id);
    #if defined(Z_PAHO_C)
    rc = MQTTClient_subscribe(client->mqtt_client, client->commandTopic, 0);
    #else
    rc = MQTTSubscribe(&(client->mqtt_client), client->commandTopic, QOS0, onMessageReceived);
    #endif
    // Unlock the mutex
    log_trace("[%s] Releasing client lock for subscribe", client->config.client_id);
    pthread_mutex_unlock(&client->lock);
    log_trace("[%s] Released client lock for subscribe", client->config.client_id);
    if (rc == ZSUCCESS)
    {
        log_info("[%s] Subscribed on \x1b[36m '%s' \x1b[0m", client->config.client_id, client->commandTopic);
    }
    #if defined(Z_PAHO_C)
        else if ( MQTTClient_isConnected(client->mqtt_client) == 0)
    #else
        else if (client->mqtt_client.isconnected == 0)
    #endif
    {
        client->current_state = DISCONNECTED;
        log_error("[%s] Error on Subscribe due to lost connection. Error code: %d", client->config.client_id, rc);
    }
    else
    {
        //Subscribe mandatory, force to reconnect
        client->current_state = DISCONNECTED;
        log_error("[%s] Error on Subscribe. Error code: %d", client->config.client_id, rc);
    }

    return rc;
}

int zclient_config_subscribe(ZohoIOTclient *client, SubscribeMessageHandler on_message)
{
    if (client == NULL)
    {
        log_error("Client object can't be NULL");
        return ZFAILURE;
    }
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    if (on_message == NULL)
    {
        log_error("[%s] Message handler can't be NULL", client->config.client_id);
        return ZFAILURE;
    }
    setConfigMessageHandler(client, on_message);
    if (client->current_state != CONNECTED)
    {
        log_error("[%s] Can not subscribe, since connection is lost/not established", client->config.client_id);
        return ZFAILURE;
    }
    // Lock the mutex
    log_trace("[%s] Getting client lock for subscribe", client->config.client_id);
    pthread_mutex_lock(&client->lock);
    log_trace("[%s] Got client lock for subscribe", client->config.client_id);
    #if defined(Z_PAHO_C)
        rc = MQTTClient_subscribe(client->mqtt_client, client->configTopic, 0);
    #else
        rc = MQTTSubscribe(&(client->mqtt_client), client->configTopic, QOS0, onMessageReceived);
    #endif
    // Unlock the mutex
    log_trace("[%s] Releasing client lock for subscribe", client->config.client_id);
    pthread_mutex_unlock(&client->lock);
    log_trace("[%s] Released client lock for subscribe", client->config.client_id);
    if (rc == ZSUCCESS)
    {
        log_info("[%s] Subscribed on \x1b[36m '%s' \x1b[0m", client->config.client_id, client->configTopic);
    }
    #if defined(Z_PAHO_C)
        else if ( MQTTClient_isConnected(client->mqtt_client) == 0)
    #else
        else if (client->mqtt_client.isconnected == 0)
    #endif
    {
        client->current_state = DISCONNECTED;
        log_error("[%s] Error on Subscribe due to lost connection. Error code: %d", client->config.client_id, rc);
    }
    else
    {
        //Subscribe mandatory, force to reconnect
        client->current_state = DISCONNECTED;
        log_error("[%s] Error on Subscribe. Error code: %d", client->config.client_id, rc);
    }

    return rc;
}

int zclient_yield(ZohoIOTclient *client, int time_out)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    
    #if defined(Z_PAHO_C)
        if(MQTTClient_isConnected(client->mqtt_client) == 0)
        {
            client->current_state = DISCONNECTED;
            return ZFAILURE;
        }
        sleep(1);
        return 0;
    #else
        if (getCurrentTime() - client->yield_time < (unsigned long long)client->yield_interval){
            return 2;
        }
        client->yield_time = getCurrentTime();
        if (time_out <= 0)
        {
            log_error("[%s] timeout can't be Zero or Negative", client->config.client_id);
            return ZFAILURE;
        }
        // lock the mutex
        log_trace("[%s] Getting client lock for yield", client->config.client_id);
        pthread_mutex_lock(&client->lock);
        log_trace("[%s] Got client lock for yield", client->config.client_id);
        rc = MQTTYield(&client->mqtt_client, time_out);
        // Unlock the mutex
        log_trace("[%s] Releasing client lock for yield", client->config.client_id);
        pthread_mutex_unlock(&client->lock);
        log_trace("[%s] Released client lock for yield", client->config.client_id);
        if (rc == ZSUCCESS)
        {
            return rc;
        }
        else if (rc == ZFAILURE)
        {
            if (client->mqtt_client.isconnected == 0)
            {
                client->current_state = DISCONNECTED;
                return ZFAILURE;
            }
        }
        else
        {
            log_error("[%s] Error on Yield. Error code: %d", client->config.client_id, rc);
            return rc;
        }
        return rc;
    #endif
}

int zclient_disconnect(ZohoIOTclient *client)
{
    int rc = ZSUCCESS;
    if (client == NULL)
    {
        log_error("Client object can't be NULL");
        return ZFAILURE;
    }
    if (client->current_state == CONNECTED)
    {
        // lock the mutex
        log_trace("[%s] Getting client lock for mqtt disconnect", client->config.client_id);
        pthread_mutex_lock(&client->lock);
        log_trace("[%s] Got client lock for mqtt disconnect", client->config.client_id);
        #if defined(Z_PAHO_C)
            rc = MQTTClient_disconnect(client->mqtt_client,10000);
        #else
            rc = MQTTDisconnect(&client->mqtt_client);
        #endif
        // Unlock the mutex
        log_trace("[%s] Releasing client lock for mqtt disconnect", client->config.client_id);
        pthread_mutex_unlock(&client->lock);
        log_trace("[%s] Released client lock for mqtt disconnect", client->config.client_id);
    }
    if(client->current_state != INITIALIZED)
    {
        // lock the mutex
        log_trace("[%s] Getting client lock for network disconnect", client->config.client_id);
        pthread_mutex_lock(&client->lock);
        log_trace("[%s] Got client lock for network disconnect", client->config.client_id);
    	#if defined(Z_PAHO_C)
            MQTTClient_destroy(&client->mqtt_client);
        #else
            NetworkDisconnect(client->mqtt_client.ipstack);
        #endif
        // Unlock the mutex
        log_trace("[%s] Releasing client lock for network disconnect", client->config.client_id);
        pthread_mutex_unlock(&client->lock);
        log_trace("[%s] Released client lock for network disconnect", client->config.client_id);
    }
    client->current_state = DISCONNECTED;
    log_info("[%s] Disconnected.", client->config.client_id);
    return rc;
}

//int zclient_setRetrycount(ZohoIOTclient *client, int count)
//{
//    int rc = validateClientState(client);
//    if (rc != 0)
//    {
//        return rc;
//    }
//
//    if (count < 0)
//    {
//        log_info("Retry limit value given is < 0 , so set to default value :%d", client->config.retry_limit);
//        return ZFAILURE;
//    }
//
//    client->config.retry_limit = count;
//    return ZSUCCESS;
//}

cJSON *addAssetNameTopayload(ZohoIOTclient *client, char *assetName)
{
    if(client->message.data == NULL)
    {
      client->message.data =cJSON_CreateObject();
    }

    if (isStringValid(assetName))
    {
        cJSON *current = client->message.data;
        char *assetName_dup = strdup(assetName);
        if (assetName_dup == NULL)
        {
            log_error("[%s] Failed to allocate memory for asset name", client->config.client_id);
            return client->message.data;
        }
        char *saveptr = NULL;
        char *token = strtok_r(assetName_dup, ".", &saveptr);
        while (token != NULL)
        {
            if (!cJSON_HasObjectItem(current, token))
            {
                cJSON *new_obj = cJSON_CreateObject();
                cJSON_AddItemToObject(current, token, new_obj);
            }
            current = cJSON_GetObjectItem(current, token);
            token = strtok_r(NULL, ".", &saveptr);
        }
        free(assetName_dup); 
        return current;
    }
    else
    {
        return client->message.data;
    }
}

int zclient_addNumber(ZohoIOTclient *client, char *key, double val, char *assetName)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    if (!isStringValid(key))
    {
        return -1;
    }

    cJSON *obj = addAssetNameTopayload(client, assetName);
    rc = ZSUCCESS;

    if (!cJSON_HasObjectItem(obj, key))
    {
        if (cJSON_AddNumberToObject(obj, key, val) == NULL)
        {
            log_error("[%s] Adding int attribute failed\n", client->config.client_id);
            rc = ZFAILURE;
        }
    }
    else
    {
        cJSON_ReplaceItemInObject(obj, key, cJSON_CreateNumber(val));
    }
    return rc;
}

int zclient_addString(ZohoIOTclient *client, char *key, char *val_string, char *assetName)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    if (!isStringValid(key))
    {
        return -1;
    }

    cJSON *obj = addAssetNameTopayload(client, assetName);
    rc = ZSUCCESS;

    if (!cJSON_HasObjectItem(obj, key))
    {
        if (cJSON_AddStringToObject(obj, key, val_string) == NULL)
        {
            log_error("[%s] Adding string attribute failed\n", client->config.client_id);
            rc = ZFAILURE;
        }
    }
    else
    {
        cJSON_ReplaceItemInObject(obj, key, cJSON_CreateString(val_string));
    }
    return rc;
}

int zclient_addObject(ZohoIOTclient *client, char *key, cJSON* val_object, char *assetName)
{
    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }
    if (!isStringValid(key))
    {
        return -1;
    }
    cJSON *obj = addAssetNameTopayload(client, assetName);
    rc = ZSUCCESS;
    cJSON* val_object_copy = cJSON_Duplicate(val_object, 1);
    if (!cJSON_HasObjectItem(obj, key))
    {
        cJSON_AddItemToObject(obj, key, val_object_copy);
    }
    else
    {
        cJSON_ReplaceItemInObject(obj, key,val_object_copy);
    }
    return rc;
}

int zclient_markDataPointAsError(ZohoIOTclient *client, char *key, char *assetName)
{
    return zclient_addString(client, key, "<ERROR>", assetName);
}

/*
char *zclient_getpayload()
{
    return cJSON_Print(cJsonPayload);
}
*/
cJSON* zclient_FormReceivedACK(ZohoIOTclient *client, char* payload)
{
    return generateACKPayload(client, payload, RECIEVED_ACK_CODE, "");
}
cJSON* generateProcessedACK(ZohoIOTclient *client, char* payload, ZcommandAckResponseCodes status_code, char *responseMessage)
{
    if (responseMessage == NULL)
    {
        log_error("[%s] Response cannot be Null in Ack object", client->config.client_id);
       return NULL;
    }
    
    switch (status_code) {
        case SUCCESSFULLY_EXECUTED:
        case CONFIG_SUCCESSFULLY_UPDATED:
        case EXECUTION_FAILURE:
        case METHOD_NOT_FOUND:
        case EXECUTING_PREVIOUS_COMMAND:
        case INSUFFICIENT_INPUTS:
        case DEVICE_CONNECTIVITY_ISSUES:
        case PARTIAL_EXECUTION:
        case ALREADY_ON_SAME_STATE:
        case CONFIG_FAILED:
            break;
        default:
            log_error("[%s] Status code provided is not a valid in Ack object", client->config.client_id);
            return NULL;
    }
    return generateACKPayload(client, payload, status_code, responseMessage);
}

cJSON* generateACKPayload(ZohoIOTclient *client, char* payload, ZcommandAckResponseCodes status_code, char *responseMessage) {

    cJSON *commandMessageArray = cJSON_Parse(payload);
    if (cJSON_IsArray(commandMessageArray) == 1) {
        cJSON *commandAckObject = cJSON_CreateObject();
        cJSON *commandMessage, *commandAckObj;
        int len = cJSON_GetArraySize(commandMessageArray);
        for (int iter = 0; iter < len; iter++) {
            commandMessage = cJSON_GetArrayItem(commandMessageArray, iter);
            cJSON *corr_item  = cJSON_GetObjectItem(commandMessage, "correlation_id");
            if (corr_item == NULL || corr_item->valuestring == NULL) {
                log_error("[%s] Missing correlation_id in command", client->config.client_id);
                cJSON_Delete(commandMessageArray);
                cJSON_Delete(commandAckObject);
                return NULL;
            }
            char *correlation_id = corr_item->valuestring;
            //check if the command is OTA
            cJSON *command_name_json = cJSON_GetObjectItem(commandMessage, "command_name");
            if(cJSON_IsString(command_name_json) && command_name_json->valuestring != NULL)
            {
                char *command_name = command_name_json->valuestring;
                if(strcmp(command_name,"Z_PUBLISH_DEVICE_LOGS")== 0)
                {
                    #if defined(Z_HTTP_PUBLISH_ENABLE)
                        cJSON *payload_array = cJSON_GetObjectItem(commandMessage, "payload");
                        cJSON *payload_json = (payload_array != NULL) ? cJSON_GetArrayItem(payload_array, 0) : NULL;
                        cJSON *value_item = (payload_json != NULL) ? cJSON_GetObjectItem(payload_json, "value") : NULL;
                        if (value_item == NULL || value_item->valuestring == NULL) {
                            log_error("[%s] Missing payload value in Z_PUBLISH_DEVICE_LOGS command", client->config.client_id);
                        } else {
                            cloud_logging_set_lines(value_item->valuestring);
                        }
                    #endif
                }
            }

            commandAckObj = cJSON_CreateObject();
            cJSON_AddItemToObject(commandAckObject, correlation_id, commandAckObj);
            cJSON_AddNumberToObject(commandAckObj, "status_code", status_code);
            cJSON_AddStringToObject(commandAckObj, "response",responseMessage);
            //check is_new_config key is present in the payload
            cJSON *new_config = cJSON_GetObjectItem(commandMessage, "is_new_config");
            if(new_config != NULL)
            {
                if(new_config->type == cJSON_True)
                {
                    cJSON_AddBoolToObject(commandAckObj, "is_new_config", true);
                }
                else
                {
                    cJSON_AddBoolToObject(commandAckObj, "is_new_config", false);
                }
            }
        }
        cJSON_Delete(commandMessageArray);
        return commandAckObject;
    }
    cJSON_Delete(commandMessageArray);
    return NULL;
}
#ifndef Z_FREE_WAIT_SEC
#define Z_FREE_WAIT_SEC 30
#endif
int zclient_free(ZohoIOTclient *client)
{
    if (client == NULL)
    {
        log_error("Client object is NULL");
        return ZFAILURE;
    }

    if (client->current_state == CONNECTED)
    {
        zclient_disconnect(client);
    }

    // No new messages are dispatched after this point
    deinitMessageHandler(client);

    // Detached ACK/dispatch threads still use the client (lock, config, mqtt client):
    if (!clientWaitForThreads(client, Z_FREE_WAIT_SEC))
    {
        log_error("[%s] Message threads are still running after %d s, client not freed", client->config.client_id, Z_FREE_WAIT_SEC);
        return ZFAILURE;
    }

    #if defined(Z_PAHO_C)
        MQTTClient_destroy(&client->mqtt_client); 
    #endif

    free(client->config.hostname);
    free(client->config.client_id);
    free(client->config.auth_token);
    free(client->config.MqttUserName);
    free(client->config.mqttBuff);
    free(client->config.mqttReadBuff);
    pthread_cond_destroy(&client->threads_cond);
    pthread_mutex_destroy(&client->threads_lock);
    pthread_mutex_destroy(&client->lock);
    if(client->message.data != NULL)
    {
        cJSON_Delete(client->message.data);
    }
    if(client->eventDataObject != NULL)
    {
        cJSON_Delete(client->eventDataObject);
    }
    if(client->failedACK.ackPayload != NULL)
    {
        cJSON_Delete(client->failedACK.ackPayload);
    }
    if(client->failedEvent.eventPayload != NULL)
    {
        cJSON_Delete(client->failedEvent.eventPayload);
        client->failedEvent.eventPayload = NULL;
    }
    #if defined(Z_SECURE_CONNECTION)
    if(TLS_MODE){
        #if defined(Z_USE_CLIENT_CERTS)
        if(TLS_CLIENT_CERTS){
            if(client->certs.client_cert != NULL)
            { 
                free(client->certs.client_cert);
            }
            if(client->certs.client_key != NULL)
            { 
                free(client->certs.client_key);
            }
            if(client->certs.cert_password != NULL)
            { 
                free(client->certs.cert_password);
            }
        }
        #endif
        if(client->certs.ca_crt != NULL)
        {   
            free(client->certs.ca_crt);
        }
    }
    #endif
    log_free();
    return ZSUCCESS;
}

#if defined(Z_HTTP_PUBLISH_ENABLE)
bool parse_http_response(const char* str) {
    if (strncmp(str, "HTTP/", 5) == 0) {
        const char *sp = strchr(str, ' ');
        if (sp != NULL) {
            int http_status = atoi(sp + 1);
            if (http_status < 200 || http_status >= 300) {
                log_error("HTTP error status: %d\n", http_status);
                return false;
            }
        }
    }
    const char *body = strstr(str, "\r\n\r\n");
    const char *search_start = (body != NULL) ? body + 4 : str;
    const char* start = strchr(search_start, '{');
    log_debug("HTTP Server Response body: %s\n", start ? start : "(no JSON body)");
    if (start == NULL) {
        log_error("Error: No JSON body in HTTP response\n");
        return false;
    }
    const char* end = str + strlen(str) - 1;
    while (end > start) {
        if (*end == '}') {
            break;
        }
        end--;
    }

    if (end <= start) {
        log_error("Error: Ending brace not found\n");
        return false;
    }
    size_t length = end - start + 1;
    char *json_str = malloc(length + 1);
    if (json_str == NULL) {
        log_error("Error: Failed to allocate JSON parse buffer\n");
        return false;
    }
    strncpy(json_str, start, length);
    json_str[length] = '\0';
    cJSON* json = cJSON_Parse(json_str);
    free(json_str);
    if (json == NULL) {
        log_error("Error: Failed to parse JSON object\n");
        return false;
    }
    cJSON *status_item = cJSON_GetObjectItem(json, "status");
    if (!cJSON_IsString(status_item)) {
        log_error("Error: HTTP response missing 'status' field\n");
        cJSON_Delete(json);
        return false;
    }
    cJSON *msg_item = cJSON_GetObjectItem(json, "message");
    const char *msg = cJSON_IsString(msg_item) ? msg_item->valuestring : "(no message)";

    if (strcasecmp(status_item->valuestring, "success") != 0) {
        log_error("Http Error Message: %s\n", msg);
        cJSON_Delete(json);
        return false;
    }
    log_debug("Http Success Message: %s\n", msg);
    cJSON_Delete(json);
    return true;
}

#ifndef Z_HTTP_TIMEOUT_SEC
#define Z_HTTP_TIMEOUT_SEC 30
#endif

static int tcp_connect_with_timeout(const char *host, const char *port, int timeoutSec)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL, *ai;
    int fd = -1;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0)
    {
        return -1;
    }
    for (ai = res; ai != NULL && fd < 0; ai = ai->ai_next)
    {
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0)
        {
            continue;
        }
        int flags = fcntl(s, F_GETFL, 0);
        if (flags < 0 || fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0)
        {
            close(s);
            continue;
        }
        int rc = connect(s, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS)
        {
            struct pollfd pfd = { .fd = s, .events = POLLOUT, .revents = 0 };
            int pr;
            do
            {
                pr = poll(&pfd, 1, timeoutSec * 1000);
            } while (pr < 0 && errno == EINTR);
            if (pr > 0)
            {
                int err = 0;
                socklen_t len = sizeof(err);
                if (getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0)
                {
                    rc = 0;
                }
            }
        }
        if (rc == 0)
        {
            struct timeval tv = { .tv_sec = timeoutSec, .tv_usec = 0 };
            fcntl(s, F_SETFL, flags);
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            fd = s;
        }
        else
        {
            close(s);
        }
    }
    freeaddrinfo(res);
    return fd;
}

static int bio_write_all(BIO *bio, const char *buf, size_t len)
{
    time_t deadline = time(NULL) + Z_HTTP_TIMEOUT_SEC;
    size_t off = 0;
    while (off < len)
    {
        size_t chunk = len - off;
        if (chunk > INT_MAX)
            chunk = INT_MAX;
        int n = BIO_write(bio, buf + off, (int)chunk);
        if (n > 0)
        {
            off += (size_t)n;
            continue;
        }
        if (BIO_should_retry(bio) && time(NULL) < deadline)
        {
            usleep(10000);
            continue;
        }
        return -1;
    }
    return 0;
}

int http_post(ZohoIOTclient *client, char * publishPayload, char * request_url,char * responseMessage){

    SSL_CTX *ctx = NULL;
    SSL *ssl = NULL;
    BIO *bio = NULL;

    // Initialize OpenSSL
    SSL_library_init();
    OpenSSL_add_all_algorithms();
    SSL_load_error_strings();

    char * hostname = client->config.hostname;
    char * client_id = client->config.client_id;
    char * password = client->config.auth_token;
    #if defined(Z_SECURE_CONNECTION)
        const char *server_root_cert = client->certs.ca_crt;
    #endif

    // Create SSL context
#if OPENSSL_VERSION_NUMBER >= 0x10100000L
    ctx = SSL_CTX_new(TLS_client_method());
#else
    ctx = SSL_CTX_new(SSLv23_client_method());
#endif
    if (ctx == NULL) {
        log_error( "Error creating SSL context\n");
        strcpy(responseMessage, "Error creating SSL context");
        return ZFAILURE;
    }

       // Enable verbose output
    // SSL_CTX_set_options(ctx, SSL_OP_ALL);

    #if defined(Z_SECURE_CONNECTION)
        if (server_root_cert != NULL) {
            if (!SSL_CTX_load_verify_locations(ctx, server_root_cert, NULL)) {
                log_error("Error loading CA certificate\n");
                strcpy(responseMessage, "Error loading CA certificate");
                SSL_CTX_free(ctx);
                return ZFAILURE;
            }
        } else {
            SSL_CTX_set_default_verify_paths(ctx);
        }
    #else
        SSL_CTX_set_default_verify_paths(ctx);
    #endif
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
#if OPENSSL_VERSION_NUMBER >= 0x10100000L
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
#else
    SSL_CTX_set_options(ctx, SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3 | SSL_OP_NO_TLSv1 | SSL_OP_NO_TLSv1_1);
#endif
    int sockfd = tcp_connect_with_timeout(hostname, "443", Z_HTTP_TIMEOUT_SEC);
    if (sockfd < 0) {
        log_error( "Error connecting to server\n");
        strcpy(responseMessage, "Error connecting to server");
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }

    // Create BIO connection
    bio = BIO_new_ssl(ctx, 1);
    if (bio == NULL) {
        log_error( "Error creating BIO\n");
        strcpy(responseMessage, "Error creating BIO");
        close(sockfd);
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }
    BIO *sockBio = BIO_new_socket(sockfd, BIO_CLOSE);
    if (sockBio == NULL) {
        log_error( "Error creating socket BIO\n");
        strcpy(responseMessage, "Error creating BIO");
        close(sockfd);
        BIO_free_all(bio);
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }
    bio = BIO_push(bio, sockBio);
    // SNI and hostname verification must be configured before BIO_do_connect
    BIO_get_ssl(bio, &ssl);
    if (!ssl) {
        log_error( "Error establishing SSL connection\n");
        strcpy(responseMessage, "Error establishing SSL connection");
        BIO_free_all(bio);
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }
    SSL_set_tlsext_host_name(ssl, hostname);
    X509_VERIFY_PARAM *param = SSL_get0_param(ssl);
    if (X509_VERIFY_PARAM_set1_host(param, hostname, 0) != 1) {
        log_error("Error setting hostname for certificate verification\n");
        strcpy(responseMessage, "Error setting hostname for certificate verification");
        BIO_free_all(bio);
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }

    // Perform the TLS handshake
    if (BIO_do_handshake(bio) <= 0) {
        log_error( "Error connecting to server\n");
        strcpy(responseMessage, "Error connecting to server");
        BIO_free_all(bio);
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }

    if (SSL_get_verify_result(ssl) != X509_V_OK) {
        log_error( "Certificate verification failed\n");
        strcpy(responseMessage, "Certificate verification failed");
        BIO_free_all(bio);
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }
    int url_len = strlen(request_url);
    int len = strlen(publishPayload);

    if(bio_write_all(bio, request_url, (size_t)url_len) != 0) {
        log_error( "Error sending POST request\n");
        strcpy(responseMessage, "Error sending POST request");
        BIO_free_all(bio);
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }

    if (bio_write_all(bio, publishPayload, (size_t)len) != 0) {
        log_error( "Error sending data\n");
        strcpy(responseMessage, "Error sending data");
        BIO_free_all(bio);
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }

    char header_buf[2048] = {0};
    int total = 0, n;
    while (total < (int)(sizeof(header_buf) - 1)) {
        n = BIO_read(bio, header_buf + total, 1);
        if (n <= 0){
            break;
         }
        total += n;
        if (total >= 4 && memcmp(header_buf + total - 4, "\r\n\r\n", 4) == 0){
            break;
        }
    }
    if (strstr(header_buf, "\r\n\r\n") == NULL) {
        log_error("No (complete) response from server\n");
        strcpy(responseMessage, "No response from server");
        BIO_free_all(bio);
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }
    long content_length = -1;
    char *cl_ptr = strcasestr(header_buf, "content-length:");
    if (cl_ptr) {
        content_length = atol(cl_ptr + 15);
    }
    size_t alloc_size = (content_length > 0 && content_length <= 65536)
                        ? (size_t)total + (size_t)content_length + 1
                        : (size_t)total + 8192;
    char *buf = calloc(alloc_size, 1);
    if (!buf) {
        log_error("Failed to allocate HTTP response buffer");
        strcpy(responseMessage, "Memory allocation failed");
        BIO_free_all(bio);
        SSL_CTX_free(ctx);
        return ZFAILURE;
    }
    memcpy(buf, header_buf, total);
    while (total < (int)(alloc_size - 1)) {
        n = BIO_read(bio, buf + total, (int)(alloc_size - 1 - total));
        if (n <= 0){
            break;
        } 
        total += n;
    }
    buf[total] = '\0';
    BIO_free_all(bio);
    SSL_CTX_free(ctx);

    if (parse_http_response(buf) == false) {
        log_debug("The respose is %s", buf);
        free(buf);
        strcpy(responseMessage, "Error in parsing the http response");
        return ZFAILURE;
    }
    free(buf);
    log_info("Http published successfully");
    char successResponse[150];
    sprintf(successResponse,"Http publish successful");
    strcpy(responseMessage, successResponse);
    return ZSUCCESS;

}

int http_post_cloud_logging(ZohoIOTclient *client, char *payload,char * responseMessage){

    #if defined(Z_USE_CLIENT_CERTS)
    if(TLS_CLIENT_CERTS){
        log_error("[%s] Cloud Logging not supported in Authentication Type -> Client Certificate with TLS", client->config.client_id);
        strcpy(responseMessage, "Cloud Logging not supported in Authentication Type -> Client Certificate with TLS");
        return ZFAILURE;
    }
    #endif
    
    cJSON * cloud_log = get_cloud_log();
    if(cloud_log == NULL){
        log_error("[%s] Error in fetching the log from the file", client->config.client_id);
        strcpy(responseMessage, "Error in fetching the log from the file");
        return ZFAILURE;
    }
    char *cloud_log_string = cJSON_Print(cloud_log);
    cJSON_Delete(cloud_log);
    
    if (cloud_log_string == NULL){
        log_error("[%s] Error in parsing cloudlog array to string", client->config.client_id);
        strcpy(responseMessage, "Error in parsing cloudlog array to string");
        return ZFAILURE;
    }
    int cloud_log_len = strlen(cloud_log_string);
    log_debug("cloud_data: log fetched successfully from the file");
    log_info("Size of Cloud Log data is %f KB\n", cloud_log_len/1000.0);

    char * hostname = client->config.hostname;
    char * client_id = client->config.client_id;
    char * password = client->config.auth_token;
    char request_url[1000];
    int ret = snprintf(request_url,sizeof(request_url),
             "POST /v1/iot/logs/import?device_id=%s HTTP/1.1\r\n"
             "Host: %s\r\n"
             "Authorization: Bearer %s\r\n"
             "Content-Type: application/json\r\n"
             "Connection: close\r\n"
             "Content-Length: %d\r\n\r\n",
             client_id, hostname, password, cloud_log_len);
    if (ret < 0 || (size_t)ret >= sizeof(request_url)) {
        log_error("[%s] HTTP request header too long", client->config.client_id);
        strcpy(responseMessage, "HTTP request header too long");
        free(cloud_log_string);
        return ZFAILURE;
    }

    if(http_post(client,cloud_log_string,request_url,responseMessage) == ZSUCCESS){
    char successResponse[150];
    log_info("cloud log published successfully");
    sprintf(successResponse,"Log Published Successfully. Number of lines read - %d, Size of log read - %ld KB",numberOfLinesRead,sizeOfLogRead);
    strcpy(responseMessage, successResponse);
    free(cloud_log_string);
    return ZSUCCESS;
    }
    free(cloud_log_string);
    return ZFAILURE;
}


OfflinePublishResponse* publishOfflineData(ZohoIOTclient *client,char *payload){
    OfflinePublishResponse *response = (OfflinePublishResponse *)malloc(sizeof(OfflinePublishResponse));
    response->responseMessage = calloc(1, 500);
    response->status = ZFAILURE;
    
    #if defined(Z_USE_CLIENT_CERTS)
    if(TLS_CLIENT_CERTS){
        log_error("[%s] publishofflineData not supported in Authentication Type -> Client Certificate with TLS", client->config.client_id);
        strcpy(response->responseMessage, "publishofflineData not supported in Authentication Type -> Client Certificate with TLS");
        return response;
    }
    #endif
    if(strlen(payload)>MAX_OFFLINE_DATA_SIZE){
        log_error("[%s] Offline data size exceeds 1 MB", client->config.client_id);
        strcpy(response->responseMessage, "Offline data size exceeds 1 MB");
        return response;
    }
    char * hostname = client->config.hostname;
    char * client_id = client->config.client_id;
    char * password = client->config.auth_token;
    char request_url[1000];
    int ret = snprintf(request_url, sizeof(request_url),
                       "POST /v1/iot/telemetry/import?device_id=%s&device_token=%s&allow_partial_import=true HTTP/1.1\r\n"
                       "Host: %s\r\n"
                       "Content-Type: application/json\r\n"
                       "Connection: close\r\n"
                       "Content-Length: %zu\r\n\r\n",
                       client_id, password, hostname, strlen(payload));
    if (ret < 0 || (size_t)ret >= sizeof(request_url)) {
        log_error("[%s] HTTP request header too long", client->config.client_id);
        strcpy(response->responseMessage, "HTTP request header too long");
        return response;
    }
    response->status =  http_post(client,payload,request_url,response->responseMessage);
    return response;

}
#endif

void handle_cloud_logging(ZohoIOTclient *client, char *payload){
    pthread_mutex_lock(&client->lock);
    bool alreadyRunning = client->cloud_logging_in_processing;
    client->cloud_logging_in_processing = true;
    pthread_mutex_unlock(&client->lock);
    if (alreadyRunning)
    {
        log_error("[%s] Cloud logging is already in progress", client->config.client_id);
        zclient_publishCommandAck(client, payload, EXECUTION_FAILURE, "Cloud logging is already in progress");
        return;
    }
    int command_response_code;
    char responseMessage[100] = "";
    #if defined(Z_HTTP_PUBLISH_ENABLE)
        if(http_post_cloud_logging(client, payload,responseMessage) == ZSUCCESS){
            command_response_code = SUCCESSFULLY_EXECUTED;
        }
        else{
            command_response_code = EXECUTION_FAILURE;
        }
    #else
        command_response_code = EXECUTION_FAILURE;
        strcpy(responseMessage, "Http Publish is not enabled for cloud logging");
        log_error("[%s] Http Publish is not enabled for cloud logging", client->config.client_id);
    #endif
    zclient_publishCommandAck(client,payload,command_response_code,responseMessage);
    pthread_mutex_lock(&client->lock);
    client->cloud_logging_in_processing = false;
    pthread_mutex_unlock(&client->lock);
}

void handle_OTA(ZohoIOTclient *client,char* payload)
{
    char *OTA_URL = NULL;
    char *hash = NULL;
    char *correlation_id = NULL;
    char *edge_command_key = NULL;
    bool validity_check = false;

    //get required fields from payload
    cJSON *commandMessageArray = cJSON_Parse(payload);
    if (cJSON_IsArray(commandMessageArray) == 1) {
        cJSON *commandMessage, *commandAckObj;
        int len = cJSON_GetArraySize(commandMessageArray);
        for (int iter = 0; iter < len; iter++) {
            commandMessage = cJSON_GetArrayItem(commandMessageArray, iter);

            cJSON *corr_item = cJSON_GetObjectItem(commandMessage, "correlation_id");
            if (!cJSON_IsString(corr_item)) {
                log_error("[%s] OTA payload missing correlation_id", client->config.client_id);
                cJSON_Delete(commandMessageArray);
                return;
            }
            correlation_id = corr_item->valuestring;

            cJSON *payload_array = cJSON_GetObjectItem(commandMessage, "payload");
            cJSON *payload_message = cJSON_GetArrayItem(payload_array, 0);
            if (payload_message == NULL) {
                log_error("[%s] OTA payload missing payload array", client->config.client_id);
                zclient_publishOTAAck(client, correlation_id, EXECUTION_FAILURE, "Invalid OTA payload");
                cJSON_Delete(commandMessageArray);
                return;
            }

            cJSON *eck_item = cJSON_GetObjectItem(payload_message, "edge_command_key");
            if (!cJSON_IsString(eck_item)) {
                log_error("[%s] OTA payload missing edge_command_key", client->config.client_id);
                zclient_publishOTAAck(client, correlation_id, EXECUTION_FAILURE, "Invalid OTA payload");
                cJSON_Delete(commandMessageArray);
                return;
            }
            edge_command_key = eck_item->valuestring;

            cJSON *attributes = cJSON_GetObjectItem(payload_message, "attributes");
            for(int i = 0; i < cJSON_GetArraySize(attributes); i++)
            {
                cJSON *attribute = cJSON_GetArrayItem(attributes, i);
                char *attribute_json = cJSON_Print(attribute);
                log_debug("attribute : %s",attribute_json);
                free(attribute_json);
                cJSON *field_item = cJSON_GetObjectItem(attribute, "field");
                cJSON *value_item = cJSON_GetObjectItem(attribute, "value");
                if (!cJSON_IsString(field_item) || !cJSON_IsString(value_item)) {
                    continue;
                }
                if(strcmp(field_item->valuestring,"OTA_URL") == 0)
                {
                    OTA_URL = value_item->valuestring;
                }
                else if (strcmp(field_item->valuestring,"HASH") == 0)
                {
                    hash = value_item->valuestring;
                }
            }
        }

        //check if the user has set the OTA handler
        if(client->on_OTA_handler == NULL)
        {
            log_error("[%s] OTA Handler is not set", client->config.client_id);
            zclient_publishOTAAck(client,correlation_id,EXECUTION_FAILURE,"OTA Handler is not set");
            cJSON_Delete(commandMessageArray);
            return;
        }

        //check if the OTA URL is valid
        if(OTA_URL == NULL)
        {
            log_error("[%s] OTA URL is NULL", client->config.client_id);
            zclient_publishOTAAck(client,correlation_id,EXECUTION_FAILURE,"OTA URL is NULL");
            cJSON_Delete(commandMessageArray);
            return;
        }

        //check whether to validate the hash or not
        if(strcmp(edge_command_key,"YES") == 0)
        {
            validity_check = true;
            //check if the hash is valid
            if(hash == NULL)
            {
                log_error("[%s] Hash is NULL", client->config.client_id);
                zclient_publishOTAAck(client,correlation_id,EXECUTION_FAILURE,"Hash is NULL");
                cJSON_Delete(commandMessageArray);
                return;
            }
        }

        //call the user defined OTA handler
        client->on_OTA_handler(OTA_URL,hash,validity_check,correlation_id);
    }
    cJSON_Delete(commandMessageArray);
}

//set the OTA handler
int zclient_ota_handler(ZohoIOTclient *client, OTAHandler on_OTA)
{
    if(on_OTA == NULL)
    {
        log_error("[%s] OTA Handler can't be NULL", client->config.client_id);
        return ZFAILURE;
    }
    client->on_OTA_handler = on_OTA;
    return ZSUCCESS;
}


int zclient_publishOTAAck(ZohoIOTclient *client, char *correlation_id, ZcommandAckResponseCodes status_code, char *responseMessage){

    int rc = validateClientState(client);
    if (rc != 0)
    {
        return rc;
    }

    //create the OTA Ack payload
    cJSON* Ack_payload = cJSON_CreateObject();
    cJSON* OTAAckObj = cJSON_CreateObject();
    if (Ack_payload == NULL || OTAAckObj == NULL
        || cJSON_AddNumberToObject(OTAAckObj, "status_code", status_code) == NULL
        || cJSON_AddStringToObject(OTAAckObj, "response", responseMessage) == NULL
        || !cJSON_AddItemToObject(Ack_payload, correlation_id, OTAAckObj))
    {
        log_error("[%s] Error on generating OTA Acknowledgement", client->config.client_id);
        if (Ack_payload == NULL || cJSON_GetObjectItem(Ack_payload, correlation_id) != OTAAckObj)
        {
            cJSON_Delete(OTAAckObj);
        }
        cJSON_Delete(Ack_payload);
        return ZFAILURE;
    }

    char *command_ack_payload = NULL;
    command_ack_payload = cJSON_Print(Ack_payload);
    if (command_ack_payload == NULL)
    {
        log_error("[%s] Error on serializing OTA Acknowledgement", client->config.client_id);
        cJSON_Delete(Ack_payload);
        return ZFAILURE;
    }
    rc = publishMessage(client, client->commandAckTopic, command_ack_payload);
    if (rc == ZSUCCESS)
    {
        log_debug("[%s]\x1b[36m OTA ACK Published \x1b[0m", client->config.client_id);
        log_trace("[%s] OTA Ack published \x1b[32m '%s' \x1b[0m on \x1b[36m '%s' \x1b[0m", client->config.client_id, command_ack_payload, client->commandAckTopic);
    }
    #if defined(Z_PAHO_C)
        else if ( MQTTClient_isConnected(client->mqtt_client) == 0)
    #else
        else if (client->mqtt_client.isconnected == 0)
    #endif
    {
        client->current_state = DISCONNECTED;
        log_error("[%s] Error on publishing OTA ACK due to lost connection. Error code: %d", client->config.client_id, rc);
        pthread_mutex_lock(&client->lock);
        if (client->failedACK.ackPayload != NULL) { cJSON_Delete(client->failedACK.ackPayload); }
        client->failedACK.ackPayload = cJSON_Duplicate(Ack_payload, 1);
        client->failedACK.topic = client->commandAckTopic;
        client->retryACK = true;
        pthread_mutex_unlock(&client->lock);
    }
    else
    {
        log_error("[%s] Error on publishing OTA Ack. Error code: %d", client->config.client_id, rc);
    }
    cJSON_Delete(Ack_payload);
    free(command_ack_payload);
    return rc;

}

int publishMessage(ZohoIOTclient *client, const char *topic, char *payload)
{
    #if defined(Z_PAHO_C)
        int rc;
        MQTTClient_message pubmsg = MQTTClient_message_initializer;
        pubmsg.msgid = rand()%10000;
        pubmsg.qos = 1;
        pubmsg.dup = 0;
        pubmsg.retained = 0;
        pubmsg.payload = payload;
        pubmsg.payloadlen = strlen(payload);
        MQTTClient_deliveryToken token;
        // Lock the mutex
        log_trace("[%s] Getting client lock for publish", client->config.client_id);
        pthread_mutex_lock(&client->lock);
        log_trace("[%s] Got client lock for publish", client->config.client_id);
        rc = MQTTClient_publishMessage((client->mqtt_client), topic, &pubmsg,&token);
        if(rc == ZSUCCESS)
        {
            rc = MQTTClient_waitForCompletion((client->mqtt_client), token, 10000);
        }
        // Unlock the mutex
        log_trace("[%s] Releasing client lock for publish", client->config.client_id);
        pthread_mutex_unlock(&client->lock);
        log_trace("[%s] Released client lock for publish", client->config.client_id);
        return rc;
    #else
        int rc;
        MQTTMessage pubmsg;

        // Prepare the MQTT message
        pubmsg.id = rand() % 10000;
        pubmsg.qos = 1;
        pubmsg.dup = 0;
        pubmsg.retained = 0;
        pubmsg.payload = payload;
        pubmsg.payloadlen = strlen(pubmsg.payload);
        if(pubmsg.payloadlen>client->config.payload_size)
        {
            log_error("[%s] Error on Pubish,payload \x1b[31m(%d)\x1b[0m size is greater than client max payload size \x1b[31m(%d)\x1b[0m", client->config.client_id, (int)pubmsg.payloadlen,client->config.payload_size);
            return ZFAILURE;
        }
        // Lock the mutex
        log_trace("[%s] Getting client lock for publish", client->config.client_id);
        pthread_mutex_lock(&client->lock);
        log_trace("[%s] Got client lock for publish", client->config.client_id);
        
        // Publish the MQTT message
        rc = MQTTPublish(&(client->mqtt_client), topic, &pubmsg);

        // Unlock the mutex
        log_trace("[%s] Releasing client lock for publish", client->config.client_id);
        pthread_mutex_unlock(&client->lock);
        log_trace("[%s] Released client lock for publish", client->config.client_id);

        return rc;
    #endif
}
