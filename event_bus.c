#include "event_bus.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#define INITIAL_CAPACITY 8

typedef struct {
    subscription_handle_t handle;
    event_type_t          type;
    event_callback_t      cb;
    void*                 user_data;
    int                   active;
} subscriber_t;

struct event_bus {
    subscriber_t*         subscribers;
    size_t                count;
    size_t                capacity;
    subscription_handle_t next_handle;
    int                   dispatching;
    size_t                pending_removals;
};

static uint64_t get_timestamp_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int grow_capacity(event_bus_t* bus) {
    size_t new_cap = bus->capacity * 2;
    subscriber_t* new_arr = (subscriber_t*)realloc(bus->subscribers,
                                                   new_cap * sizeof(subscriber_t));
    if (!new_arr) return -1;
    bus->subscribers = new_arr;
    bus->capacity = new_cap;
    return 0;
}

static void compact_subscribers(event_bus_t* bus) {
    if (bus->dispatching) return;
    size_t write = 0;
    for (size_t i = 0; i < bus->count; i++) {
        if (bus->subscribers[i].active) {
            if (write != i) {
                bus->subscribers[write] = bus->subscribers[i];
            }
            write++;
        }
    }
    bus->count = write;
    bus->pending_removals = 0;
}

event_bus_t* event_bus_create(void) {
    event_bus_t* bus = (event_bus_t*)calloc(1, sizeof(event_bus_t));
    if (!bus) return NULL;
    bus->capacity = INITIAL_CAPACITY;
    bus->subscribers = (subscriber_t*)calloc(bus->capacity, sizeof(subscriber_t));
    if (!bus->subscribers) {
        free(bus);
        return NULL;
    }
    bus->next_handle = EVENT_BUS_INVALID_HANDLE + 1;
    return bus;
}

void event_bus_destroy(event_bus_t* bus) {
    if (!bus) return;
    free(bus->subscribers);
    free(bus);
}

subscription_handle_t event_bus_subscribe(event_bus_t* bus,
                                          event_type_t type,
                                          event_callback_t cb,
                                          void* user_data) {
    if (!bus || !cb) return EVENT_BUS_INVALID_HANDLE;

    if (!bus->dispatching && bus->pending_removals > 0) {
        compact_subscribers(bus);
    }

    if (bus->count >= bus->capacity) {
        if (grow_capacity(bus) != 0) {
            return EVENT_BUS_INVALID_HANDLE;
        }
    }

    subscription_handle_t h = bus->next_handle++;
    if (h == EVENT_BUS_INVALID_HANDLE) {
        h = bus->next_handle++;
    }

    bus->subscribers[bus->count].handle    = h;
    bus->subscribers[bus->count].type      = type;
    bus->subscribers[bus->count].cb        = cb;
    bus->subscribers[bus->count].user_data = user_data;
    bus->subscribers[bus->count].active    = 1;
    bus->count++;

    return h;
}

int event_bus_unsubscribe(event_bus_t* bus, subscription_handle_t handle) {
    if (!bus || handle == EVENT_BUS_INVALID_HANDLE) return -1;

    for (size_t i = 0; i < bus->count; i++) {
        if (bus->subscribers[i].handle == handle && bus->subscribers[i].active) {
            bus->subscribers[i].active = 0;
            bus->pending_removals++;
            if (!bus->dispatching) {
                compact_subscribers(bus);
            }
            return 0;
        }
    }
    return -1;
}

int event_bus_publish(event_bus_t* bus,
                      event_type_t type,
                      const void* payload,
                      size_t payload_size) {
    if (!bus) return -1;

    size_t snapshot_count = bus->count;
    if (snapshot_count == 0) return 0;

    subscriber_t* snapshot = (subscriber_t*)malloc(
        snapshot_count * sizeof(subscriber_t));
    if (!snapshot) return -1;
    memcpy(snapshot, bus->subscribers, snapshot_count * sizeof(subscriber_t));

    void* payload_copy = NULL;
    if (payload && payload_size > 0) {
        payload_copy = malloc(payload_size);
        if (!payload_copy) {
            free(snapshot);
            return -1;
        }
        memcpy(payload_copy, payload, payload_size);
    }

    event_t evt;
    evt.type         = type;
    evt.payload      = payload_copy;
    evt.payload_size = payload_size;
    evt.timestamp    = get_timestamp_ns();

    bus->dispatching++;

    int delivered = 0;
    for (size_t i = 0; i < snapshot_count; i++) {
        subscriber_t* sub = &snapshot[i];
        if (!sub->active || sub->type != type) continue;

        int still_active = 0;
        for (size_t j = 0; j < bus->count; j++) {
            if (bus->subscribers[j].handle == sub->handle) {
                still_active = bus->subscribers[j].active;
                break;
            }
        }
        if (!still_active) continue;

        sub->cb(&evt, sub->user_data);
        delivered++;
    }

    bus->dispatching--;

    if (bus->dispatching == 0 && bus->pending_removals > 0) {
        compact_subscribers(bus);
    }

    free(payload_copy);
    free(snapshot);

    return delivered;
}

size_t event_bus_subscriber_count(const event_bus_t* bus, event_type_t type) {
    if (!bus) return 0;
    size_t n = 0;
    for (size_t i = 0; i < bus->count; i++) {
        if (bus->subscribers[i].active && bus->subscribers[i].type == type) {
            n++;
        }
    }
    return n;
}
