// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <latch>
#include <memory>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "video_core/host1x/syncpoint_manager.h"

using Tegra::Host1x::SyncpointManager;

TEST_CASE("Already reached syncpoints run actions immediately with a zero handle",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    u32 guest_calls{};
    u32 host_calls{};
    for (u32 value = 0; value < 3; ++value) {
        const auto guest = manager.RegisterGuestAction(0, value, [&] { ++guest_calls; });
        const auto host = manager.RegisterHostAction(0, value, [&] { ++host_calls; });
        REQUIRE(guest == 0);
        REQUIRE(host == 0);
        REQUIRE(guest_calls == value + 1);
        REQUIRE(host_calls == value + 1);
        manager.DeregisterGuestAction(0, guest);
        manager.DeregisterHostAction(0, host);
        manager.IncrementGuest(0);
        manager.IncrementHost(0);
        REQUIRE(guest_calls == value + 1);
        REQUIRE(host_calls == value + 1);
    }
}

TEST_CASE("Cancelling pending syncpoint actions prevents their callbacks",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    u32 calls{};
    const auto guest = manager.RegisterGuestAction(0, 1, [&] { ++calls; });
    const auto host = manager.RegisterHostAction(0, 1, [&] { ++calls; });
    REQUIRE(guest != 0);
    REQUIRE(host != 0);
    REQUIRE(guest != host);
    manager.DeregisterGuestAction(0, guest);
    manager.DeregisterHostAction(0, host);
    manager.DeregisterGuestAction(0, guest);
    manager.DeregisterHostAction(0, host);
    manager.IncrementGuest(0);
    manager.IncrementHost(0);
    REQUIRE(calls == 0);
    REQUIRE(manager.GetGuestSyncpointValue(0) == 1);
    REQUIRE(manager.GetHostSyncpointValue(0) == 1);
}

TEST_CASE("Cancelling completed syncpoint actions is harmless",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    u32 guest_calls{};
    u32 host_calls{};
    const auto guest = manager.RegisterGuestAction(0, 1, [&] { ++guest_calls; });
    const auto host = manager.RegisterHostAction(0, 1, [&] { ++host_calls; });
    manager.IncrementGuest(0);
    manager.IncrementHost(0);
    REQUIRE(guest_calls == 1);
    REQUIRE(host_calls == 1);
    for (u32 repeat = 0; repeat < 3; ++repeat) {
        manager.DeregisterGuestAction(0, guest);
        manager.DeregisterHostAction(0, host);
        manager.IncrementGuest(0);
        manager.IncrementHost(0);
    }
    REQUIRE(guest_calls == 1);
    REQUIRE(host_calls == 1);
}

TEST_CASE("Stale syncpoint handles cannot cancel replacement actions",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    u32 guest_calls{};
    u32 host_calls{};
    SyncpointManager::ActionHandle previous_guest{};
    SyncpointManager::ActionHandle previous_host{};
    for (u32 target = 1; target <= 256; ++target) {
        const auto guest = manager.RegisterGuestAction(0, target, [&] { ++guest_calls; });
        const auto host = manager.RegisterHostAction(0, target, [&] { ++host_calls; });
        REQUIRE(guest > previous_guest);
        REQUIRE(host > previous_host);
        REQUIRE(guest != host);
        manager.DeregisterGuestAction(0, previous_guest);
        manager.DeregisterHostAction(0, previous_host);
        manager.IncrementGuest(0);
        manager.IncrementHost(0);
        REQUIRE(guest_calls == target);
        REQUIRE(host_calls == target);
        previous_guest = guest;
        previous_host = host;
    }
}

TEST_CASE("Syncpoint action IDs stay distinct across counters and host guest banks",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    const auto stale = manager.RegisterGuestAction(0, 1, [] {});
    manager.IncrementGuest(0);
    u32 guest_calls{};
    u32 host_calls{};
    const auto guest = manager.RegisterGuestAction(1, 1, [&] { ++guest_calls; });
    const auto host = manager.RegisterHostAction(1, 1, [&] { ++host_calls; });
    REQUIRE(stale != guest);
    REQUIRE(stale != host);
    REQUIRE(guest != host);
    manager.DeregisterGuestAction(1, stale);
    manager.DeregisterHostAction(1, stale);
    manager.DeregisterGuestAction(1, host);
    manager.DeregisterHostAction(1, guest);
    manager.DeregisterGuestAction(0, guest);
    manager.DeregisterHostAction(0, host);
    manager.IncrementGuest(1);
    manager.IncrementHost(1);
    REQUIRE(guest_calls == 1);
    REQUIRE(host_calls == 1);
}

TEST_CASE("The guest mirror sees each increment before it is published and its actions run",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    std::vector<u32> mirrored;
    bool published_early{};
    const auto mirror = manager.RegisterGuestMirror([&](u32 id, u32 value) {
        if (id == 3) {
            published_early |= value != 0 && manager.IsReadyGuest(id, value);
            mirrored.push_back(value);
        }
    });
    u32 mirrored_at_action{};
    manager.RegisterGuestAction(3, 2, [&] { mirrored_at_action = mirrored.back(); });
    manager.IncrementGuest(3);
    manager.IncrementGuest(3);
    manager.IncrementHost(3);
    REQUIRE(mirrored == std::vector<u32>{0, 1, 2});
    REQUIRE_FALSE(published_early);
    REQUIRE(mirrored_at_action == 2);

    manager.DeregisterGuestMirror(mirror);
    manager.IncrementGuest(3);
    REQUIRE(mirrored.size() == 3);
    REQUIRE(manager.GetGuestSyncpointValue(3) == 3);
}

TEST_CASE("Guest increments wait for a stable copy of the guest values",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    std::thread increment;
    u32 value_while_stable{};
    manager.WithGuestValuesStable([&] {
        increment = std::thread([&] { manager.IncrementGuest(0); });
        std::this_thread::sleep_for(std::chrono::milliseconds{20});
        value_while_stable = manager.GetGuestSyncpointValue(0);
    });
    increment.join();
    REQUIRE(value_while_stable == 0);
    REQUIRE(manager.GetGuestSyncpointValue(0) == 1);
}

TEST_CASE("Guest mirror registration backfills values before already-ready actions",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    manager.IncrementGuest(0);
    manager.IncrementGuest(191);
    manager.IncrementGuest(191);
    std::array<u32, SyncpointManager::NUM_MAX_SYNCPOINTS> page{};
    u32 copied{};
    const auto mirror = manager.RegisterGuestMirror([&](u32 id, u32 value) {
        page[id] = value;
        ++copied;
    });
    REQUIRE(mirror != 0);
    REQUIRE(copied == page.size());
    REQUIRE(page[0] == 1);
    REQUIRE(page[191] == 2);
    bool ready_action_saw_page{};
    REQUIRE(manager.RegisterGuestAction(191, 2, [&] {
        ready_action_saw_page = page[191] == manager.GetGuestSyncpointValue(191);
    }) == 0);
    REQUIRE(ready_action_saw_page);
    manager.DeregisterGuestMirror(mirror);
}

TEST_CASE("Guest mirrors belong to their sessions across detach and reattach",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    auto first_page = std::make_shared<u32>();
    std::weak_ptr<u32> first_lifetime = first_page;
    const auto first = manager.RegisterGuestMirror([page = first_page](u32 id, u32 value) {
        if (id == 0) {
            *page = value;
        }
    });
    u32 second_page{};
    const auto second = manager.RegisterGuestMirror([&](u32 id, u32 value) {
        if (id == 0) {
            second_page = value;
        }
    });
    REQUIRE(first != second);
    bool both_ready{};
    manager.RegisterGuestAction(0, 1, [&] {
        both_ready = *first_page == 1 && second_page == 1;
    });
    manager.IncrementGuest(0);
    REQUIRE(both_ready);
    first_page.reset();
    manager.DeregisterGuestMirror(first);
    REQUIRE(first_lifetime.expired());
    manager.IncrementGuest(0);
    REQUIRE(second_page == 2);

    u32 replacement_page{};
    const auto replacement = manager.RegisterGuestMirror([&](u32 id, u32 value) {
        if (id == 0) {
            replacement_page = value;
        }
    });
    REQUIRE(replacement != first);
    REQUIRE(replacement_page == 2);
    manager.DeregisterGuestMirror(first); // stale session cannot detach its replacement
    manager.DeregisterGuestMirror(second);
    manager.DeregisterGuestMirror(0);
    manager.IncrementGuest(0);
    REQUIRE(second_page == 2);
    REQUIRE(replacement_page == 3);
    manager.DeregisterGuestMirror(replacement);
}

TEST_CASE("An increment during mirror registration follows the complete initial copy",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    std::latch initial_copy_started{1};
    std::latch increment_started{1};
    std::vector<std::pair<u32, u32>> copies;
    bool published_early{};
    std::thread increment([&] {
        initial_copy_started.wait();
        increment_started.count_down();
        manager.IncrementGuest(0);
    });
    const auto mirror = manager.RegisterGuestMirror([&](u32 id, u32 value) {
        if (id == 0 && value == 0) {
            initial_copy_started.count_down();
            increment_started.wait();
        }
        copies.emplace_back(id, value);
        published_early |= value == 1 && manager.IsReadyGuest(id, value);
    });
    increment.join();
    REQUIRE(copies.size() == SyncpointManager::NUM_MAX_SYNCPOINTS + 1);
    for (u32 id = 0; id < SyncpointManager::NUM_MAX_SYNCPOINTS; ++id) {
        REQUIRE(copies[id] == std::pair<u32, u32>{id, 0});
    }
    REQUIRE(copies.back() == std::pair<u32, u32>{0, 1});
    REQUIRE_FALSE(published_early);
    manager.DeregisterGuestMirror(mirror);
}

TEST_CASE("Detaching a guest mirror finishes its callback before releasing the session",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    auto page = std::make_shared<u32>();
    std::weak_ptr<u32> lifetime = page;
    std::latch callback_started{1};
    std::latch detach_started{1};
    std::latch finish_callback{1};
    std::atomic<bool> detached{};
    u32 calls{};
    const auto mirror = manager.RegisterGuestMirror([&, page](u32 id, u32 value) {
        if (id != 0 || value == 0) {
            return;
        }
        callback_started.count_down();
        finish_callback.wait();
        *page = value;
        ++calls;
    });
    page.reset();
    std::thread increment([&] { manager.IncrementGuest(0); });
    callback_started.wait();
    std::thread detach([&] {
        detach_started.count_down();
        manager.DeregisterGuestMirror(mirror);
        detached.store(true);
    });
    detach_started.wait();
    const bool detached_while_running = detached.load();
    finish_callback.count_down();
    increment.join();
    detach.join();
    REQUIRE_FALSE(detached_while_running);
    REQUIRE(lifetime.expired());
    manager.IncrementGuest(0);
    REQUIRE(calls == 1);
    REQUIRE(manager.GetGuestSyncpointValue(0) == 2);
}

TEST_CASE("Syncpoint actions run outside the guard, in value order",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    std::vector<u32> order;
    bool nested = false;
    // An action that registers another one takes the guard itself; under the guard this
    // deadlocked.
    manager.RegisterGuestAction(0, 2, [&] {
        order.push_back(2);
        manager.RegisterGuestAction(1, 1, [&nested] { nested = true; });
    });
    manager.RegisterGuestAction(0, 1, [&order] { order.push_back(1); });
    manager.RegisterGuestAction(0, 3, [&order] { order.push_back(3); });
    manager.IncrementGuest(0);
    manager.IncrementGuest(0);
    REQUIRE(order == std::vector<u32>{1, 2});
    manager.IncrementGuest(1);
    REQUIRE(nested);
    manager.IncrementGuest(0);
    REQUIRE(order == std::vector<u32>{1, 2, 3});
}

TEST_CASE("A syncpoint action can cancel itself and a later due action",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    bool second = false;
    SyncpointManager::ActionHandle first{};
    // Actions for the same value run newest first.
    const auto later = manager.RegisterGuestAction(0, 1, [&second] { second = true; });
    first = manager.RegisterGuestAction(0, 1, [&] {
        manager.DeregisterGuestAction(0, first); // must not wait for itself
        manager.DeregisterGuestAction(0, later);
    });
    manager.IncrementGuest(0);
    REQUIRE_FALSE(second);
}

TEST_CASE("A blocked syncpoint action holds up neither other syncpoints nor unrelated cancels",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    bool second = false;
    bool other = false;
    const auto handle = manager.RegisterGuestAction(0, 1, [&second] { second = true; });
    manager.RegisterGuestAction(0, 1, [&] {
        entered = true;
        while (!release) {
            std::this_thread::yield();
        }
    });
    std::thread incrementer{[&] { manager.IncrementGuest(0); }};
    while (!entered) {
        std::this_thread::yield();
    }
    // The composite action blocks like this in AcquireNextImage.
    manager.RegisterGuestAction(1, 1, [&other] { other = true; });
    manager.IncrementGuest(1);
    manager.IncrementHost(0);
    REQUIRE(other);
    // Due behind the blocked action but not started: the cancel drops it without waiting.
    manager.DeregisterGuestAction(0, handle);
    release = true;
    incrementer.join();
    REQUIRE_FALSE(second);
}

TEST_CASE("Cancelling a running syncpoint action returns once it is done",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    std::atomic<bool> done{false};
    const auto handle = manager.RegisterGuestAction(0, 1, [&] {
        entered = true;
        while (!release) {
            std::this_thread::yield();
        }
        done = true;
    });
    std::thread incrementer{[&] { manager.IncrementGuest(0); }};
    while (!entered) {
        std::this_thread::yield();
    }
    // The cancel runs on its own thread: it must not return while the action still runs.
    std::atomic<bool> cancelled{false};
    std::thread canceller{[&] {
        manager.DeregisterGuestAction(0, handle);
        cancelled = true;
    }};
    // A cancel that returned at once would show here; one too slow to have started yet only
    // makes this check pass without testing, never fail wrongly.
    std::this_thread::sleep_for(std::chrono::milliseconds{20});
    CHECK_FALSE(cancelled.load()); // CHECK: the threads below still get released and joined
    release = true;
    canceller.join();
    REQUIRE(cancelled.load());
    REQUIRE(done);
    incrementer.join();
}

TEST_CASE("Cancelling a running host syncpoint action returns once it is done",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    std::atomic<bool> done{false};
    const auto handle = manager.RegisterHostAction(0, 1, [&] {
        entered = true;
        while (!release) {
            std::this_thread::yield();
        }
        done = true;
    });
    std::thread incrementer{[&] { manager.IncrementHost(0); }};
    while (!entered) {
        std::this_thread::yield();
    }
    // The cancel runs on its own thread: it must not return while the action still runs.
    std::atomic<bool> cancelled{false};
    std::thread canceller{[&] {
        manager.DeregisterHostAction(0, handle);
        cancelled = true;
    }};
    // A cancel that returned at once would show here; one too slow to have started yet only
    // makes this check pass without testing, never fail wrongly.
    std::this_thread::sleep_for(std::chrono::milliseconds{20});
    CHECK_FALSE(cancelled.load()); // CHECK: the threads below still get released and joined
    release = true;
    canceller.join();
    REQUIRE(cancelled.load());
    REQUIRE(done);
    incrementer.join();
}

TEST_CASE("Cancelling a completed host action returns while a later one of its increment blocks",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};
    bool first_done = false;
    // Actions for the same value run newest first: `completed` runs, then `blocking` holds the
    // increment.
    manager.RegisterHostAction(0, 1, [&] {
        entered = true;
        while (!release) {
            std::this_thread::yield();
        }
    });
    const auto completed = manager.RegisterHostAction(0, 1, [&first_done] { first_done = true; });
    std::thread incrementer{[&] { manager.IncrementHost(0); }};
    while (!entered) {
        std::this_thread::yield();
    }
    REQUIRE(first_done);
    std::promise<void> cancelled;
    auto returned = cancelled.get_future();
    std::thread canceller{[&] {
        manager.DeregisterHostAction(0, completed);
        cancelled.set_value();
    }};
    // Waiting for the blocked action instead would never end: release it and end the run.
    if (returned.wait_for(std::chrono::seconds{5}) != std::future_status::ready) {
        std::fputs("Cancelling a completed action waited for another action\n", stderr);
        std::abort();
    }
    REQUIRE_FALSE(release.load());
    release = true;
    canceller.join();
    incrementer.join();
}

TEST_CASE("Due syncpoint actions retain their counter and host guest bank",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    bool guest_called{};
    bool host_called{};
    const auto guest = manager.RegisterGuestAction(0, 1, [&] { guest_called = true; });
    const auto host = manager.RegisterHostAction(0, 1, [&] { host_called = true; });
    manager.RegisterHostAction(0, 1, [&] {
        manager.DeregisterGuestAction(0, host);
        manager.DeregisterHostAction(1, host);
        manager.DeregisterHostAction(0, guest);
        manager.DeregisterGuestAction(1, guest);
    });
    manager.RegisterGuestAction(0, 1, [&] { manager.IncrementHost(0); });
    manager.IncrementGuest(0);
    REQUIRE(guest_called);
    REQUIRE(host_called);
}

TEST_CASE("Session mirrors can detach and backfill while an action is blocked",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    auto first_page = std::make_shared<u32>();
    std::weak_ptr<u32> first_lifetime = first_page;
    const auto first = manager.RegisterGuestMirror([page = first_page](u32 id, u32 value) {
        if (id == 0) {
            *page = value;
        }
    });
    u32 second_page{};
    bool published_early{};
    const auto second = manager.RegisterGuestMirror([&](u32 id, u32 value) {
        if (id == 0) {
            second_page = value;
            published_early |= value != 0 && manager.IsReadyGuest(id, value);
        }
    });
    std::latch entered{1};
    std::latch release{1};
    bool both_mirrored{};
    manager.RegisterGuestAction(0, 1, [&] {
        both_mirrored = *first_page == 1 && second_page == 1;
        entered.count_down();
        release.wait();
    });
    std::thread incrementer{[&] { manager.IncrementGuest(0); }};
    entered.wait();
    first_page.reset();
    manager.DeregisterGuestMirror(first);
    const bool first_released = first_lifetime.expired();
    u32 replacement_page{};
    const auto replacement = manager.RegisterGuestMirror([&](u32 id, u32 value) {
        if (id == 0) {
            replacement_page = value;
        }
    });
    const u32 backfilled = replacement_page;
    manager.DeregisterGuestMirror(first);
    // Another increment can publish all remaining session pages while the first action waits.
    manager.IncrementGuest(0);
    release.count_down();
    incrementer.join();
    REQUIRE(both_mirrored);
    REQUIRE(first_released);
    REQUIRE(backfilled == 1);
    REQUIRE(second_page == 2);
    REQUIRE(replacement_page == 2);
    REQUIRE_FALSE(published_early);
    manager.DeregisterGuestMirror(second);
    manager.DeregisterGuestMirror(replacement);
}

TEST_CASE("Cancelling a due action releases its captures before returning",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    auto payload = std::make_shared<u32>();
    std::weak_ptr<u32> lifetime = payload;
    const auto pending = manager.RegisterGuestAction(0, 1, [payload] {});
    payload.reset();
    bool released{};
    manager.RegisterGuestAction(0, 1, [&] {
        manager.DeregisterGuestAction(0, pending);
        released = lifetime.expired();
        // Re-registering on the now-ready counter is immediate, and can take the guard again.
        manager.RegisterGuestAction(0, 1, [&] { manager.RegisterHostAction(0, 1, [] {}); });
    });
    manager.IncrementGuest(0);
    REQUIRE(released);
    manager.IncrementHost(0);
}

TEST_CASE("Throwing syncpoint callbacks leave unstarted actions cancellable",
          "[video_core][syncpoint_actions]") {
    SyncpointManager manager;
    bool cancelled_called{};
    bool retained_called{};
    const auto retained = manager.RegisterGuestAction(0, 1, [&] { retained_called = true; });
    const auto cancelled = manager.RegisterGuestAction(0, 1, [&] { cancelled_called = true; });
    const auto failed = manager.RegisterGuestAction(0, 1, [] { throw 42; });
    REQUIRE_THROWS_AS(manager.IncrementGuest(0), int);
    manager.DeregisterGuestAction(0, failed);
    manager.DeregisterGuestAction(0, cancelled);
    manager.IncrementGuest(0);
    manager.DeregisterGuestAction(0, retained);
    REQUIRE_FALSE(cancelled_called);
    REQUIRE(retained_called);
}
