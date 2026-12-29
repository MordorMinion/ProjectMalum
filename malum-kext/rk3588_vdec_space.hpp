// SPDX-License-Identifier: MIT
#pragma once
/* The programs that use the RK3588's video decoder, and their memory. Each has an address space of its own, with nothing in it
 * but its buffers: whatever a program writes into a job's registers, the decoder reaches nothing else. Without I/O and without
 * locks, for tests: the caller lets one in at a time.
 *
 * Memory is a program's or the system's, held in place:
 *     uint64_t bytes() const; bool piece(uint64_t offset, uint64_t &pa, uint64_t &bytes) const; void close();
 * bytes() and all pieces are multiples of kPageBytes. */

#include "rk3588_vdec_tables.hpp"

namespace malum::vdec {

/* Another device that sees the same buffers at the same addresses, with tables of its own: none. */
struct NoOther {
    bool map(uint32_t, uint32_t, const auto &) noexcept { return true; }
    void unmap(uint32_t, uint32_t, uint64_t) noexcept {}
    void gone(uint32_t) noexcept {}
};

template <class Entries, class Memory>
bool map_memory(Tables &tables, uint32_t directory, uint32_t address, const Memory &memory) noexcept {
    uint64_t offset = 0u, pa = 0u, bytes = 0u;
    for (; offset < memory.bytes(); offset += bytes)
        if (!memory.piece(offset, pa, bytes) || bytes == 0u ||
            !mmu_map<Entries>(tables, directory, address + static_cast<uint32_t>(offset), pa, bytes))
            return false;
    return true;
}

template <class Memory, class Other = NoOther> class Space {
  public:
    static constexpr uint32_t kClients = 32u, kBuffers = 2048u;
    static constexpr uint32_t kFirstAddress = 0x00100000u, kAddressEnd = 0xf0000000u, kAddressStep = 0x10000u;

    struct Client {
        const void *owner;
        uint32_t directory;
    };
    struct Buffer {
        const void *owner;
        Memory memory;
        uint32_t address;
    };
    enum class Opened { yes, too_many, no_memory };

    /* All of it has been zero until now. `words`: kTables pages at `pa`, not cached. */
    void begin(volatile uint32_t *words, uint64_t pa) noexcept {
        tables_.words = words;
        tables_.pa = pa;
    }
    Other &other() noexcept { return other_; }

    Opened open(const void *owner) noexcept {
        Client *client = client_of(nullptr);
        if (!client) return Opened::too_many;
        const uint32_t directory = table_take(tables_);
        if (directory == kTables) return Opened::no_memory;
        *client = {owner, directory};
        return Opened::yes;
    }
    const Client *client(const void *owner) const noexcept {
        for (const Client &c : client_)
            if (owner && c.owner == owner) return &c;
        return nullptr;
    }
    uint32_t number(const Client &client) const noexcept { return static_cast<uint32_t>(&client - client_); }
    /* Where the first of the client's tables is */
    uint64_t table(const Client &client) const noexcept {
        return tables_.pa + uint64_t{client.directory} * kPageBytes;
    }

    /* Takes the memory over, also when there is no room: then it is closed. 0: no room. */
    uint32_t add(const void *owner, Memory &memory) noexcept {
        const Client *who = client(owner);
        uint32_t i = 0u;
        while (i < kBuffers && buffer_[i].owner)
            ++i;
        const uint32_t address = who && i < kBuffers ? room(owner, memory.bytes()) : 0u;
        if (address == 0u) {
            memory.close();
            return 0u;
        }
        buffer_[i] = {owner, memory, address};
        if (!map_memory<RockchipEntries>(tables_, who->directory, address, memory) ||
            !other_.map(number(*who), address, memory)) {
            free(buffer_[i], *who);
            return 0u;
        }
        return i + 1u;
    }
    const Buffer *buffer(const void *owner, uint32_t handle) const noexcept {
        const bool there = owner && handle != 0u && handle <= kBuffers && buffer_[handle - 1u].owner == owner;
        return there ? &buffer_[handle - 1u] : nullptr;
    }
    template <class F> bool each(const void *owner, F visit) const noexcept {
        for (const Buffer &b : buffer_)
            if (owner && b.owner == owner && !visit(b)) return false;
        return true;
    }
    bool remove(const void *owner, uint32_t handle) noexcept {
        const Client *who = client(owner);
        if (!who || !buffer(owner, handle)) return false;
        free(buffer_[handle - 1u], *who);
        return true;
    }

    /* The program is gone, and no device works for it. */
    void close(const void *owner) noexcept {
        Client *who = owner ? client_of(owner) : nullptr;
        if (!who) return;
        for (Buffer &b : buffer_)
            if (b.owner == owner) free(b, *who);
        mmu_free(tables_, who->directory);
        other_.gone(number(*who));
        *who = {};
    }
    /* The program is gone, but the decoder may still write to its memory: nothing of it is ever used again. */
    void keep(const void *owner) noexcept {
        Client *who = owner ? client_of(owner) : nullptr;
        if (!who) return;
        for (Buffer &b : buffer_)
            if (b.owner == owner) b.owner = this;
        who->owner = this;
    }

  private:
    Client *client_of(const void *owner) noexcept {
        for (Client &c : client_)
            if (c.owner == owner) return &c;
        return nullptr;
    }
    /* Room for `bytes` and an empty page behind them, 0 if there is none */
    uint32_t room(const void *owner, uint64_t bytes) const noexcept {
        if (bytes == 0u || bytes % kPageBytes != 0u || bytes >= kAddressEnd) return 0u;
        uint64_t at = kFirstAddress;
        for (bool moved = true; moved;) {
            moved = false;
            for (const Buffer &b : buffer_) {
                if (b.owner != owner) continue;
                const uint64_t end = uint64_t{b.address} + b.memory.bytes() + kPageBytes;
                if (at >= end || at + bytes + kPageBytes <= b.address) continue;
                at = (end + kAddressStep - 1u) & ~uint64_t{kAddressStep - 1u};
                moved = true;
            }
        }
        return at + bytes + kPageBytes <= kAddressEnd ? static_cast<uint32_t>(at) : 0u;
    }
    void free(Buffer &b, const Client &who) noexcept {
        mmu_unmap(tables_, who.directory, b.address, b.memory.bytes());
        other_.unmap(number(who), b.address, b.memory.bytes());
        b.memory.close();
        b = {};
    }

    Tables tables_;
    Client client_[kClients];
    Buffer buffer_[kBuffers];
    Other other_;
};

} // namespace malum::vdec
