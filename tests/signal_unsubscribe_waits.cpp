// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#include "wait_for_service.h"
#include <atomic>
#include <chrono>
#include <easydbuspp.h>
#include <iostream>
#include <thread>

namespace {

template <typename Predicate>
bool wait_until(Predicate predicate)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

    while (!predicate() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

    return predicate();
}

} // namespace

int main()
{
    try {
        const std::string               BUS_NAME {"net.test.EasyDBuspp.Test"};
        const std::string               INTERFACE_NAME {"net.test.EasyDBuspp.TestInterface"};
        const easydbuspp::object_path_t OBJECT_PATH {"/net/test/EasyDBuspp/TestObject"};

        easydbuspp::session_manager obj_session_manager {easydbuspp::bus_type_t::SESSION, BUS_NAME};
        easydbuspp::object          object {obj_session_manager, INTERFACE_NAME, OBJECT_PATH};

        auto broadcast_signal = object.add_broadcast_signal<int32_t>("TestSignal");

        object.add_method("EmitTestSignal", [&broadcast_signal] {
            broadcast_signal(1);
        });

        easydbuspp::main_loop::instance().run_async();
        wait_for_service(BUS_NAME);

        easydbuspp::session_manager proxy_session_manager {easydbuspp::bus_type_t::SESSION};
        easydbuspp::proxy           proxy {proxy_session_manager, BUS_NAME, INTERFACE_NAME, OBJECT_PATH};

        // A handler that is running when signal_unsubscribe() is called must be finished by the time it returns.
        std::atomic<bool> started {false};
        std::atomic<bool> finished {false};
        std::atomic<int>  slow_calls {0};

        const auto slow_subscription = proxy_session_manager.signal_subscribe("TestSignal", [&](int32_t) {
            ++slow_calls;
            started = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            finished = true;
        });

        proxy.call<void>("EmitTestSignal");

        if (!wait_until([&started] {
                return started.load();
            }))
            throw std::runtime_error("The handler was never called!");

        proxy_session_manager.signal_unsubscribe(slow_subscription);

        if (!finished)
            throw std::runtime_error("signal_unsubscribe() returned while the handler was still running!");

        // ... and it must never run again.
        proxy.call<void>("EmitTestSignal");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));

        if (slow_calls != 1)
            throw std::runtime_error("The handler ran again after signal_unsubscribe() returned!");

        // A one-shot subscription unsubscribes from within its own handler, which must not deadlock.
        std::atomic<std::uint32_t> one_shot_id {0};
        std::atomic<int>           one_shot_calls {0};

        one_shot_id = proxy_session_manager.signal_subscribe("TestSignal", [&](int32_t) {
            ++one_shot_calls;
            proxy_session_manager.signal_unsubscribe(one_shot_id);
        });

        proxy.call<void>("EmitTestSignal");

        if (!wait_until([&one_shot_calls] {
                return one_shot_calls.load() == 1;
            }))
            throw std::runtime_error("The one-shot handler was never called!");

        proxy.call<void>("EmitTestSignal");
        std::this_thread::sleep_for(std::chrono::milliseconds(200));

        if (one_shot_calls != 1)
            throw std::runtime_error("The one-shot handler ran again after unsubscribing itself!");

        easydbuspp::main_loop::instance().stop();
        easydbuspp::main_loop::instance().wait();

    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }
}
