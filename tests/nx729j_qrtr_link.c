/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Exercise the real IPCRTR registration, link callbacks and packet parser.
 * Only the transport and optional sensor clients are replaced. */
#include <assert.h>
#include <string.h>
#include "QcomQrtr.h"
#include "ShengAdsp.h"

extern void sheng_qrtr_start(void);
extern QcomQrtr *sheng_qrtr_handle(void);
extern int sheng_qrtr_find_remote(uint32_t, uint32_t *, uint32_t *);
extern void sheng_qrtr_set_service_hook(QcomQrtrServiceEvent, void *);
extern volatile int32_t native_qrtr_stats[16];
extern char native_qrtr_text[96];

/* Non-Mach-O hosts cannot rely on weak_import. */
/* Even if a legacy object is present it must not reach NX or own its hooks. */
void sheng_als_attach(void) { assert(!NX729J_ADSP); }
int sheng_als_enabled(void) { assert(!NX729J_ADSP); return 0; }
void sheng_tftp_attach(void) { assert(0); }
void sheng_fastrpc_start(void) { assert(0); }

struct ShengAdspChannel {
    const ShengAdspClient *client;
    void *context;
    unsigned hello, announcements, refuse_hello;
    uint32_t destination;
};
static ShengAdspChannel link;
typedef struct { uint32_t service, instance, node, port; int added; } Event;
static Event events[16];
static unsigned event_count;

static void put(uint8_t *p, uint32_t word) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(word >> (8 * i));
}
static uint32_t get(const uint8_t *p) {
    uint32_t word = 0;
    for (unsigned i = 0; i < 4; ++i) word |= (uint32_t)p[i] << (8 * i);
    return word;
}

ShengAdspChannel *sheng_adsp_channel(const char *name, uint32_t size, uint32_t count, int initiator,
                                     const ShengAdspClient *client, void *context) {
    assert(!strcmp(name, "IPCRTR") && size == 1200 && count == 8 && !initiator);
    assert(client && client->state && client->receive);
    link = (ShengAdspChannel){.client = client, .context = context};
    return &link;
}

int sheng_adsp_send(ShengAdspChannel *channel, const void *data, uint32_t length) {
    const uint8_t *p = data;
    assert(channel == &link && length == QCOM_QRTR_HEADER + 20);
    assert(get(p) == 1 && get(p + 8) == 1 && get(p + 12) == QCOM_QRTR_PORT_CTRL);
    assert(get(p + 20) == 20 && get(p + 28) == QCOM_QRTR_PORT_CTRL && get(p + 4) == get(p + 32));
    if (get(p + 4) == QCOM_QRTR_HELLO) {
        if (link.refuse_hello) { --link.refuse_hello; return -1; }
        ++link.hello;
        link.destination = get(p + 24);
    } else {
        assert(get(p + 4) == QCOM_QRTR_NEW_SERVER);
        assert(get(p + 36) == QCOM_SERVLOC_SERVICE && get(p + 40) == QCOM_SERVLOC_INSTANCE);
        assert(get(p + 44) == 1 && get(p + 48) == 1);
        ++link.announcements;
    }
    return 0;
}

static void packet(uint32_t type, uint32_t node, uint32_t service, uint32_t instance, uint32_t port) {
    uint8_t data[QCOM_QRTR_HEADER + 20] = {0};
    put(data, 1); put(data + 4, type); put(data + 8, node); put(data + 12, QCOM_QRTR_PORT_CTRL);
    put(data + 20, 20); put(data + 24, 1); put(data + 28, QCOM_QRTR_PORT_CTRL);
    put(data + 32, type); put(data + 36, service); put(data + 40, instance);
    put(data + 44, node); put(data + 48, port);
    link.client->receive(link.context, data, sizeof data);
}
static void state(int up) { link.client->state(link.context, up); }
static void hook(void *context, QcomQrtr *q, uint32_t svc, uint32_t instance, uint32_t node, uint32_t port, int added) {
    assert(context == &event_count && q == sheng_qrtr_handle() && event_count < 16);
    events[event_count++] = (Event){svc, instance, node, port, added};
}
static void check_event(unsigned i, uint32_t svc, uint32_t instance, uint32_t node, uint32_t port, int added) {
    assert(i < event_count && events[i].service == svc && events[i].instance == instance);
    assert(events[i].node == node && events[i].port == port && events[i].added == added);
}
static void check_remote(uint32_t service, uint32_t node, uint32_t port) {
    uint32_t n = 0, p = 0;
    assert(!sheng_qrtr_find_remote(service, &n, &p) && n == node && p == port);
}
static void check_empty(QcomQrtr *q) {
    assert(!q->remote_count && !q->hello_received && q->remote_node == QCOM_QRTR_NODE_BROADCAST);
    assert(native_qrtr_stats[8] == -1 && !native_qrtr_stats[9] && !native_qrtr_text[0]);
    assert(sheng_qrtr_find_remote(0x42, NULL, NULL) < 0);
}

static void early_hello(void) {
    sheng_qrtr_start();
    QcomQrtr *q = sheng_qrtr_handle();
    assert(native_qrtr_stats[0] == 1 && q->local_count == 1);
    sheng_qrtr_set_service_hook(hook, &event_count);
    packet(QCOM_QRTR_HELLO, 74, 0, 0, 0);
    packet(QCOM_QRTR_NEW_SERVER, 74, 0x42, 0x101, 15);
    assert(link.hello == 1 && link.destination == 74 && link.announcements == 1);
    assert(event_count == 1);
    check_event(0, 0x42, 0x101, 74, 15, 1);
    state(1);
    assert(native_qrtr_stats[10] == 1 && q->hello_sent);
#if NX729J_ADSP
    assert(q->hello_received && q->remote_node == 74 && q->remote_count == 1);
    assert(native_qrtr_stats[0] == 3 && native_qrtr_stats[8] == 74 && native_qrtr_stats[9] == 1);
    assert(!strcmp(native_qrtr_text, "42:101"));
    check_remote(0x42, 74, 15);
    state(1);
    assert(link.hello == 1 && link.announcements == 1 && event_count == 1);
    check_remote(0x42, 74, 15);
#else
    /* Existing boards still start a new session at the up notification. */
    assert(link.hello == 2 && link.destination == QCOM_QRTR_NODE_BROADCAST && native_qrtr_stats[0] == 2);
    check_empty(q);
    packet(QCOM_QRTR_HELLO, 74, 0, 0, 0);
    packet(QCOM_QRTR_NEW_SERVER, 74, 0x42, 0x101, 15);
#endif
    packet(QCOM_QRTR_NEW_SERVER, 74, 0x57, 0x202, 16);
    check_remote(0x57, 74, 16);
    const unsigned before = event_count, sent = link.hello, announced = link.announcements;
    state(0);
    assert(native_qrtr_stats[0] == 1 && native_qrtr_stats[11] == 1 && q->local_count == 1);
#if NX729J_ADSP
    check_empty(q);
    assert(!q->hello_sent && event_count == before + 2);
    const unsigned a = events[before].service == 0x42 ? before : before + 1;
    check_event(a, 0x42, 0x101, 74, 15, 0);
    check_event(a == before ? before + 1 : before, 0x57, 0x202, 74, 16, 0);
    state(0);
    assert(event_count == before + 2);
#else
    assert(q->hello_sent && q->hello_received && q->remote_count == 2 && event_count == before);
    check_remote(0x42, 74, 15);
#endif
    state(1);
    check_empty(q);
    assert(link.hello == sent + 1 && link.destination == QCOM_QRTR_NODE_BROADCAST);
    assert(native_qrtr_stats[0] == 2 && link.announcements == announced);
    packet(QCOM_QRTR_HELLO, 75, 0, 0, 0);
    assert(link.hello == sent + 1 && link.announcements == announced + 1 && native_qrtr_stats[0] == 3);
    packet(QCOM_QRTR_NEW_SERVER, 75, 0x42, 0x303, 30);
    check_remote(0x42, 75, 30);
    check_event(event_count - 1, 0x42, 0x303, 75, 30, 1);
    packet(QCOM_QRTR_BYE, 75, 0, 0, 0);
    check_event(event_count - 1, 0x42, 0x303, 75, 30, 0);
    const unsigned after_bye = event_count;
    state(0);
    assert(event_count == after_bye);
}

static void early_service_and_refusal(void) {
    sheng_qrtr_start(); /* no optional service hook */
    QcomQrtr *q = sheng_qrtr_handle();
    packet(QCOM_QRTR_NEW_SERVER, 74, 0x42, 0x101, 15);
    assert(!q->hello_sent && !q->hello_received && q->remote_count == 1);
    state(1);
    assert(link.hello == 1 && link.destination == QCOM_QRTR_NODE_BROADCAST);
#if NX729J_ADSP
    check_remote(0x42, 74, 15);
#else
    check_empty(q);
#endif
    state(0);
    check_empty(q);
    sheng_qrtr_start();
    link.refuse_hello = 1;
    packet(QCOM_QRTR_HELLO, 74, 0, 0, 0);
    assert(q->hello_received && !q->hello_sent && q->tx_refused == 1 && link.hello == 0);
    state(1);
    assert(link.hello == 1 && q->hello_sent && native_qrtr_stats[5] == 1);
#if NX729J_ADSP
    assert(q->hello_received && link.destination == 74 && native_qrtr_stats[0] == 3);
#else
    assert(!q->hello_received && link.destination == QCOM_QRTR_NODE_BROADCAST);
#endif
}

int main(void) {
    early_hello();
    early_service_and_refusal();
    return 0;
}
