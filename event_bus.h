#ifndef EVENT_BUS_H
#define EVENT_BUS_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t event_type_t;

typedef struct {
    event_type_t type;
    const void*  payload;
    size_t       payload_size;
    uint64_t     timestamp;
} event_t;

typedef void (*event_callback_t)(const event_t* event, void* user_data);

typedef struct event_bus event_bus_t;

typedef uint32_t subscription_handle_t;

#define EVENT_BUS_INVALID_HANDLE 0

#define EVT_BUTTON_CLICK    0x00010001
#define EVT_BUTTON_LONG_PRESS 0x00010002
#define EVT_NET_CONNECTED   0x00020001
#define EVT_NET_DISCONNECTED 0x00020002
#define EVT_NET_DATA_RECV   0x00020003
#define EVT_LOG_INFO        0x00030001
#define EVT_LOG_WARNING     0x00030002
#define EVT_LOG_ERROR       0x00030003
#define EVT_USER_BASE       0x10000000

event_bus_t* event_bus_create(void);

void event_bus_destroy(event_bus_t* bus);

subscription_handle_t event_bus_subscribe(event_bus_t* bus,
                                          event_type_t type,
                                          event_callback_t cb,
                                          void* user_data);

int event_bus_unsubscribe(event_bus_t* bus, subscription_handle_t handle);

int event_bus_publish(event_bus_t* bus,
                      event_type_t type,
                      const void* payload,
                      size_t payload_size);

size_t event_bus_subscriber_count(const event_bus_t* bus, event_type_t type);

#ifdef __cplusplus
}
#endif

#endif
