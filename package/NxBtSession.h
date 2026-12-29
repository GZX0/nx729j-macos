// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "NxBtFirmware.h"
#include "NxUartClock.h"
#include "qbt.h"
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

namespace nx_bt {
// NX729J UART14 / QUP2 SE6. The shipped Apple DT lists WLAN only.
// Do not substitute defaults for a present but malformed Bluetooth node.
struct Transport {
    static constexpr uint32_t encoding = 1, baud = 3200000;
    enum Source { Invalid, Adt, Board };
    struct Data {
        const void *bytes;
        size_t size;
        bool exact(const char *value, size_t length) const {
            if (!bytes || size != length) return false;
            for (size_t i = 0; i < length; ++i)
                if (static_cast<const char *>(bytes)[i] != value[i]) return false;
            return true;
        }
        bool word(uint32_t value) const {
            if (!bytes || size != 4) return false;
            for (size_t i = 0; i < 4; ++i)
                if (static_cast<const uint8_t *>(bytes)[i] != uint8_t(value >> (8*i))) return false;
            return true;
        }
    };
    static Source resolve(Data wlan, bool hasNode, Data compatible, Data wire, Data speed) {
        if (!wlan.exact("qcom,wcn7850", sizeof "qcom,wcn7850")) return Invalid;
        if (!hasNode) return Board;
        return compatible.exact("qcom,wcn7850-bt", sizeof "qcom,wcn7850-bt") &&
               wire.word(encoding) && speed.word(baud) ? Adt : Invalid;
    }
};

// One QcaBluetooth executor, one begin()/end() pair around each qbt_boot().
// Supply this as the qbt_platform context and keep the mounted Bluetooth FAT
// volume and scratch alive through end(). No UART, power or partition setup.
class Session final {
    enum class Step { Idle, Patch, Nvm, Both, Failed };
    Step step = Step::Idle;
    const qbt *core = nullptr;
    FatVolume *volume = nullptr;
    NxBtSha256 hash = nullptr;
    uint8_t *scratch = nullptr;
    size_t capacity = 0, borrowed = 0;
    NxBtVersion version{};
    int firstError = 0;
    NxBtResult reason = NxBtOk;
    unsigned failedPart = 0;

    int fail(int error, NxBtResult why = NxBtBadInput) {
        if (step == Step::Idle) return -error;
        // A generic .bin retry must never hide an earlier read or TLV failure.
        if (step != Step::Failed) {
            failedPart = step == Step::Patch ? NxBtPatch : NxBtNvm;
            firstError = -error;
            reason = why;
            step = Step::Failed;
        }
        return firstError;
    }

    static bool prefix(const char *&name, const char *text) {
        while (*text) if (*name++ != *text++) return false;
        return true;
    }

    // QcaBluetooth 2e10ce0 / btqca 1fb56e6 reads FC00/23 after the
    // patch download. Only the canonical filename reaches firmware_get.
    // The numeric BID is not in qbt_info. Never accept a .bin retry.
    static bool boardId(const char *name, uint16_t &board) {
        if (!prefix(name, "hmtnv20.b")) return false;
        unsigned n = 0;
        for (; *name; ++name) {
            if (++n > 3) return false;
            const char c = *name;
            if (c >= '0' && c <= '9') board = uint16_t(board * 16 + c - '0');
            else if (c >= 'a' && c <= 'f') board = uint16_t(board * 16 + c - 'a' + 10);
            else return false;
        }
        return n >= 2;
    }

    int request(const char *name, const uint8_t **data, size_t *size) {
        if (!name || !data || !size || borrowed || (step != Step::Patch && step != Step::Nvm))
            return fail(EINVAL);
        // qbt_boot publishes the FC00/19 result before qca_uart_setup.
        // The patch field describes the controller at entry, not our TLV.
        qbt_info info{};
        qbt_get_info(core, &info);
        if (info.state != 1 || info.error) return fail(EIO, NxBtBadReply);
        if (step == Step::Patch) version = {info.product, info.soc, info.rom, info.patch};
        else if (version.product != info.product || version.soc != info.soc ||
                 version.rom != info.rom || version.patch != info.patch) return fail(EIO, NxBtBadReply);

        const NxBtPart part = step == Step::Patch ? NxBtPatch : NxBtNvm;
        uint16_t board = 0;
        if (!prefix(name, "qca/") || (part == NxBtNvm && !boardId(name, board)))
            return fail(ENOENT);
        NxBtFile file{};
        const auto selected = nx_bt_select(&version, part, board, &file);
        if (selected != NxBtOk) return fail(ENOENT, selected);
        const char *expected = file.path;
        if (!prefix(expected, "image/") || !prefix(name, expected) || *name) return fail(ENOENT);
        size_t verified = 0;
        const auto result = nx_bt_read(volume, &version, part, board, hash, scratch, capacity, &verified);
        if (result != NxBtOk) return fail(EIO, result);
        if (!verified || verified != file.bytes) return fail(EIO, NxBtBadSize);
        borrowed = verified;
        *data = scratch;
        *size = verified;
        return 0;
    }

public:
    constexpr Session() = default;
    Session(const Session &) = delete;
    Session &operator=(const Session &) = delete;

    // end() returns false for both an incomplete boot and a retained loan.
    // Only an idle session has released all references to the backing store.
    bool idle() const { return step == Step::Idle; }
    NxBtResult failure() const { return reason; }
    unsigned failurePart() const { return failedPart; }

    bool begin(const qbt *q, FatVolume *fat, NxBtSha256 sha256, uint8_t *buffer, size_t bytes) {
        if (step != Step::Idle) {
            // An unclosed boot must never qualify a later NVM request.
            fail(EINVAL);
            return false;
        }
        if (!q || !fat || !fat->read || !sha256 || !buffer || !bytes) return false;
        firstError = 0;
        failedPart = 0;
        reason = NxBtOk;
        core = q;
        volume = fat;
        hash = sha256;
        scratch = buffer;
        capacity = bytes;
        step = Step::Patch;
        return true;
    }

    static int get(void *context, const char *name, const uint8_t **data, size_t *size) {
        if (data) *data = nullptr;
        if (size) *size = 0;
        return context ? static_cast<Session *>(context)->request(name, data, size) : -EINVAL;
    }
    static void put(void *context, const uint8_t *data, size_t size) {
        if (!context) return;
        auto &s = *static_cast<Session *>(context);
        if (!s.borrowed || data != s.scratch || size != s.borrowed) {
            s.fail(EINVAL);
            return;
        }
        s.borrowed = 0;
        // Linux copies and releases the file BEFORE sending it. This tracks
        // request order only. The controller result comes from qbt_boot.
        if (s.step == Step::Patch) s.step = Step::Nvm;
        else if (s.step == Step::Nvm) s.step = Step::Both;
    }

    bool end() {
        if (borrowed) {
            fail(EINVAL);
            return false;
        }
        const bool complete = step == Step::Both;
        step = Step::Idle;
        version = {};
        core = nullptr;
        volume = nullptr;
        hash = nullptr;
        scratch = nullptr;
        capacity = 0;
        return complete;
    }
};
} // namespace nx_bt
