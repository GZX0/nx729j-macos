/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Exercise both ends of the real transport, including the reserved
 * READ_NOTIF slot. The application drains RX while TX is completely full. */
#include <assert.h>
#include <string.h>
#include "QcomGlink.h"

enum { Ring = 256, Count = 4 };
struct endpoint {
    QcomGlink link;
    QcomGlinkChannel *pmic;
    uint32_t head, tail;
    uint8_t fifo[Ring], storage[Count * 64];
    unsigned received, kicks, downs, kickedHead, kickedTail;
};
static struct endpoint ap, dsp;

static QcomGlinkFifo fifo(struct endpoint *s)
{
    QcomGlinkFifo f = {&s->head, &s->tail, s->fifo, Ring};
    return f;
}
static void kick(void *ctx)
{
    struct endpoint *s = ctx;
    assert(!s->link.kick_pending);
    s->kickedHead = *s->link.tx.head;
    s->kickedTail = *s->link.rx.tail;
    ++s->kicks;
}
static void state(void *ctx, QcomGlinkChannel *c, int up)
{
    struct endpoint *s = ctx;
    assert(c == s->pmic);
    if (!up) ++s->downs;
}
static void receive(void *ctx, QcomGlinkChannel *c, const uint8_t *p, uint32_t n)
{
    struct endpoint *s = ctx;
    assert(c == s->pmic && n && p[0] == (uint8_t)s->received);
    ++s->received;
}
static void pump(void)
{
    for (unsigned i = 0; i < 8; ++i) {
        assert(qcom_glink_poll(&ap.link) >= 0);
        assert(qcom_glink_poll(&dsp.link) >= 0);
    }
    assert(ap.head == ap.tail && dsp.head == dsp.tail);
}
static void setup(unsigned reuse)
{
    const QcomGlinkClient client = {state, receive};
    memset(&ap, 0, sizeof ap);
    memset(&dsp, 0, sizeof dsp);
    qcom_glink_init(&ap.link, fifo(&ap), fifo(&dsp), kick, &ap);
    qcom_glink_init(&dsp.link, fifo(&dsp), fifo(&ap), kick, &dsp);
    dsp.link.features = reuse;
    ap.pmic = qcom_glink_channel(&ap.link, "PMIC_RTR_ADSP_APPS", 64, Count, ap.storage, &client, &ap, 0);
    dsp.pmic = qcom_glink_channel(&dsp.link, "PMIC_RTR_ADSP_APPS", 64, Count, dsp.storage, &client, &dsp, 1);
    pump();
    assert(ap.pmic->up && dsp.pmic->up && ap.link.features == reuse && dsp.link.features == reuse);
}
static unsigned available(QcomGlinkChannel *c)
{
    unsigned count = 0;
    for (unsigned i = 0; i < QCOM_GLINK_MAX_REMOTE_INTENTS; ++i)
        count += c->remote[i].valid && !c->remote[i].busy;
    return count;
}
static void send(struct endpoint *s, unsigned n, unsigned seq)
{
    uint8_t payload[64] = {0};
    payload[0] = (uint8_t)seq;
    assert(qcom_glink_send(&s->link, s->pmic, payload, n) == QcomGlinkOk);
}
static void congest(void)
{
    /* 80 + 80 + 72 consumes every ordinary byte of the AP TX FIFO.
     * Four PMIC frames in the opposite direction use all local intents. */
    const unsigned sent = dsp.received, replies = ap.received;
    send(&ap, 64, sent);
    send(&ap, 64, sent + 1);
    send(&ap, 56, sent + 2);
    assert(!qcom_glink_tx_avail(&ap.link.tx));
    for (unsigned i = 0; i < Count; ++i) send(&dsp, 24, replies + i);
    assert(qcom_glink_poll(&ap.link) == Count);
    assert(ap.received == replies + Count && !available(dsp.pmic) && dsp.head == dsp.tail);
}
static void recovery(unsigned reuse)
{
    setup(reuse);
    for (unsigned i = 0; i < 64; ++i) {
        const uint32_t before = ap.link.tx_messages;
        congest();
        assert(ap.link.tx_messages == before + 4 && ap.fifo[(ap.head + Ring - 8) % Ring] == QCOM_GLINK_READ_NOTIF);
        pump();
        assert(available(dsp.pmic) == Count && available(ap.pmic) == Count);
        assert(ap.received == (i+1)*Count && dsp.received == (i+1)*3);
        assert(!ap.link.dropped && !dsp.link.dropped);
    }
}
static void inject(struct endpoint *s, const uint8_t *payload, unsigned n)
{
    assert(qcom_glink_tx_avail(&s->link.tx) >= n && !(n % 8));
    for (unsigned i = 0; i < n; ++i) {
        s->fifo[s->head] = payload[i];
        s->head = (s->head + 1) % Ring;
    }
}
static void fill_signals(void)
{
    const uint8_t signals[8] = {QCOM_GLINK_SIGNALS, 0, 1};
    while (qcom_glink_tx_avail(&ap.link.tx)) inject(&ap, signals, sizeof signals);
}
static void doorbells(unsigned reuse)
{
    setup(reuse);
    const unsigned kicks = ap.kicks;
    const unsigned tx = ap.head;
    const uint8_t request[8] = {QCOM_GLINK_READ_NOTIF};
    inject(&dsp, request, sizeof request);
    /* The peer needs the new RX tail even if our TX head never moved. */
    assert(qcom_glink_poll(&ap.link) == 1 && ap.kicks == kicks + 1);
    assert(ap.kickedTail == dsp.head && ap.kickedHead == tx && ap.head == tx);
    assert(!qcom_glink_poll(&ap.link) && ap.kicks == kicks + 1);
    send(&ap, 64, 0);
    assert(ap.kicks == kicks + 2 && ap.kickedHead == ap.head && ap.head != tx);
    fill_signals();
    const uint8_t payload[1] = {1};
    assert(qcom_glink_send(&ap.link, ap.pmic, payload, 1) == QcomGlinkAgain);
    assert(ap.kicks == kicks + 3 && ap.kickedHead == ap.head);
    assert(ap.fifo[(ap.head + Ring - 8) % Ring] == QCOM_GLINK_READ_NOTIF);
    assert(qcom_glink_send(&ap.link, ap.pmic, payload, 1) == QcomGlinkAgain && ap.kicks == kicks + 3);
    pump();
    assert(dsp.received == 1 && dsp.kickedTail == ap.head);
}
static void partial(unsigned reuse)
{
    setup(reuse);
    fill_signals();
    for (unsigned k = 0; k < Count; ++k) send(&dsp, 24, k);
    assert(qcom_glink_poll(&ap.link) == Count && ap.received == Count);
    /* Peer consumes exactly two SIGNALS, leaving room for one DONE but
     * no subsequent advertisement. All other intents remain occupied. */
    ap.tail = (ap.tail + 16) % Ring;
    const unsigned at = ap.head;
    assert(qcom_glink_tx_avail(&ap.link.tx) == 8);
    assert(qcom_glink_poll(&ap.link) == 0);
    assert(ap.fifo[at] == (reuse ? QCOM_GLINK_RX_DONE_W_REUSE : QCOM_GLINK_RX_DONE));
    assert(ap.fifo[(at+4)%Ring] == 1 && ap.fifo[(at+8)%Ring] == QCOM_GLINK_READ_NOTIF);
    assert(ap.pmic->local[0].advertised == reuse);
    for (unsigned k = 1; k < Count; ++k) assert(ap.pmic->local[k].advertised);
    /* A peer attempting to overwrite a pending intent cannot deliver it
     * a second time or consume the return intended for its first packet. */
    const uint8_t duplicate[24] = {QCOM_GLINK_TX_DATA, 0, 1, 0, 2, 0, 0, 0, 1};
    inject(&dsp, duplicate, sizeof duplicate);
    assert(qcom_glink_poll(&ap.link) == 1 && ap.link.dropped == 1);
    const unsigned before = ap.link.tx_messages;
    for (unsigned k = 0; k < 64; ++k) assert(qcom_glink_poll(&ap.link) == 0);
    assert(ap.received == Count && ap.link.tx_messages == before);
    pump();
    assert(available(dsp.pmic) == Count && ap.received == Count);
}
static void fragmented(unsigned reuse)
{
    setup(reuse);
    fill_signals();
    const uint8_t first[24] = {QCOM_GLINK_TX_DATA, 0, 1, 0, 1, 0, 0, 0, 8, 0, 0, 0, 8};
    const uint8_t last[24] = {QCOM_GLINK_TX_DATA_CONT, 0, 1, 0, 1, 0, 0, 0, 8};
    dsp.pmic->remote[0].busy = 1;
    inject(&dsp, first, sizeof first);
    assert(qcom_glink_poll(&ap.link) == 1 && !ap.received && ap.pmic->local[0].fill == 8);
    inject(&dsp, last, sizeof last);
    assert(qcom_glink_poll(&ap.link) == 1 && ap.received == 1 && !ap.pmic->local[0].fill);
    inject(&dsp, last, sizeof last);
    assert(qcom_glink_poll(&ap.link) == 1 && ap.received == 1 && ap.link.dropped == 1);
    pump();
    assert(ap.received == 1 && available(dsp.pmic) == Count);
}
static void disconnect(unsigned reuse, unsigned replace)
{
    setup(reuse);
    fill_signals();
    send(&dsp, 24, 0);
    assert(qcom_glink_poll(&ap.link) == 1 && ap.received == 1);
    if (replace) {
        uint8_t open[32] = {QCOM_GLINK_OPEN, 0, 7, 0, 19};
        memcpy(open + 8, "PMIC_RTR_ADSP_APPS", 19);
        inject(&dsp, open, sizeof open);
    } else {
        const uint8_t close[8] = {QCOM_GLINK_CLOSE, 0, 1};
        inject(&dsp, close, sizeof close);
        /* Eight free bytes must not result in a repeated CLOSE_ACK. */
        ap.tail = (ap.tail + 16) % Ring;
        const unsigned at = ap.head;
        assert(qcom_glink_poll(&ap.link) == 0);
        assert(ap.fifo[at] == QCOM_GLINK_READ_NOTIF && ap.head == (at+8)%Ring);
    }
    ap.tail = ap.head;
    const uint32_t before = ap.link.tx_messages;
    assert(qcom_glink_poll(&ap.link) == 1 && ap.downs == 1 && !ap.pmic->up);
    assert(ap.fifo[ap.tail] == (replace ? QCOM_GLINK_OPEN_ACK : QCOM_GLINK_CLOSE_ACK));
    assert(ap.fifo[(ap.tail+8)%Ring] == (replace ? QCOM_GLINK_OPEN : QCOM_GLINK_CLOSE));
    assert(qcom_glink_poll(&ap.link) == 0 && ap.link.tx_messages == before + 2);
    assert(ap.received == 1 && !ap.pmic->local[0].done);
}
int main(void)
{
    for (unsigned reuse = 0; reuse <= 1; ++reuse) {
        doorbells(reuse);
        recovery(reuse);
        partial(reuse);
        fragmented(reuse);
        disconnect(reuse, 0);
        disconnect(reuse, 1);
    }
    return 0;
}
