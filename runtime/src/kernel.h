// Kernel objects shared by kernel.cpp and ipc.cpp.
#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <vector>
#include <string>

#include <nx/runtime.h>

namespace nx {

struct KObject {
    virtual ~KObject() = default;
    virtual bool signaled() const { return false; }
    virtual void consume() {}
};

struct KThread : KObject {
    std::weak_ptr<KThread> self;
    uint32_t handle = 0;
    uint64_t id = 0;
    CPU ctx{};
    uint64_t tls = 0;
    uint64_t entry = 0;
    int64_t host_tid = 0;
    uint64_t last_yield = 0;  // svcSleepThread(0) back-off
    uint32_t yields = 0;
    uint64_t last_tick_call = 0;  // nn::os::GetSystemTick back-off
    uint32_t tick_spins = 0;
    int prio = 44, core = 0;
    std::atomic<const char*> hle{nullptr};  // the HLE function it is in (for the stall report), null in guest code
    bool started = false, exited = false, cancel = false;
    bool is_main = false;   // the first guest thread (nnMain): runs the game, never parked by the rollback gate
    bool in_guest = false;  // non-main thread is currently executing guest code (between HLE calls)
    // wait state (under the kernel lock)
    bool wake = false;
    uint32_t wait_result = 0;
    uint64_t wait_mutex = 0, wait_key = 0, wait_addr = 0;
    uint32_t wait_tag = 0;
    std::condition_variable_any cv;  // this thread's own wake-up (with the kernel lock)
    bool signaled() const override { return exited; }
};

struct EventState {
    bool signaled = false;
};

struct KEvent : KObject {
    std::shared_ptr<EventState> state;
    bool signaled() const override { return state->signaled; }
};

struct KSharedMemory : KObject {
    uint64_t size = 0;
    uint64_t host = 0;  // backing memory the service writes to (kernel region)
    std::string name;
};

struct KTransferMemory : KObject {
    uint64_t addr = 0, size = 0;
};

uint32_t handle_add(std::shared_ptr<KObject> o);
std::shared_ptr<KObject> handle_get(uint32_t h);
void handle_close(uint32_t h);
void notify_all();
KThread* self_thread();
void backtrace(CPU& c);
uint64_t heap_size();  // svcSetHeapSize's current size

// svc_process.cpp
uint64_t get_info(uint32_t type, uint32_t handle, uint64_t sub, uint32_t& rc);
uint32_t set_thread_core_mask(uint32_t handle, int32_t ideal, uint64_t mask);
uint32_t map_transfer_memory(uint32_t handle, uint64_t addr, uint64_t size);
uint32_t unmap_transfer_memory(uint32_t handle, uint64_t addr, uint64_t size);
// Initial static TLS of main (its .tdata), copied to tp+0x10 of every thread created afterwards.
void set_tls_template(uint64_t start, uint64_t end);
void init_tls_block(uint64_t block);

// ipc.cpp
uint32_t ipc_connect(const char* port, uint64_t* out_handle);
uint32_t ipc_request(CPU& c, uint32_t handle, uint64_t buf, uint64_t size);
uint32_t map_shared_memory(KSharedMemory& s, uint64_t addr, uint64_t size);

// Rollback replay gate: parks every non-main guest thread at an HLE boundary so restoring guest memory cannot
// race guest code running on another host thread (network thread, SDK workers...). Called by loader.cpp's HLE
// thunk dispatch and by rewind.cpp around restore/replay.
void hle_guest_gate_enter(KThread* t);
void hle_guest_gate_leave(KThread* t);
void guest_quiesce_begin();
void guest_quiesce_end();
// [lo, hi) guest-memory ranges belonging to non-main guest threads (stacks/TLS) that the rewind engine must not
// roll back: those threads keep their live CPU context and would otherwise see their stacks reverted underneath.
int guest_other_thread_memory(uint64_t* out_pairs, int max_pairs);

}  // namespace nx
