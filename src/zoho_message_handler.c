#include "zoho_message_handler.h"
#include <pthread.h>
#include <stdlib.h>
#include <errno.h>
#include <time.h>
void clientThreadEnter(ZohoIOTclient *client)
{
    pthread_mutex_lock(&client->threads_lock);
    client->active_threads++;
    pthread_mutex_unlock(&client->threads_lock);
}

void clientThreadLeave(ZohoIOTclient *client)
{
    pthread_mutex_lock(&client->threads_lock);
    if (--client->active_threads == 0)
        pthread_cond_broadcast(&client->threads_cond);
    pthread_mutex_unlock(&client->threads_lock);
}

bool clientWaitForThreads(ZohoIOTclient *client, int timeoutSec)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += timeoutSec;
    pthread_mutex_lock(&client->threads_lock);
    while (client->active_threads > 0)
    {
        if (pthread_cond_timedwait(&client->threads_cond, &client->threads_lock, &deadline) == ETIMEDOUT)
            break;
    }
    bool done = (client->active_threads == 0);
    pthread_mutex_unlock(&client->threads_lock);
    return done;
}

typedef struct {
    ZohoIOTclient* client;
    char* topic;
    char* payload;
} PublishPayloadData;

static void* publishAckThread(void* arg) {
    PublishPayloadData* data = (PublishPayloadData*)arg;
    ZohoIOTclient *client = data->client;
    publishMessage(client, data->topic, data->payload);
    free(data->payload);
    free(data->topic);
    free(data);
    clientThreadLeave(client);
    return NULL;
}

static void spawnAckPublish(ZohoIOTclient *client, const char *ackTopic, cJSON *ackObject)
{
    char *ack_payload = cJSON_Print(ackObject);
    cJSON_Delete(ackObject);
    if (ack_payload == NULL) {
        log_error("[%s] Failed to serialise ACK payload", client->config.client_id);
        return;
    }
    PublishPayloadData* data = (PublishPayloadData*)malloc(sizeof(PublishPayloadData));
    char *topic = strdup(ackTopic);
    if (data == NULL || topic == NULL) {
        log_error("[%s] Failed to allocate ACK publish data", client->config.client_id);
        free(data);
        free(topic);
        free(ack_payload);
        return;
    }
    data->client = client;
    data->topic = topic;
    data->payload = ack_payload;
    pthread_t thread;
    clientThreadEnter(client);
    if (pthread_create(&thread, NULL, publishAckThread, (void*)data) != 0) {
        clientThreadLeave(client);
        log_error("[%s] Failed to create ACK publish thread", client->config.client_id);
        free(ack_payload);
        free(topic);
        free(data);
        return;
    }
    pthread_detach(thread);
}

typedef enum { CMD_REGULAR, CMD_OTA, CMD_DEVICE_LOGS } ZcommandType;

static ZcommandType classifyCommand(const char *payload)
{
    ZcommandType type = CMD_REGULAR;
    cJSON *array = cJSON_Parse(payload);
    if (cJSON_IsArray(array)) {
        cJSON *item;
        cJSON_ArrayForEach(item, array) {
            cJSON *name = cJSON_GetObjectItem(item, "command_name");
            if (cJSON_IsString(name) && name->valuestring != NULL) {
                if (strcmp(name->valuestring, "Z_OTA") == 0)
                    type = CMD_OTA;
                else if (strcmp(name->valuestring, "Z_PUBLISH_DEVICE_LOGS") == 0)
                    type = CMD_DEVICE_LOGS;
                else
                    type = CMD_REGULAR;
            }
        }
    }
    cJSON_Delete(array);
    return type;
}

static bool cloudLoggingBusy(ZohoIOTclient *client)
{
    pthread_mutex_lock(&client->lock);
    bool busy = client->cloud_logging_in_processing;
    pthread_mutex_unlock(&client->lock);
    return busy;
}

static void dispatchMessage(ZohoIOTclient *iot_client, char *topic, char *payload)
{
    if (strcmp(topic, iot_client->commandTopic) == 0)
    {
        cJSON* commandAckObject = zclient_FormReceivedACK(iot_client, payload);
        if (commandAckObject == NULL)
            return;
        spawnAckPublish(iot_client, iot_client->commandAckTopic, commandAckObject);

        ZcommandType type = classifyCommand(payload);
        pthread_mutex_lock(&iot_client->lock);
        iot_client->CLOUD_LOGGING = (type == CMD_DEVICE_LOGS);
        if (type == CMD_OTA)
        {
            iot_client->OTA_RECEIVED = true;
        }
        pthread_mutex_unlock(&iot_client->lock);
        if (type == CMD_OTA)
        {
            log_info("[%s] Received OTA command. Handling OTA...", iot_client->config.client_id);
            handle_OTA(iot_client, payload);
            pthread_mutex_lock(&iot_client->lock);
            iot_client->OTA_RECEIVED = false;
            pthread_mutex_unlock(&iot_client->lock);
            return;
        }
        if (type == CMD_DEVICE_LOGS && !cloudLoggingBusy(iot_client))
        {
            log_info("[%s] Received cloud logging command. Handling cloud logging...", iot_client->config.client_id);
            handle_cloud_logging(iot_client, payload);
            return;
        }
        if (iot_client->on_command_message_handler != NULL) {
            iot_client->on_command_message_handler(topic, payload);
        } else {
            log_error("[%s] Command handler not available", iot_client->config.client_id);
        }
    }
    else if (strcmp(topic, iot_client->configTopic) == 0)
    {
        cJSON* configAckObject = zclient_FormReceivedACK(iot_client, payload);
        if (configAckObject == NULL)
            return;
        spawnAckPublish(iot_client, iot_client->configAckTopic, configAckObject);
        if (iot_client->on_config_message_handler != NULL) {
            iot_client->on_config_message_handler(topic, payload);
        } else {
            log_error("[%s] Config handler not available", iot_client->config.client_id);
        }
    }
}

struct SubscribeThreadArgs {
    ZohoIOTclient *client;
    char* topic;
    char* payload;
};

#define MAX_CLIENT_REGISTRY 16
static ZohoIOTclient *client_registry[MAX_CLIENT_REGISTRY];
static int client_registry_count = 0;
static pthread_mutex_t registry_lock = PTHREAD_MUTEX_INITIALIZER;

#ifndef Z_PAHO_C
static ZohoIOTclient *findClientByTopic(const char *topic)
{
    ZohoIOTclient *found = NULL;
    pthread_mutex_lock(&registry_lock);
    for (int i = 0; i < client_registry_count; i++) {
        ZohoIOTclient *c = client_registry[i];
        if (strcmp(topic, c->commandTopic) == 0 || strcmp(topic, c->configTopic) == 0) {
            found = c;
            clientThreadEnter(c);
            break;
        }
    }
    pthread_mutex_unlock(&registry_lock);
    return found;
}
#endif

#ifndef Z_PAHO_C
void processMessageReceived(MessageData *md);
#endif
int initMessageHandler(ZohoIOTclient *client)
{
    int rc = ZSUCCESS;
    pthread_mutex_lock(&registry_lock);
    for (int i = 0; i < client_registry_count; i++) {
        if (client_registry[i] == client) {
            pthread_mutex_unlock(&registry_lock);
            return ZSUCCESS;
        }
    }
    if (client_registry_count < MAX_CLIENT_REGISTRY)
        client_registry[client_registry_count++] = client;
    else
        rc = ZFAILURE;
    pthread_mutex_unlock(&registry_lock);
    return rc;
}

void deinitMessageHandler(ZohoIOTclient *client)
{
    pthread_mutex_lock(&registry_lock);
    for (int i = 0; i < client_registry_count; i++) {
        if (client_registry[i] == client) {
            client_registry[i] = client_registry[--client_registry_count];
            client_registry[client_registry_count] = NULL;
            break;
        }
    }
    pthread_mutex_unlock(&registry_lock);
}

void setCommandMessageHandler(ZohoIOTclient *client, SubscribeMessageHandler message_handler)
{
    client->on_command_message_handler = message_handler;
}
void setConfigMessageHandler(ZohoIOTclient *client, SubscribeMessageHandler message_handler)
{
    client->on_config_message_handler = message_handler;
}


#if defined(Z_PAHO_C)
void* subscribe_ack_function(void* arg) {
    struct SubscribeThreadArgs* args = (struct SubscribeThreadArgs*)arg;
    ZohoIOTclient *iot_client = args->client;
    log_debug("[%s] Thread received strings: %s and %s\n", iot_client->config.client_id, args->topic, args->payload);

    dispatchMessage(iot_client, args->topic, args->payload);

    free(args->topic);
    free(args->payload);
    free(args);
    clientThreadLeave(iot_client);
    return NULL;
}


int onMessageReceived(void *context, char *topicName, int topicLen, MQTTClient_message *message)
{
    ZohoIOTclient *client = (ZohoIOTclient *)context;
    int tlen = (topicLen > 0) ? topicLen : (int)strlen(topicName);
    int plen = message->payloadlen;
    struct SubscribeThreadArgs* args = malloc(sizeof(struct SubscribeThreadArgs));
    char *topic = malloc(tlen + 1);
    char *payload = malloc(plen + 1);
    if (args == NULL || topic == NULL || payload == NULL) {
        log_error("[%s] Failed to allocate memory for received message", client->config.client_id);
        free(args);
        free(topic);
        free(payload);
        MQTTClient_freeMessage(&message);
        MQTTClient_free(topicName);
        return 1;
    }
    memcpy(topic, topicName, tlen);
    topic[tlen] = '\0';
    memcpy(payload, message->payload, plen);
    payload[plen] = '\0';
    args->client = client;
    args->topic = topic;
    args->payload = payload;
    MQTTClient_freeMessage(&message);
    MQTTClient_free(topicName);

    pthread_t thread;
    clientThreadEnter(client);
    if (pthread_create(&thread, NULL, subscribe_ack_function, args) != 0) {
        clientThreadLeave(client);
        log_error("[%s] Failed to create message handler thread", client->config.client_id);
        free(topic);
        free(payload);
        free(args);
        return 1;
    }
    pthread_detach(thread);
    return 1;
}
#else
void* onMessageReceivedThread(void* arg) {
    MessageData* md = (MessageData*)arg;
    processMessageReceived(md);
    free(md->message->payload);
    free(md->message);
    free(md->topicName->lenstring.data);
    free(md->topicName);
    free(md);
    return NULL;
}
void onMessageReceived(MessageData *md)
{

    MessageData* md_copy = (MessageData*)malloc(sizeof(MessageData));
    if (md_copy == NULL) {
        log_error("Failed to create copy command");
        return;
    }


    md_copy->message = (MQTTMessage*)malloc(sizeof(MQTTMessage));
    if (md_copy->message == NULL) {
        log_error("Failed to allocate memory for message");
        free(md_copy);
        return;
    }
    *md_copy->message = *md->message;

    md_copy->message->payload = malloc(md->message->payloadlen + 1);
    if (md_copy->message->payload == NULL) {
        log_error("Failed to allocate memory for payload");
        free(md_copy->message);
        free(md_copy);
        return;
    }
    memcpy(md_copy->message->payload, md->message->payload, md->message->payloadlen);
    ((char *)md_copy->message->payload)[md->message->payloadlen] = '\0';

    md_copy->topicName = (MQTTString*)malloc(sizeof(MQTTString));
    if (md_copy->topicName == NULL) {
        log_error("Failed to allocate memory for topicName");
        free(md_copy->message->payload);
        free(md_copy->message);
        free(md_copy);
        return;
    }
    *md_copy->topicName = *md->topicName;

    md_copy->topicName->lenstring.data = (char*)malloc(md->topicName->lenstring.len + 1);
    if (md_copy->topicName->lenstring.data == NULL) {
        log_error("Failed to allocate memory for topicName data");
        free(md_copy->topicName);
        free(md_copy->message->payload);
        free(md_copy->message);
        free(md_copy);
        return;
    }
    memcpy(md_copy->topicName->lenstring.data, md->topicName->lenstring.data, md->topicName->lenstring.len);

    pthread_t thread;
    int result = pthread_create(&thread, NULL, onMessageReceivedThread, (void*)md_copy);
    if (result != 0) {
        log_error("Command thread creation failed");
        free(md_copy->topicName->lenstring.data);
        free(md_copy->topicName);
        free(md_copy->message->payload);
        free(md_copy->message);
        free(md_copy);
        return;
    }

    pthread_detach(thread);
}
void processMessageReceived(MessageData *md)
{
    MQTTMessage *message = md->message;

    size_t plen = message->payloadlen;
    size_t tlen = md->topicName->lenstring.len;

    char *payload = malloc(plen + 1);
    if (payload == NULL) {
        log_error("Failed to allocate payload buffer");
        return;
    }
    memcpy(payload, message->payload, plen);
    payload[plen] = '\0';

    char *topic = malloc(tlen + 1);
    if (topic == NULL) {
        log_error("Failed to allocate topic buffer");
        free(payload);
        return;
    }
    memcpy(topic, md->topicName->lenstring.data, tlen);
    topic[tlen] = '\0';

    ZohoIOTclient *iot_client = findClientByTopic(topic);
    if (iot_client == NULL) {
        log_error("No registered client found for topic: %s", topic);
        free(topic);
        free(payload);
        return;
    }

    dispatchMessage(iot_client, topic, payload);

    free(topic);
    free(payload);
    clientThreadLeave(iot_client);
}
#endif
