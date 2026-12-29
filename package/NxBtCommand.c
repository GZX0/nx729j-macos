/* SPDX-License-Identifier: GPL-2.0-only */
/* NX729J adapter for QcaBluetooth 2e10ce0. Only qbt_linux.c calls through
 * this gate. Leave qbt_core's H4 reassembly and the pinned btqca.c intact. */
#include "qbt_internal.h"
#include "NxBtFirmware.h"

int nx_bt_command(struct qbt *, uint16_t, const void *, unsigned, uint8_t, uint8_t *, size_t *);

int nx_bt_command(struct qbt *q, uint16_t op, const void *request, unsigned bytes,
                  uint8_t event, uint8_t *reply, size_t *length) {
    const int rc = qbt_command(q, op, request, bytes, event, reply, length);
    if (op != 0xfc00 || event || bytes != 1 || !request) return rc;
    const uint8_t part = *(const uint8_t *)request;
    if (part != 0x19 && part != 0x23) return rc;
    if (rc) {
        /* A timeout is terminal even if the Linux caller ignores it. */
        qbt_fail(q, rc);
        return rc;
    }

    NxBtVersion version = {0};
    NxBtFile file;
    NxBtResult result;
    if (part == 0x19) {
        /* Refuse incompatible controllers before even switching baud. */
        result = nx_bt_version(reply, *length, &version);
        if (result == NxBtOk) result = nx_bt_select(&version, NxBtPatch, 0, &file);
    } else {
        /* Linux checks only the minimum BID length and allows its caller
         * to proceed to generic NVM after a failed read. Require exactly
         * one complete BID and a verified matching A17 file instead. */
        uint16_t board = 0;
        result = nx_bt_board(reply, *length, &board);
        if (result == NxBtOk) {
            struct qbt_info info;
            qbt_get_info(q, &info);
            if (info.state != 1 || info.error) result = NxBtBadReply;
            else {
                version = (NxBtVersion){info.product, info.soc, info.rom, info.patch};
                result = nx_bt_select(&version, NxBtNvm, board, &file);
            }
        }
    }
    if (result == NxBtOk) return 0;
    *length = 0;
    const int error = result == NxBtBadReply ? -EIO : -ENXIO;
    qbt_fail(q, error);
    return error;
}
