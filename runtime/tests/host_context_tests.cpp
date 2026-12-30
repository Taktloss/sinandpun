#include "host_context.h"

#include <cstdlib>

namespace {
// The worker yields twice; each return to the scheduler must preserve both
// context identities and the worker's continuation point.
HostContext::Handle g_scheduler = nullptr;
HostContext::Handle g_worker = nullptr;
int g_steps = 0;

void Worker(void*)
{
    if (!HostContext::IsCurrent(g_worker)) {
        std::abort();
    }
    ++g_steps;
    HostContext::Switch(g_scheduler);
    if (!HostContext::IsCurrent(g_worker)) {
        std::abort();
    }
    ++g_steps;
    HostContext::Switch(g_scheduler);
}

// The OS idle coroutine is resumed from whichever guest fiber runs out of work, and must return to that one.
HostContext::Handle g_idle = nullptr;
HostContext::Handle g_idleCaller = nullptr;
int g_idleSlices = 0;

void Idle(void*)
{
    for (;;) {
        ++g_idleSlices;
        HostContext::Switch(g_idleCaller);
    }
}

void RunIdleSlice()
{
    const HostContext::Handle caller = HostContext::Current();
    g_idleCaller = caller;
    HostContext::Switch(g_idle);
    if (HostContext::Current() != caller) {
        std::abort();
    }
}

void IdleUser(void*)
{
    RunIdleSlice();
    HostContext::Switch(g_scheduler);
}
} // namespace

int main()
{
    if (!HostContext::InitializeScheduler(&g_scheduler) ||
        !HostContext::IsCurrent(g_scheduler)) {
        return 1;
    }
    g_worker = HostContext::Create(64 * 1024, Worker, nullptr);
    if (!g_worker) {
        return 1;
    }

    HostContext::Switch(g_worker);
    if (g_steps != 1 || !HostContext::IsCurrent(g_scheduler)) {
        return 1;
    }
    HostContext::Switch(g_worker);
    if (g_steps != 2 || !HostContext::IsCurrent(g_scheduler)) {
        return 1;
    }

    if (HostContext::Current() != g_scheduler) {
        return 1;
    }
    g_idle = HostContext::Create(64 * 1024, Idle, nullptr);
    const HostContext::Handle user = HostContext::Create(64 * 1024, IdleUser, nullptr);
    if (!g_idle || !user) {
        return 1;
    }
    RunIdleSlice();
    HostContext::Switch(user);
    if (g_idleSlices != 2 || HostContext::Current() != g_scheduler) {
        return 1;
    }
    HostContext::Destroy(user);
    HostContext::Destroy(g_idle);

    HostContext::Destroy(g_worker);
    HostContext::ShutdownScheduler(g_scheduler);
}
