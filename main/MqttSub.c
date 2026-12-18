

#include <string.h>
#include <stdio.h>
#include "esp_system.h"
#include "esp_log.h"

#include "assert.h"

#include "MqttSub.h"

#include "mqtt_client.h"


/***************** LOCAL MACROS *****************/
// #define DEBUG_MQTT_TOPIC

/***************** LOCAL TYPES *****************/
typedef enum
{
  enuMqttDisconnected,
  enuMqttConnected,
}tenuMqttConnectionState;

/***************** LOCAL FUNCTIONS *****************/

static void vidInitLocalVar(void);
static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data);

/***************** LOCAL VAR *****************/

static const char *TAG = "[MqttSub]";

#ifdef DEBUG_MQTT_TOPIC
  static char *sMqttMainTopic = "AntoineHomeTest";
#else
  static char *sMqttMainTopic = "AntoineHome";
#endif

static esp_mqtt_client_handle_t LOC_strMqttClientHandle = NULL;
static int qos_test = 0;

static tenuMqttConnectionState LOC_enuMqttConnState;

/***************** GLOBAL FUNCTIONS *****************/
void MqttSub_vidInit(const char *pcServer)
{
  /* the uri is copied by esp_mqtt_client_init(), a local buffer is fine */
  char acUri[80];

  ESP_LOGI(TAG, "## MqttSub_vidInit");
  vidInitLocalVar();

  snprintf(acUri, sizeof(acUri), "mqtt://%s", pcServer);
  ESP_LOGI(TAG, "MQTT broker: %s", acUri);

  esp_mqtt_client_config_t mqtt_cfg = {
      .broker = {
          .address = {
              .uri = acUri,
          },
      },
      .credentials = {
          .client_id = "esp32_client",
      },
  };
  LOC_strMqttClientHandle = esp_mqtt_client_init(&mqtt_cfg);
  esp_mqtt_client_register_event(LOC_strMqttClientHandle, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
}

void MqttSub_vidReadyToConnect(void)
{
  ESP_LOGI(TAG, "## MqttSub_vidReadyToConnect");
  esp_mqtt_client_start(LOC_strMqttClientHandle);
}

void MqttSub_vidTest(int IntputVal)
{
  char acTxBuffer[10];

  // esp_mqtt_client_set_uri(LOC_strMqttClientHandle, mqtt_cfg.uri);
  esp_mqtt_client_reconnect(LOC_strMqttClientHandle);

  sprintf(acTxBuffer, "%d",IntputVal);
  esp_mqtt_client_publish(LOC_strMqttClientHandle, "AntoineHomeTest/TIC/IINST", acTxBuffer, strlen(acTxBuffer), qos_test, 0);
}

void MqttSub_vidSetTicInfo(tstrMqttSub_TicTopicsValue *pstrTicInfo)
{
  char acTxBuffer[10];
  char acTopic[50];
  int msg_id=0;

  assert(pstrTicInfo!=NULL);

  if(LOC_enuMqttConnState == enuMqttDisconnected)
  {
    ESP_LOGW(TAG, "Reconnect to Mqtt broker.");
    esp_mqtt_client_reconnect(LOC_strMqttClientHandle);
  }

  //only send the data when there is no error
  if(pstrTicInfo->error == enu_NoError)
  {
    sprintf(acTxBuffer, "%d",pstrTicInfo->HCHC);
    sprintf(acTopic, "%s/TIC/HCHC",sMqttMainTopic);
    msg_id += esp_mqtt_client_publish(LOC_strMqttClientHandle, acTopic, acTxBuffer, strlen(acTxBuffer), qos_test, 0);

    sprintf(acTxBuffer, "%d",pstrTicInfo->HCHP);
    sprintf(acTopic, "%s/TIC/HCHP",sMqttMainTopic);
    msg_id += esp_mqtt_client_publish(LOC_strMqttClientHandle, acTopic, acTxBuffer, strlen(acTxBuffer), qos_test, 0);

    sprintf(acTxBuffer, "%d",pstrTicInfo->IINST);
    sprintf(acTopic, "%s/TIC/IINST",sMqttMainTopic);
    msg_id += esp_mqtt_client_publish(LOC_strMqttClientHandle, acTopic, acTxBuffer, strlen(acTxBuffer), qos_test, 0);

    sprintf(acTxBuffer, "%d",pstrTicInfo->PTEC);
    sprintf(acTopic, "%s/TIC/PTEC",sMqttMainTopic);
    msg_id += esp_mqtt_client_publish(LOC_strMqttClientHandle, acTopic, acTxBuffer, strlen(acTxBuffer), qos_test, 0);

    sprintf(acTxBuffer, "%d",pstrTicInfo->PAPP);
    sprintf(acTopic, "%s/TIC/PAPP",sMqttMainTopic);
    msg_id += esp_mqtt_client_publish(LOC_strMqttClientHandle, acTopic, acTxBuffer, strlen(acTxBuffer), qos_test, 0);
  }
  //in any case, always send error info
  sprintf(acTxBuffer, "%d",pstrTicInfo->error);
  sprintf(acTopic, "%s/TIC/error",sMqttMainTopic);
  msg_id += esp_mqtt_client_publish(LOC_strMqttClientHandle, acTopic, acTxBuffer, strlen(acTxBuffer), qos_test, 0);

  if(msg_id != 0)
  {
    ESP_LOGW(TAG, "Error during publising");
  }
}


/***************** LOCAL FUNCTIONS *****************/
static void vidInitLocalVar(void)
{
  LOC_enuMqttConnState = enuMqttDisconnected;
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = event_data;
    switch ((esp_mqtt_event_id_t)event_id) {
      case MQTT_EVENT_CONNECTED:
          ESP_LOGI(TAG, "MQTT_EVENT_CONNECTED");
          LOC_enuMqttConnState = enuMqttConnected;
          break;
      case MQTT_EVENT_DISCONNECTED:
          ESP_LOGI(TAG, "MQTT_EVENT_DISCONNECTED");
          LOC_enuMqttConnState = enuMqttDisconnected;
          break;
      case MQTT_EVENT_SUBSCRIBED:
          ESP_LOGI(TAG, "MQTT_EVENT_SUBSCRIBED, msg_id=%d", event->msg_id);
          break;
      case MQTT_EVENT_UNSUBSCRIBED:
          ESP_LOGI(TAG, "MQTT_EVENT_UNSUBSCRIBED, msg_id=%d", event->msg_id);
          break;
      case MQTT_EVENT_PUBLISHED:
          ESP_LOGI(TAG, "MQTT_EVENT_PUBLISHED, msg_id=%d", event->msg_id);
          break;
      case MQTT_EVENT_DATA:
          ESP_LOGI(TAG, "MQTT_EVENT_DATA");
          break;
      case MQTT_EVENT_ERROR:
          ESP_LOGI(TAG, "MQTT_EVENT_ERROR");
          break;
      default:
          ESP_LOGI(TAG, "Other event id:%d", event->event_id);
          break;
    }
}
