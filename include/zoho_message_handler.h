#ifndef ZOHO_MESSAGE_HANDLER_H_
#define ZOHO_MESSAGE_HANDLER_H_

#include "zoho_iot_client.h"

int initMessageHandler(ZohoIOTclient *client);
void deinitMessageHandler(ZohoIOTclient *client);
// Count the detached threads that use the client, so zclient_free() can wait for them
void clientThreadEnter(ZohoIOTclient *client);
void clientThreadLeave(ZohoIOTclient *client);
// Returns true once no such thread is left, false if some are still running after timeoutSec
bool clientWaitForThreads(ZohoIOTclient *client, int timeoutSec);
void setCommandMessageHandler(ZohoIOTclient *client, SubscribeMessageHandler message_handler);
void setConfigMessageHandler(ZohoIOTclient *client, SubscribeMessageHandler message_handler);
#if defined(Z_PAHO_C)
int onMessageReceived(void *context, char *topicName, int topicLen, MQTTClient_message *message);
#else
void onMessageReceived(MessageData *md);
#endif

#endif //# ZOHO_MESSAGE_HANDLER_H_