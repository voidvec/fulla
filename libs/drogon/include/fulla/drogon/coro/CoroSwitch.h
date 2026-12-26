#pragma once

// Runtime coroutine migration switch (CR-2.3 / D2).
//
// Semantics:
//   - Configured via `custom_config.coroutines.migrated_routes_enabled` (default true)
//     and env override `FULLA_COROUTINES_MIGRATED_ROUTES_ENABLED` (1/0).
//   - Read once at bootstrap before controllers register routes; libs/drogon
//     exposes only this atomic setter/getter.
//   - When false: migrated inventory routes execute their frozen callback twin;
//     newly authored coroutine-only handlers are outside the inventory and
//     continue running as coroutines.

#include <atomic>

namespace fulla::drogon::coro
{

class CoroSwitch
{
  public:
    static void setMigratedRoutesEnabled(bool enabled) noexcept
    {
        enabled_.store(enabled, std::memory_order_release);
    }

    static bool isMigratedRoutesEnabled() noexcept
    {
        return enabled_.load(std::memory_order_acquire);
    }

  private:
    inline static std::atomic<bool> enabled_{true};
};

}  // namespace fulla::drogon::coro
