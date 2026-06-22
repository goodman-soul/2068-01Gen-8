#include "event_bus.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/* ──────────────────────────────────────────────────────────
 *  1.  日志模块：订阅所有 LOG_* 事件，打印到 stdout
 * ────────────────────────────────────────────────────────── */

typedef struct {
    event_bus_t*          bus;
    subscription_handle_t h_info;
    subscription_handle_t h_warn;
    subscription_handle_t h_err;
} log_module_t;

static void log_on_event(const event_t* evt, void* user_data) {
    const char* level = (const char*)user_data;
    const char* msg = evt->payload ? (const char*)evt->payload : "(null)";
    printf("[%-7s] %s\n", level, msg);
}

static log_module_t* log_module_create(event_bus_t* bus) {
    log_module_t* m = (log_module_t*)calloc(1, sizeof(log_module_t));
    m->bus = bus;
    m->h_info = event_bus_subscribe(bus, EVT_LOG_INFO,
                                    log_on_event, (void*)"INFO");
    m->h_warn = event_bus_subscribe(bus, EVT_LOG_WARNING,
                                    log_on_event, (void*)"WARNING");
    m->h_err  = event_bus_subscribe(bus, EVT_LOG_ERROR,
                                    log_on_event, (void*)"ERROR");
    return m;
}

static void log_module_destroy(log_module_t* m) {
    if (!m) return;
    event_bus_unsubscribe(m->bus, m->h_info);
    event_bus_unsubscribe(m->bus, m->h_warn);
    event_bus_unsubscribe(m->bus, m->h_err);
    free(m);
}

static void log_msg(event_bus_t* bus, event_type_t type, const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    event_bus_publish(bus, type, buf, strlen(buf) + 1);
}

/* ──────────────────────────────────────────────────────────
 *  提前声明：按钮模块会引用网络 payload 类型
 * ────────────────────────────────────────────────────────── */
typedef struct {
    int   code;
    char  data[128];
} net_payload_t;

/* ──────────────────────────────────────────────────────────
 *  2.  按钮模块：发布 CLICK / LONG_PRESS 事件
 *               在收到日志 ERROR 时取消自己的 LONG_PRESS 订阅
 *               （用于演示：回调中修改订阅表不会崩溃）
 * ────────────────────────────────────────────────────────── */

typedef struct {
    event_bus_t*          bus;
    subscription_handle_t h_log_err;
    subscription_handle_t h_click_self;
    int                   click_count;
} button_module_t;

typedef struct {
    int button_id;
    int x;
    int y;
} button_payload_t;

static void button_on_net_data(const event_t* evt, void* user_data) {
    const char* tag = (const char*)user_data;
    const net_payload_t* np = (const net_payload_t*)evt->payload;
    if (np) {
        printf("  [%-12s] 收到网络 data: code=%d payload=\"%s\"\n",
               tag, np->code, np->data);
    }
}

static void button_on_log_error(const event_t* evt, void* user_data) {
    button_module_t* btn = (button_module_t*)user_data;
    (void)evt;
    printf("  [按钮模块] 收到 ERROR 日志，取消 LONG_PRESS 自订阅\n");
    if (btn->h_click_self != EVENT_BUS_INVALID_HANDLE) {
        event_bus_unsubscribe(btn->bus, btn->h_click_self);
        btn->h_click_self = EVENT_BUS_INVALID_HANDLE;
    }
}

static void button_on_self_click(const event_t* evt, void* user_data) {
    button_module_t* btn = (button_module_t*)user_data;
    const button_payload_t* p = (const button_payload_t*)evt->payload;
    btn->click_count++;
    printf("  [按钮模块] 自检: 按钮 %d 点击 #%d @(%d,%d)\n",
           p->button_id, btn->click_count, p->x, p->y);

    if (btn->click_count == 3) {
        printf("  [按钮模块] 第3次点击，在回调里新增一个 NET_DATA 订阅\n");
        event_bus_subscribe(btn->bus, EVT_NET_DATA_RECV,
                            button_on_net_data, (void*)"BUTTON->NET");
        log_msg(btn->bus, EVT_LOG_ERROR,
                "触发来自按钮回调的 ERROR，测试嵌套 unsubscribe");
    }
}

static button_module_t* button_module_create(event_bus_t* bus) {
    button_module_t* m = (button_module_t*)calloc(1, sizeof(button_module_t));
    m->bus = bus;
    m->h_log_err = event_bus_subscribe(bus, EVT_LOG_ERROR,
                                       button_on_log_error, m);
    m->h_click_self = event_bus_subscribe(bus, EVT_BUTTON_CLICK,
                                          button_on_self_click, m);
    return m;
}

static void button_module_destroy(button_module_t* m) {
    if (!m) return;
    event_bus_unsubscribe(m->bus, m->h_log_err);
    if (m->h_click_self != EVENT_BUS_INVALID_HANDLE)
        event_bus_unsubscribe(m->bus, m->h_click_self);
    free(m);
}

static void button_click(event_bus_t* bus, int id, int x, int y) {
    button_payload_t p = { id, x, y };
    event_bus_publish(bus, EVT_BUTTON_CLICK, &p, sizeof(p));
}

/* ──────────────────────────────────────────────────────────
 *  3.  网络模块：发布 CONNECTED / DISCONNECTED / DATA_RECV
 *               订阅 BUTTON_CLICK 模拟「点击即发请求」
 * ────────────────────────────────────────────────────────── */

typedef struct {
    event_bus_t*          bus;
    subscription_handle_t h_click;
    int                   connected;
} net_module_t;

static void net_on_button_click(const event_t* evt, void* user_data) {
    net_module_t* net = (net_module_t*)user_data;
    const button_payload_t* p = (const button_payload_t*)evt->payload;
    printf("  [网络模块] 按钮 %d 点击触发网络请求\n", p->button_id);

    if (!net->connected) {
        net->connected = 1;
        event_bus_publish(net->bus, EVT_NET_CONNECTED, NULL, 0);
    }

    net_payload_t np;
    np.code = 200;
    snprintf(np.data, sizeof(np.data),
             "response-for-btn-%d", p->button_id);
    event_bus_publish(net->bus, EVT_NET_DATA_RECV, &np, sizeof(np));
}

static void net_on_connected(const event_t* evt, void* user_data) {
    (void)evt;
    printf("  [网络模块] 链路已建立 %p\n", (void*)user_data);
}

static net_module_t* net_module_create(event_bus_t* bus) {
    net_module_t* m = (net_module_t*)calloc(1, sizeof(net_module_t));
    m->bus = bus;
    m->h_click = event_bus_subscribe(bus, EVT_BUTTON_CLICK,
                                     net_on_button_click, m);
    event_bus_subscribe(bus, EVT_NET_CONNECTED, net_on_connected, NULL);
    return m;
}

static void net_module_destroy(net_module_t* m) {
    if (!m) return;
    event_bus_unsubscribe(m->bus, m->h_click);
    free(m);
}

/* ──────────────────────────────────────────────────────────
 *  main
 * ────────────────────────────────────────────────────────── */

int main(void) {
    event_bus_t* bus = event_bus_create();
    if (!bus) {
        fprintf(stderr, "event_bus_create failed\n");
        return 1;
    }

    printf("=== 创建模块 ===\n");
    log_module_t*    log_m = log_module_create(bus);
    button_module_t* btn_m = button_module_create(bus);
    net_module_t*    net_m = net_module_create(bus);

    printf("\n点击订阅数(BUTTON_CLICK): %zu\n",
           event_bus_subscriber_count(bus, EVT_BUTTON_CLICK));
    printf("日志订阅数(LOG_ERROR):    %zu\n",
           event_bus_subscriber_count(bus, EVT_LOG_ERROR));

    log_msg(bus, EVT_LOG_INFO, "系统启动完成");

    printf("\n=== 第1次点击（不会触发嵌套） ===\n");
    button_click(bus, 1, 10, 20);

    printf("\n=== 第2次点击 ===\n");
    button_click(bus, 2, 30, 40);

    printf("\n=== 第3次点击（在回调中：subscribe + unsubscribe） ===\n");
    button_click(bus, 3, 50, 60);

    printf("\n=== 第4次点击（按钮自订阅已被取消） ===\n");
    button_click(bus, 4, 70, 80);

    printf("\n点击订阅数(BUTTON_CLICK): %zu\n",
           event_bus_subscriber_count(bus, EVT_BUTTON_CLICK));

    log_msg(bus, EVT_LOG_WARNING, "即将销毁所有模块");

    printf("\n=== 销毁模块 ===\n");
    button_module_destroy(btn_m);
    net_module_destroy(net_m);
    log_module_destroy(log_m);

    printf("销毁后订阅数(BUTTON_CLICK): %zu\n",
           event_bus_subscriber_count(bus, EVT_BUTTON_CLICK));

    event_bus_destroy(bus);
    printf("程序正常结束 ✓\n");
    return 0;
}
