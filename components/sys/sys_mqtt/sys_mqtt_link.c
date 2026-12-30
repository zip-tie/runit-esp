/**
 * @file sys_mqtt_link.c
 * @brief The board's MQTT link: the worker keeps TCP and the MQTT session up while Wi-Fi is connected, publishes what
 * the channels queue and hands what comes in to every channel whose subscribe filter matches it. The state is static;
 * the worker's stack is made by the first connect and the send queue when the link is first online, so a board that
 * never starts MQTT holds neither. The worker sleeps while the link is not wanted and offline.
 */
#include "sys_mqtt_link.h"
#include "sys_mqtt_topic.h"

#include "board_deadline.h"
#include "cmd.h"
#include "board_mem.h"
#include "esp_log.h"
#include "kconfig/sys_mqtt.h"
#include "link_txq.h"
#include "sys_tcp.h"
#include "sys_wifi.h"
#include "utils.h"

/**
 * @brief The worker's connection state (`s_mgr.state`). OFFLINE until the next try with Wi-Fi connected; CONNECTING:
 * socket open, CONNECT sent, waiting for the CONNACK; ONLINE: the session is up.
 */
typedef enum {
    SYS_MQTT_LINK_STATE_OFFLINE = 0,
    SYS_MQTT_LINK_STATE_CONNECTING,
    SYS_MQTT_LINK_STATE_ONLINE
} sys_mqtt_link_conn_state_e;

/**
 * @brief The most bytes of a channel's peer level, its NUL included.
 *
 * A publish topic ending in "/+" takes on the way out the level the last "+" of the subscribe filter took from the last
 * message in (a session's id), so each reply goes to the one it answers.
 */
#define MQTT_PEER_MAX 24u

/** @brief The longest item of the send queue: a topic with its NUL, then a payload (enqueue). */
#define MQTT_ITEM_MAX (SYS_MQTT_LINK_TOPIC_MAX + SYS_MQTT_MAX_MSG_SIZE)

_Static_assert(CONFIG_SYS_MQTT_TX_RB_SIZE >= LINK_TXQ_BYTES(2, MQTT_ITEM_MAX) &&
                   CONFIG_SYS_MQTT_URGENT_RB_SIZE >= LINK_TXQ_BYTES(2, MQTT_ITEM_MAX),
               "each lane of the send queue takes the longest item");

/** @brief A channel: its publish and subscribe topics, its reader, and the peer its "/+" replies go to. */
typedef struct {
    char pub_topic[SYS_MQTT_LINK_TOPIC_MAX];
    char sub_topic[SYS_MQTT_LINK_TOPIC_MAX];
    char peer[MQTT_PEER_MAX]; /**< The level the filter's last "+" took from the last message in; "" until then */
    uint8_t last_rx[SYS_MQTT_LINK_RX_MAX];
    uint16_t last_rx_len;
    uint32_t rx_seq;
    sys_mqtt_link_rx_t rx;
    void *ctx;
    uint8_t id;
    bool in_use;
} sys_mqtt_link_channel_t;

/** @brief The link's whole state: one instance, `s_mgr`. */
typedef struct {
    sys_mqtt_client_t mqtt;            /**< The link's own client: nothing else reaches it */
    char broker_host[SYS_MQTT_LINK_HOST_MAX];
    uint16_t broker_port;
    sys_mqtt_link_channel_t channels[CONFIG_SYS_MQTT_PROVIDERS_MAX];
    link_txq_h txq;                    /**< NULL until the link is first online; then for good (atomic: senders read
                                            it) */
    TaskHandle_t worker_task;          /**< NULL until the first connect; then for good */
    sys_mqtt_link_conn_state_e state;  /**< The worker's only */
    board_deadline_t retry;            /**< The worker's only: the backoff, OFFLINE does not try while it is armed */
    bool connect_asked;                /**< Set by sys_mqtt_link_connect, taken by the worker: it tries at once
                                            (atomic) */
    bool is_online;                    /**< The session is up; written under g_mqtt_link_lock */
    bool connect_enabled;              /**< Wanted: set by sys_mqtt_link_connect, cleared by sys_mqtt_link_disconnect */
    bool initialized;                  /**< sys_mqtt_link_init has run */
} sys_mqtt_link_t;

/** @brief The log tag. */
#define TAG "mqtt"

/** @brief Guards the channels, the broker and is_online. */
U_MUTEX_DEFINE(g_mqtt_link_lock);

/** @brief The link's state (one instance, in PSRAM); see sys_mqtt_link_t. */
static U_PSRAM_BSS sys_mqtt_link_t s_mgr;

/** @brief The socket to the broker, the client's transport. The worker opens, reads and closes it; a send may come from
 * another task (a channel's subscribe), under the client's TX mutex, so it is closed after sys_mqtt_client_lost() only. */
static sys_tcp_t s_sock = SYS_TCP_CLOSED;

/**
 * @brief The client's transport send: `sys_tcp_send` on the socket.
 * @param ctx  The socket (a sys_tcp_t *).
 * @param data The bytes to send.
 * @param len  Number of bytes in `data`.
 * @return The bytes sent, or -errno.
 */
static int tcp_send(void *ctx, const uint8_t *data, size_t len)
{
    return sys_tcp_send(ctx, data, len);
}

/**
 * @brief The client's transport receive: `sys_tcp_receive` on the socket, never waiting.
 * @param ctx     The socket (a sys_tcp_t *).
 * @param[out] buf Receives the bytes read.
 * @param max_len Size of `buf` in bytes.
 * @return The bytes read, 0 when nothing came, or -errno.
 */
static int tcp_receive(void *ctx, uint8_t *buf, size_t max_len)
{
    return sys_tcp_receive(ctx, buf, max_len);
}

/** @brief The client's transport operations over the socket. */
static const sys_mqtt_transport_ops_t s_tcp_ops = { .send = tcp_send, .receive = tcp_receive };

static void step(void);
static void on_message(void *ctx, const char *topic, size_t topic_len, const uint8_t *payload, size_t payload_len);

/**
 * @brief The worker task: one `step` per wake-up. It waits for a notification, for at most CONFIG_SYS_MQTT_POLL_MS
 * unless the link is idle (not wanted and offline).
 * @param arg Unused.
 */
static void mqtt_worker_task(void *arg)
{
    (void)arg;
    for (;;) {
        step();
        /* Not wanted and offline: nothing to do until a connect or a send wakes it. */
        bool idle = !s_mgr.connect_enabled && s_mgr.state == SYS_MQTT_LINK_STATE_OFFLINE;
        (void)ulTaskNotifyTake(pdTRUE, idle ? portMAX_DELAY : MSEC(CONFIG_SYS_MQTT_POLL_MS));
    }
}

/**
 * @brief Whether a broker can be used: a host name or address shorter than SYS_MQTT_LINK_HOST_MAX, and a TCP port.
 * @param host The host name or address, NUL-terminated.
 * @param port The TCP port.
 * @return true when both are usable.
 */
static bool broker_ok(const char *host, uint16_t port)
{
    return host != NULL && host[0] != '\0' && strlen(host) < SYS_MQTT_LINK_HOST_MAX && port != 0u;
}

/**
 * @brief Checks `topic` as a channel's publish (`pub`) or subscribe topic; "" (none) passes.
 * @param topic The topic or filter, NUL-terminated.
 * @param pub   true to check it as a publish topic, false as a subscribe filter.
 * @return NULL, ERR_MQTT_BAD_ARG for NULL, ERR_MQTT_TOPIC_TOO_LONG, or ERR_MQTT_BAD_TOPIC.
 */
static err_h check_topic(const char *topic, bool pub)
{
    if (topic == NULL) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }
    size_t len = strlen(topic);
    if (len >= SYS_MQTT_LINK_TOPIC_MAX) {
        return ERR_NEW(ERR_MQTT_TOPIC_TOO_LONG, .len = (uint16_t)len,
                       .max_len = (uint16_t)(SYS_MQTT_LINK_TOPIC_MAX - 1u));
    }
    if (pub ? !sys_mqtt_topic_pub_ok(topic) : !sys_mqtt_topic_filter_ok(topic)) {
        return ERR_NEW(ERR_MQTT_BAD_TOPIC);
    }
    return NULL;
}

/**
 * @brief Copies `src` into `buf`, its NUL included.
 * @param src          NUL-terminated text to copy.
 * @param[out] buf     Receives the text.
 * @param      max_len Size of `buf` in bytes.
 * @return NULL, or ERR_MQTT_BUFFER_FULL when the text does not fit.
 */
static err_h copy_out(const char *src, char *buf, size_t max_len)
{
    size_t needed = strlen(src) + 1u;
    if (needed > max_len) {
        return ERR_NEW(ERR_MQTT_BUFFER_FULL, .needed_len = (uint32_t)needed, .buffer_len = (uint32_t)max_len);
    }
    memcpy(buf, src, needed);
    return NULL;
}

/**
 * @brief Makes the send queue, once. Called on the worker when the link is first online, so nothing is queued before.
 * @return NULL, or ERR_MQTT_NO_MEM when the heap has no room for it.
 */
static err_h make_queue(void)
{
    if (s_mgr.txq != NULL) {
        return NULL;
    }
    link_txq_h txq = link_txq_create(CONFIG_SYS_MQTT_TX_RB_SIZE, CONFIG_SYS_MQTT_URGENT_RB_SIZE);
    if (txq == NULL) {
        return ERR_NEW(ERR_MQTT_NO_MEM);
    }
    __atomic_store_n(&s_mgr.txq, txq, __ATOMIC_RELEASE);
    return NULL;
}

/**
 * @brief Finds the open channel `id`. The caller holds g_mqtt_link_lock.
 *
 * The calls on an open channel (set_topic, get_topic, close) always find it; sys_mqtt_link_send may be asked for one that
 * is not open.
 * @param id The channel's ID.
 * @return The channel, or NULL when it is not open.
 */
static sys_mqtt_link_channel_t *find_channel_locked(uint8_t id)
{
    for (size_t i = 0u; i < CONFIG_SYS_MQTT_PROVIDERS_MAX; i++) {
        if (s_mgr.channels[i].in_use && s_mgr.channels[i].id == id) {
            return &s_mgr.channels[i];
        }
    }
    return NULL;
}

/**
 * @brief Finds an unused channel slot. The caller holds g_mqtt_link_lock.
 * @return The free slot, or NULL when all are in use.
 */
static sys_mqtt_link_channel_t *free_channel_locked(void)
{
    for (size_t i = 0u; i < CONFIG_SYS_MQTT_PROVIDERS_MAX; i++) {
        if (!s_mgr.channels[i].in_use) {
            return &s_mgr.channels[i];
        }
    }
    return NULL;
}

/**
 * @brief Finds the readers of every channel whose subscribe filter matches `topic`. Each such channel takes the level of
 * its filter's last "+" as its peer ("" when it has none or the level does not fit). Takes g_mqtt_link_lock.
 * @param topic        The message's topic (`len` bytes, no NUL).
 * @param len          Length of `topic` in bytes.
 * @param[out] rx      Receives the readers, one per matching channel; room for CONFIG_SYS_MQTT_PROVIDERS_MAX.
 * @param[out] ctx     Receives the readers' contexts, in step with `rx`.
 * @return The number of readers written.
 */
static size_t find_readers(const char *topic, size_t len, const uint8_t *payload, size_t payload_len,
                           sys_mqtt_link_rx_t *rx, void **ctx)
{
    size_t count = 0u;
    size_t cache_len = payload_len < SYS_MQTT_LINK_RX_MAX ? payload_len : SYS_MQTT_LINK_RX_MAX;
    U_MUTEX_GUARD(g_mqtt_link_lock);
    for (size_t i = 0u; i < CONFIG_SYS_MQTT_PROVIDERS_MAX; i++) {
        sys_mqtt_link_channel_t *ch = &s_mgr.channels[i];
        const char *level = NULL;
        size_t level_len = 0u;
        if (!ch->in_use || ch->sub_topic[0] == '\0' ||
            !sys_mqtt_topic_matches(ch->sub_topic, topic, len, &level, &level_len)) {
            continue;
        }
        if (level_len >= MQTT_PEER_MAX) {
            level_len = 0u;
        }
        if (level_len != 0u) {
            memcpy(ch->peer, level, level_len);
        }
        ch->peer[level_len] = '\0';
        if (cache_len != 0u && payload != NULL) {
            memcpy(ch->last_rx, payload, cache_len);
        }
        ch->last_rx_len = (uint16_t)cache_len;
        if (++ch->rx_seq == 0u) {
            ch->rx_seq = 1u;
        }
        rx[count] = ch->rx;
        ctx[count] = ch->ctx;
        count++;
    }
    return count;
}

/**
 * @brief Whether a channel other than `self` has `filter` as its subscribe filter. Such a subscription is shared: it is
 * subscribed once and kept while one of them hears it. The caller holds g_mqtt_link_lock.
 * @param filter The subscribe filter.
 * @param self   The channel asking; it is not counted.
 * @return true when another open channel has the same filter.
 */
static bool sub_shared_locked(const char *filter, const sys_mqtt_link_channel_t *self)
{
    for (size_t i = 0u; i < CONFIG_SYS_MQTT_PROVIDERS_MAX; i++) {
        const sys_mqtt_link_channel_t *ch = &s_mgr.channels[i];
        if (ch != self && ch->in_use && strcmp(ch->sub_topic, filter) == 0) {
            return true;
        }
    }
    return false;
}

/**
 * @brief Stores the link's online state and tells every open channel's reader: a NULL `data` with `len` 1 when online,
 * else `len` 0.
 * @param online The new state.
 */
static void set_connection_state(bool online)
{
    sys_mqtt_link_rx_t rx[CONFIG_SYS_MQTT_PROVIDERS_MAX];
    void *ctx[CONFIG_SYS_MQTT_PROVIDERS_MAX];
    size_t count = 0u;

    {
        U_MUTEX_GUARD(g_mqtt_link_lock);
        s_mgr.is_online = online;
        for (size_t i = 0u; i < CONFIG_SYS_MQTT_PROVIDERS_MAX; i++) {
            if (s_mgr.channels[i].in_use) {
                rx[count] = s_mgr.channels[i].rx;
                ctx[count] = s_mgr.channels[i].ctx;
                count++;
            }
        }
    }

    for (size_t i = 0u; i < count; i++) {
        rx[i](ctx[i], NULL, online ? 1u : 0u);
    }
}

/**
 * @brief Goes offline: tells the channels and closes the socket.
 */
static void close_session(void)
{
    set_connection_state(false);
    sys_mqtt_client_lost(&s_mgr.mqtt);
    sys_tcp_close(&s_sock);
}

/**
 * @brief Handles a failure: reports it, closes the session, and makes the next try after the reconnect backoff.
 * @param err The failure to report, or NULL when there is none (Wi-Fi was lost).
 */
static void retry_later(err_h err)
{
    if (err != NULL) {
        err_report(err);
    }
    close_session();
    s_mgr.state = SYS_MQTT_LINK_STATE_OFFLINE;
    board_deadline_arm(&s_mgr.retry, CONFIG_SYS_MQTT_RECONNECT_BACKOFF_MS);
}

/**
 * @brief Applies a channel's subscribe filter change while online: unsubscribes `old_sub` when `unsub`, subscribes
 * `new_sub` when `sub`. The caller sets both flags, so an empty or shared filter is left as it is at the broker.
 * @param old_sub The previous filter.
 * @param unsub   true to unsubscribe `old_sub`.
 * @param new_sub The new filter.
 * @param sub     true to subscribe `new_sub`.
 * @return NULL, or the error of the unsubscribe or of the subscribe.
 */
static err_h sync_sub_topic_online(const char *old_sub, bool unsub, const char *new_sub, bool sub)
{
    if (unsub) {
        ERR_TRY(sys_mqtt_client_unsubscribe(&s_mgr.mqtt, old_sub, NULL));
    }
    if (sub) {
        return sys_mqtt_client_subscribe(&s_mgr.mqtt, new_sub, on_message, &s_mgr, NULL);
    }
    return NULL;
}

/**
 * @brief Gets channel `id`'s publish topic, its "/+" level filled from the peer.
 * @param id             The channel's ID.
 * @param[out] out_topic Receives the NUL-terminated topic.
 * @param      out_sz    Size of `out_topic` in bytes.
 * @return NULL with the topic, "" when there is no peer yet; ERR_MQTT_NO_CHANNEL when the channel is not open or has no
 * publish topic.
 */
static err_h lookup_pub_topic(uint8_t id, char *out_topic, size_t out_sz)
{
    U_MUTEX_GUARD(g_mqtt_link_lock);
    const sys_mqtt_link_channel_t *ch = find_channel_locked(id);
    ERR_CHECK(ch != NULL && ch->pub_topic[0] != '\0', ERR_MQTT_NO_CHANNEL, .id = id);
    if (!sys_mqtt_topic_is_wild(ch->pub_topic)) {
        memcpy(out_topic, ch->pub_topic, out_sz);
        return NULL;
    }
    /* "a/b/+" with the level of the last message in. */
    size_t head = strlen(ch->pub_topic) - 1u;
    if (ch->peer[0] == '\0' || head + strlen(ch->peer) >= out_sz) {
        out_topic[0] = '\0';
        return NULL;
    }
    memcpy(out_topic, ch->pub_topic, head);
    strcpy(&out_topic[head], ch->peer);
    return NULL;
}

/**
 * @brief Publishes every message queued, the urgent ones first. Stops at the first failed publish; that message is
 * dropped.
 * @return NULL, or the first publish error.
 */
static err_h publish_queued(void)
{
    link_txq_item_t item;
    while (link_txq_take(s_mgr.txq, &item, 0u)) {
        /* An item: the topic, its NUL, the payload (enqueue). */
        const char *topic = (const char *)item.data;
        size_t head = strlen(topic) + 1u;
        err_h pub_err = sys_mqtt_client_publish(&s_mgr.mqtt, topic, item.data + head, item.len - head);

        link_txq_done(s_mgr.txq, &item);
        if (pub_err != NULL) {
            return pub_err;
        }
    }
    return NULL;
}

/** @brief The filters subscribe_all_active is at: the worker's only, not on its stack. */
static U_PSRAM_BSS char s_topics[CONFIG_SYS_MQTT_PROVIDERS_MAX][SYS_MQTT_LINK_TOPIC_MAX];

/**
 * @brief Goes online and subscribes at the broker to each distinct subscribe filter of the open channels, once per
 * filter. Both under one lock: a channel opened from then on sees the link online and subscribes itself.
 * @return NULL, or the first subscribe error.
 */
static err_h subscribe_all_active(void)
{
    size_t count = 0u;

    {
        U_MUTEX_GUARD(g_mqtt_link_lock);
        for (size_t i = 0u; i < CONFIG_SYS_MQTT_PROVIDERS_MAX; i++) {
            const sys_mqtt_link_channel_t *ch = &s_mgr.channels[i];
            bool seen = false; /* a filter shared by channels is subscribed once */
            for (size_t k = 0u; k < count && !seen; k++) {
                seen = strcmp(s_topics[k], ch->sub_topic) == 0;
            }
            if (ch->in_use && ch->sub_topic[0] != '\0' && !seen) {
                memcpy(s_topics[count], ch->sub_topic, sizeof(s_topics[count]));
                count++;
            }
        }
        s_mgr.is_online = true;
    }

    for (size_t i = 0u; i < count; i++) {
        err_h err = sys_mqtt_client_subscribe(&s_mgr.mqtt, s_topics[i], on_message, &s_mgr, NULL);
        if (err != NULL) {
            return err;
        }
    }
    return NULL;
}

/**
 * @brief Opens the socket to the broker, then sends CONNECT.
 * @return NULL, or the error of the socket or of the CONNECT.
 */
static err_h open_session(void)
{
    char host[SYS_MQTT_LINK_HOST_MAX];
    uint16_t port = 0u;
    {
        U_MUTEX_GUARD(g_mqtt_link_lock);
        memcpy(host, s_mgr.broker_host, sizeof(host));
        port = s_mgr.broker_port;
    }

    ERR_TRY(sys_tcp_open(&s_sock, host, port, CONFIG_SYS_MQTT_CONNECT_TIMEOUT_MS));
    return sys_mqtt_client_connect(&s_mgr.mqtt);
}

/**
 * @brief OFFLINE: once the retry time has come and Wi-Fi is connected, opens the session. A failure is retried later;
 * after a connect that was asked for, also one during the try that failed, the next try does not wait.
 */
static void step_offline(void)
{
    (void)board_deadline_take(&s_mgr.retry);
    if (__atomic_exchange_n(&s_mgr.connect_asked, false, __ATOMIC_ACQ_REL)) {
        board_deadline_cancel(&s_mgr.retry);
    }
    /* Wi-Fi is wanted by the app or the boot, never by the link: it waits for it, with no timeout. */
    if (s_mgr.retry.armed || !sys_wifi_is_connected()) {
        return;
    }

    err_h err = open_session();
    if (err != NULL) {
        retry_later(err);
    } else {
        s_mgr.state = SYS_MQTT_LINK_STATE_CONNECTING;
    }
}

/**
 * @brief CONNECTING: yields until the CONNACK arrives (the client limits the wait), then makes the queue, subscribes the
 * channels and goes ONLINE.
 */
static void step_connecting(void)
{
    err_h err = sys_mqtt_client_yield(&s_mgr.mqtt);
    if (err == NULL && sys_mqtt_client_is_connected(&s_mgr.mqtt)) {
        err = make_queue();
        if (err == NULL) {
            err = subscribe_all_active();
        }
        if (err == NULL) {
            s_mgr.state = SYS_MQTT_LINK_STATE_ONLINE;
            set_connection_state(true);
        }
    }
    if (err != NULL) {
        retry_later(err);
    }
}

/**
 * @brief ONLINE: when Wi-Fi is lost, closes the session and retries later; else publishes the queued messages and
 * yields to read the broker. A failure is retried later.
 */
static void step_online(void)
{
    __atomic_store_n(&s_mgr.connect_asked, false, __ATOMIC_RELAXED); /* what was asked for is there */
    if (!sys_wifi_is_connected()) {
        retry_later(NULL);
        return;
    }

    err_h err = publish_queued();
    if (err == NULL) {
        err = sys_mqtt_client_yield(&s_mgr.mqtt);
    }
    if (err != NULL) {
        retry_later(err);
    }
}

/**
 * @brief One turn of the connection's state machine and of the queue's draining, on the worker.
 *
 * A disconnect is obeyed here in any state: a link still connecting stops at once, never reaching ONLINE first.
 */
static void step(void)
{
    if (!s_mgr.connect_enabled) {
        if (s_mgr.state == SYS_MQTT_LINK_STATE_ONLINE) {
            err_free(sys_mqtt_client_disconnect(&s_mgr.mqtt));
        }
        if (s_mgr.state != SYS_MQTT_LINK_STATE_OFFLINE) {
            close_session();
            s_mgr.state = SYS_MQTT_LINK_STATE_OFFLINE;
        }
        return;
    }

    switch (s_mgr.state) {
    case SYS_MQTT_LINK_STATE_OFFLINE:
        step_offline();
        break;
    case SYS_MQTT_LINK_STATE_CONNECTING:
        step_connecting();
        break;
    case SYS_MQTT_LINK_STATE_ONLINE:
        step_online();
        break;
    }
}

/**
 * @brief A PUBLISH arrives, on the worker: it goes to the reader of every channel whose subscribe filter matches the
 * topic; with none it is dropped, and so is an empty payload.
 * @param ctx         Unused (the link).
 * @param topic       The topic (`topic_len` bytes, no NUL).
 * @param topic_len   Length of `topic` in bytes.
 * @param payload     The payload, in the client's receive buffer.
 * @param payload_len Length of `payload` in bytes.
 */
static void on_message(void *ctx, const char *topic, size_t topic_len, const uint8_t *payload, size_t payload_len)
{
    (void)ctx;
    if (payload_len == 0u) {
        return;
    }

    sys_mqtt_link_rx_t rx[CONFIG_SYS_MQTT_PROVIDERS_MAX];
    void *rx_ctx[CONFIG_SYS_MQTT_PROVIDERS_MAX];
    size_t count = find_readers(topic, topic_len, payload, payload_len, rx, rx_ctx);
    for (size_t i = 0u; i < count; i++) {
        rx[i](rx_ctx[i], payload, (uint32_t)payload_len);
    }
}

err_h sys_mqtt_link_init(const char *broker_host, uint16_t broker_port, const char *client_id)
{
    if (!broker_ok(broker_host, broker_port) || s_mgr.initialized) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }

    ERR_TRY(sys_mqtt_client_init(&s_mgr.mqtt, &s_tcp_ops, &s_sock, client_id));
    strcpy(s_mgr.broker_host, broker_host);
    s_mgr.broker_port = broker_port;
    s_mgr.connect_enabled = false; /* until sys_mqtt_link_connect, which makes the worker */
    s_mgr.initialized = true;
    return NULL;
}

/**
 * @brief Makes the worker task at the first connect and keeps it; logs what its stack took of the internal heap.
 * @return NULL, or ERR_MQTT_NO_MEM when the task cannot be created.
 */
static err_h ensure_worker(void)
{
    if (s_mgr.worker_task != NULL) {
        return NULL;
    }
    uint32_t before = board_mem_free_size(BOARD_MEM_INTERNAL);
    if (xTaskCreatePinnedToCore(mqtt_worker_task, "mqtt_worker", CONFIG_SYS_MQTT_WORKER_STACK_SIZE, NULL,
                                CONFIG_SYS_MQTT_WORKER_TASK_PRIO, &s_mgr.worker_task, U_CORE_IO) != pdPASS) {
        s_mgr.worker_task = NULL;
        return ERR_NEW(ERR_MQTT_NO_MEM);
    }
    ESP_LOGI(TAG, "worker started: internal heap %u -> %u B free", (unsigned)before,
             (unsigned)board_mem_free_size(BOARD_MEM_INTERNAL));
    return NULL;
}

err_h sys_mqtt_link_set_broker(const char *broker_host, uint16_t broker_port)
{
    if (!s_mgr.initialized || !broker_ok(broker_host, broker_port)) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }

    U_MUTEX_GUARD(g_mqtt_link_lock);
    strcpy(s_mgr.broker_host, broker_host);
    s_mgr.broker_port = broker_port;
    return NULL;
}

err_h sys_mqtt_link_get_broker(char *host_buf, size_t max_len, uint16_t *out_port)
{
    U_MUTEX_GUARD(g_mqtt_link_lock);
    ERR_TRY(copy_out(s_mgr.broker_host, host_buf, max_len));
    *out_port = s_mgr.broker_port;
    return NULL;
}

err_h sys_mqtt_link_connect(void)
{
    if (!s_mgr.initialized) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }

    ERR_TRY(ensure_worker());
    s_mgr.connect_enabled = true;
    __atomic_store_n(&s_mgr.connect_asked, true, __ATOMIC_RELEASE); /* not a cancel: a failing try would arm it again */
    xTaskNotifyGive(s_mgr.worker_task);
    return NULL;
}

err_h sys_mqtt_link_disconnect(void)
{
    if (!s_mgr.initialized) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }

    s_mgr.connect_enabled = false;
    if (s_mgr.worker_task != NULL) {
        xTaskNotifyGive(s_mgr.worker_task);
    }
    return NULL;
}

err_h sys_mqtt_link_set_login(const char *username, const char *password, uint16_t keepalive_sec)
{
    if (!s_mgr.initialized) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }
    sys_mqtt_client_set_keepalive(&s_mgr.mqtt, keepalive_sec);
    return sys_mqtt_client_set_credentials(&s_mgr.mqtt, username, password);
}

err_h sys_mqtt_link_get_login(char *user_buf, size_t max_len, uint16_t *out_keepalive_sec)
{
    ERR_TRY(copy_out(sys_mqtt_client_get_username(&s_mgr.mqtt), user_buf, max_len));
    *out_keepalive_sec = sys_mqtt_client_get_keepalive(&s_mgr.mqtt);
    return NULL;
}

err_h sys_mqtt_link_get_session(sys_mqtt_client_state_e *out_state, char *id_buf, size_t max_len)
{
    *out_state = sys_mqtt_client_get_state(&s_mgr.mqtt);
    return copy_out(sys_mqtt_client_get_client_id(&s_mgr.mqtt), id_buf, max_len);
}

bool sys_mqtt_link_is_online(void)
{
    return s_mgr.initialized && s_mgr.is_online;
}

bool sys_mqtt_link_is_enabled(void)
{
    return s_mgr.initialized && s_mgr.connect_enabled;
}

err_h sys_mqtt_link_open(uint8_t id, const char *pub, const char *sub, sys_mqtt_link_rx_t rx, void *ctx)
{
    if (!s_mgr.initialized) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }

    ERR_TRY(check_topic(pub, true));
    ERR_TRY(check_topic(sub, false));
    if (pub[0] == '\0' && sub[0] == '\0') {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }

    sys_mqtt_link_channel_t *ch = NULL;
    bool should_sub = false;
    {
        U_MUTEX_GUARD(g_mqtt_link_lock);
        ch = free_channel_locked();
        ERR_CHECK(ch != NULL, ERR_MQTT_PROVIDER_FULL, .count = (uint8_t)CONFIG_SYS_MQTT_PROVIDERS_MAX);
        memset(ch, 0, sizeof(*ch));
        strcpy(ch->pub_topic, pub);
        strcpy(ch->sub_topic, sub);
        ch->rx = rx;
        ch->ctx = ctx;
        ch->id = id;
        ch->in_use = true;
        should_sub = sub[0] != '\0' && s_mgr.is_online && !sub_shared_locked(sub, ch);
    }

    if (should_sub) {
        err_h err = sys_mqtt_client_subscribe(&s_mgr.mqtt, sub, on_message, &s_mgr, NULL);
        if (err != NULL) {
            U_MUTEX_GUARD(g_mqtt_link_lock);
            memset(ch, 0, sizeof(*ch));
            return err;
        }
    }

    return NULL;
}

void sys_mqtt_link_close(uint8_t id)
{
    char sub_topic_copy[SYS_MQTT_LINK_TOPIC_MAX];
    bool should_unsub = false;
    {
        U_MUTEX_GUARD(g_mqtt_link_lock);
        sys_mqtt_link_channel_t *ch = find_channel_locked(id);
        should_unsub = ch->sub_topic[0] != '\0' && s_mgr.is_online && !sub_shared_locked(ch->sub_topic, ch);
        memcpy(sub_topic_copy, ch->sub_topic, sizeof(sub_topic_copy));
        memset(ch, 0, sizeof(*ch));
    }

    if (should_unsub) {
        err_free(sys_mqtt_client_unsubscribe(&s_mgr.mqtt, sub_topic_copy, NULL));
    }
}

/**
 * @brief Queues one message: an item of `topic`, its NUL and the payload; the worker publishes it (publish_queued).
 * @param topic   The topic, NUL-terminated.
 * @param head    The payload, or its first part: 1..SYS_MQTT_MAX_MSG_SIZE bytes in all.
 * @param body    The rest of a payload in two parts, else empty.
 * @param flags   CMD_SEND_*, as link_txq_push takes them.
 * @param wait_ms How long to wait for room [ms].
 * @return NULL on success, ERR_MQTT_BAD_ARG for an empty payload, ERR_MQTT_BUFFER_FULL for a payload too long,
 * ERR_MQTT_NOT_CONNECTED before the queue exists, or ERR_BUSY when the queue does not take it.
 */
static err_h enqueue(const char *topic, cmd_in_t head, cmd_in_t body, cmd_send_flag_e flags, uint32_t wait_ms)
{
    const uint32_t len = head.len + body.len;
    if (len == 0u) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }
    if (len > SYS_MQTT_MAX_MSG_SIZE) {
        return ERR_NEW(ERR_MQTT_BUFFER_FULL, .needed_len = len, .buffer_len = SYS_MQTT_MAX_MSG_SIZE);
    }
    /* Before the link is first online there is no queue: nothing is kept for later. */
    link_txq_h txq = __atomic_load_n(&s_mgr.txq, __ATOMIC_ACQUIRE);
    if (txq == NULL) {
        return ERR_NEW(ERR_MQTT_NOT_CONNECTED);
    }

    const cmd_in_t parts[] = {{.data = (const uint8_t *)topic, .len = (uint32_t)strlen(topic) + 1u}, head, body};
    if (!link_txq_push(txq, parts, ARRAY_LEN(parts), flags, wait_ms)) {
        return ERR_NEW(ERR_BUSY);
    }

    /* The worker sleeps on its notification, not in the queue: it also reads the socket and steps the connection. */
    xTaskNotifyGive(s_mgr.worker_task); /* the queue is made by the worker: it is there */
    return NULL;
}

err_h sys_mqtt_link_send(uint8_t id, cmd_in_t head, cmd_in_t body, cmd_send_flag_e flags, uint32_t wait_ms)
{
    /* The topic as it is when sent: a "/+" reply goes to the peer of the last message in before it. */
    char topic[SYS_MQTT_LINK_TOPIC_MAX];
    ERR_TRY(lookup_pub_topic(id, topic, sizeof(topic)));
    if (topic[0] == '\0') {
        return NULL; /* no peer yet: dropped */
    }
    return enqueue(topic, head, body, flags, wait_ms);
}

err_h sys_mqtt_link_publish(const char *topic, const uint8_t *data, uint32_t len, cmd_send_flag_e flags,
                            uint32_t wait_ms)
{
    ERR_TRY(check_topic(topic, true));
    if (topic[0] == '\0' || sys_mqtt_topic_is_wild(topic)) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }
    return enqueue(topic, (cmd_in_t){data, len}, (cmd_in_t){0}, flags, wait_ms);
}

err_h sys_mqtt_link_set_topic(uint8_t id, bool pub, const char *topic)
{
    ERR_TRY(check_topic(topic, pub));

    char old_sub[SYS_MQTT_LINK_TOPIC_MAX];
    bool unsub = false;
    bool sub = false;
    {
        U_MUTEX_GUARD(g_mqtt_link_lock);
        sys_mqtt_link_channel_t *ch = find_channel_locked(id);
        char *field = pub ? ch->pub_topic : ch->sub_topic;
        const char *other = pub ? ch->sub_topic : ch->pub_topic;
        if (topic[0] == '\0' && other[0] == '\0') {
            return ERR_NEW(ERR_MQTT_BAD_ARG);
        }
        if (strcmp(field, topic) == 0) {
            return NULL;
        }

        memcpy(old_sub, ch->sub_topic, sizeof(old_sub));
        if (!pub && s_mgr.is_online) {
            unsub = old_sub[0] != '\0' && !sub_shared_locked(old_sub, ch);
            sub = topic[0] != '\0' && !sub_shared_locked(topic, ch);
        }
        strcpy(field, topic);
    }

    return sync_sub_topic_online(old_sub, unsub, topic, sub);
}

err_h sys_mqtt_link_get_topic(uint8_t id, bool pub, char *buf, size_t max_len)
{
    U_MUTEX_GUARD(g_mqtt_link_lock);
    const sys_mqtt_link_channel_t *ch = find_channel_locked(id);
    if (ch == NULL) {
        return ERR_NEW(ERR_MQTT_BAD_ARG);
    }
    return copy_out(pub ? ch->pub_topic : ch->sub_topic, buf, max_len);
}

bool sys_mqtt_link_poll_rx(uint8_t id, uint32_t *seq, uint8_t *buf, size_t max_len, size_t *out_len)
{
    if (seq == NULL || out_len == NULL || (max_len > 0u && buf == NULL)) {
        return false;
    }
    U_MUTEX_GUARD(g_mqtt_link_lock);
    const sys_mqtt_link_channel_t *ch = find_channel_locked(id);
    if (ch == NULL || ch->rx_seq == 0u || ch->rx_seq == *seq) {
        return false;
    }
    size_t n = ch->last_rx_len < max_len ? (size_t)ch->last_rx_len : max_len;
    if (n > 0u) {
        memcpy(buf, ch->last_rx, n);
    }
    *out_len = n;
    *seq = ch->rx_seq;
    return true;
}
