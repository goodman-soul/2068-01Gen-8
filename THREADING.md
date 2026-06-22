# Event Bus 线程安全边界说明

本文档说明 `event_bus.c` / `event_bus.h` 提供的事件总线在并发场景下的安全边界、设计假设以及多线程集成方案。

---

## 1. 默认假设：单线程 / 外部串行化

当前实现 **默认不是线程安全的**。

原因：
- 内部无互斥锁（`pthread_mutex_t` / `mtx_t`）或原子操作。
- 所有对 `subscribers[]`、`count`、`next_handle` 等字段的读写均为裸内存访问。
- `realloc` 扩容、`compact_subscribers` 的数组搬移都不是原子的。

这是有意为之：事件总线通常嵌入在某个调度循环（如主线程事件循环、RTOS 任务、actor 邮箱）中使用，加锁成本高且容易引发回调中死锁。将串行化保证交给调用方，更具灵活性。

> **简单规则**：若多个线程可能调用 `event_bus_*` 系列函数，调用方必须保证同一时刻只有一个线程进入这些函数。

---

## 2. 已保证的内部安全（与线程无关）

即使在单线程下，以下场景已被保护，**不会因为"回调修改订阅表"而触发未定义行为**（这是实现的核心卖点）：

| 场景 | 实现方式 |
|------|---------|
| 回调内调用 `event_bus_subscribe` | 新增的订阅追加到数组末尾，不会影响当前分发正在遍历的 **snapshot 副本** |
| 回调内调用 `event_bus_unsubscribe` | 仅将条目标记 `active=0` 并推迟到分发结束后 `compact_subscribers()` 清理；snapshot 分发前再二次校验真实表的 active 位 |
| 回调内嵌套 `event_bus_publish` | `dispatching` 采用计数器而非 bool，支持递归分发；每次分发各有自己的 snapshot；最外层分发结束才执行 compact |
| 回调释放 `user_data` | 因为分发前做了快照，若回调中 unsubscribe 后立刻释放 user_data，当前批次仍持有旧指针（**见下一节注意事项**） |

> 源码位置：[event_bus_publish](file:///Users/goodman/solo/2068/2068-01Gen-8/event_bus.c#L147-L208)

### ⚠️ user_data 生命周期陷阱

```c
// 在回调里这样做是**不安全**的：
void cb(const event_t* e, void* ud) {
    my_obj_t* obj = (my_obj_t*)ud;
    event_bus_unsubscribe(bus, obj->handle);
    free(obj);                    // ← 同一批次中排在后面的其他订阅者
}                                 //   若 user_data 指向同一个 obj，会读到已释放内存
```

虽然不会崩溃在事件总线内部，但属于 **业务层 use-after-free**。解决办法：
1. 引用计数 / RCU 延迟释放；
2. 将卸载操作推到事件分发结束之后（下一帧）执行。

---

## 3. 多线程集成方案

根据场景不同，推荐以下三种方案，复杂度递增。

### 方案 A：单所有者 + 跨线程投递队列（推荐）

```
  Thread-A (UI)          Thread-B (network)
     |                       |
     |  event_bus_subscribe  |   malloc(msg)
     |  event_bus_publish    |   send_to_queue(msg)
     |                       |
     v                       v
 +-----------+         +-------------+
 | Main Loop | <------ | Thread-safe |
 | (runs bus)|   队列   |  queue/mbox |
 +-----------+         +-------------+
      |
      v  event_bus_publish()
   回调全部发生在主线程
```

做法：
1. 只有 **主循环线程** 能直接调 `event_bus_publish / subscribe / unsubscribe`。
2. 其他线程不直接接触 bus，而是把事件 `malloc` 成消息塞进 **线程安全队列**（环形缓冲区 / 锁 + TAILQ / pipe）。
3. 主循环每次迭代先排空队列，再调用 `event_bus_publish`。

优点：
- 回调永远串行执行，完全避开锁与竞态。
- 订阅/取消操作也可以投递到主线程执行。
- 与几乎所有 UI 框架（GTK/Qt/Win32）、RTOS 任务模型天然兼容。

---

### 方案 B：全局互斥锁包装

如果确需多线程任意时刻都能调用 bus API，可以做一层薄包装：

```c
#include <pthread.h>

static pthread_mutex_t g_bus_mutex = PTHREAD_MUTEX_INITIALIZER;
static event_bus_t*    g_bus;

subscription_handle_t ts_subscribe(event_type_t t, event_callback_t cb, void* ud) {
    pthread_mutex_lock(&g_bus_mutex);
    subscription_handle_t h = event_bus_subscribe(g_bus, t, cb, ud);
    pthread_mutex_unlock(&g_bus_mutex);
    return h;
}

int ts_unsubscribe(subscription_handle_t h) {
    pthread_mutex_lock(&g_bus_mutex);
    int r = event_bus_unsubscribe(g_bus, h);
    pthread_mutex_unlock(&g_bus_mutex);
    return r;
}

int ts_publish(event_type_t t, const void* p, size_t sz) {
    /* 先把 payload 复制出来，解锁后再分发，避免回调里再拿锁造成死锁 */
    void* copy = NULL;
    size_t copy_sz = 0;
    pthread_mutex_lock(&g_bus_mutex);
    if (p && sz) {
        copy = malloc(sz);
        if (copy) { memcpy(copy, p, sz); copy_sz = sz; }
    }
    pthread_mutex_unlock(&g_bus_mutex);

    /* 分发在**无锁**状态下执行，允许回调中再次 ts_subscribe()
       —— 因为 snapshot 机制，即使订阅表在"别处"被改也不会崩。 */
    int r = event_bus_publish(g_bus, t, copy, copy_sz);
    free(copy);
    return r;
}
```

要点：
1. **不要在持有锁期间执行回调**：回调可能调用 `ts_subscribe / ts_unsubscribe` 再次加锁导致死锁（除非用递归锁，但不推荐）。
2. publish 采用 "拷出 → 解锁 → 分发" 模式；内部的 snapshot 此时仍然有效，因为 snapshot 的生命周期独立于 bus->subscribers[]。
3. subscribe/unsubscribe 的加锁粒度就足够，不需要保护回调执行。

---

### 方案 C：每个线程一个 bus + 桥接订阅

类似 Erlang/Actor 模型：
- 每个线程拥有自己的 `event_bus_t` 实例（零共享，无锁）。
- 若线程 A 想收线程 B 的事件，在线程 B 的 bus 上注册一个"桥订阅者"，回调的工作只是把事件再塞进线程 A 的消息队列。

这样做到 **"bus 内部永远单线程"**，共享只发生在消息队列这一层——比方案 B 更容易推理，适合中型系统。

---

## 4. 回调执行顺序 / 并发语义总结

| 问题 | 答案 |
|------|------|
| 同一事件的多个订阅者回调并发吗？ | **不会**，永远按 snapshot 顺序串行执行。 |
| 回调里可以安全地 subscribe 吗？ | ✅ 可以。新订阅不会出现在当前分发批次，下一帧生效。 |
| 回调里可以安全地 unsubscribe 自己吗？ | ✅ 可以（延迟删除）。当前批次执行完后才会真的移除。 |
| 回调里可以嵌套 publish 吗？ | ✅ 可以，`dispatching` 计数器支持递归。 |
| 回调里可以 destroy bus 吗？ | ❌ **绝对不要**。bus 在 publish 栈上，销毁会导致 use-after-free。 |
| `payload` 指针在回调外有效吗？ | ❌ 只在回调执行期间有效。内部拷贝在分发结束后 `free`。需要长期保存请自行 memcpy。 |
| `event_bus_subscriber_count` 可以在回调里读吗？ | ✅ 可以，但它反映的是"截至目前"的状态，当前批次内被延迟删除的条目会计入"曾活跃"吗？不会——该函数只统计 `active==1` 的条目。 |

---

## 5. 死锁排查清单（若使用方案 B）

一旦启用锁包装却发生卡死，按顺序检查：

1. 🔴 是否在持有锁的状态下调了 `event_bus_publish`？
2. 🔴 回调内是否调用了同一个带锁包装的 `ts_*` API？（应避免递归锁，改为"拷出→解锁→分发"）
3. 🔴 是否存在 A 等 B 的锁、B 等 A 的锁？（典型：两个线程都先 publish 再 subscribe，顺序相反）
4. 🟡 是否在回调中销毁了 bus？
5. 🟡 是否在回调中 `longjmp` / 抛异常跳出了分发栈？会让 `dispatching` 计数停留在非零，后续 compact 永远不执行（内存泄漏但不崩溃）。

---

## 6. 设计取舍

| 选择 | 理由 |
|------|------|
| 不内置线程 | 最小职责原则；线程模型应与应用整体匹配（协作式/抢占式/actor/RTOS） |
| 分发前 malloc snapshot | 性能足够（通常订阅数 < 几百）；保证回调任意操作都不迭代到失效指针 |
| payload 深拷贝 | 发布者可以立即释放栈上 payload；避免跨帧悬挂指针 |
| 延迟 compact | subscribe/unsubscribe 在回调里是 O(1) 标记操作，不会触发 realloc/数组搬移 |
