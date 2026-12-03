// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#include "wait_for_service.h"
#include <atomic>
#include <chrono>
#include <easydbuspp.h>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

int main()
{
    try {
        const std::string               BUS_NAME {"net.test.EasyDBuspp.Test"};
        const std::string               INTERFACE_NAME {"net.test.EasyDBuspp.TestInterface"};
        const easydbuspp::object_path_t OBJECT_PATH {"/net/test/EasyDBuspp/TestObject"};

        easydbuspp::session_manager obj_session_manager {easydbuspp::bus_type_t::SESSION, BUS_NAME};
        easydbuspp::object          object {obj_session_manager, INTERFACE_NAME, OBJECT_PATH};

        auto broadcast_signal = object.add_broadcast_signal<std::string, int32_t>("TestSignal");

        object.add_method("EmitTestSignal", [&broadcast_signal] {
            broadcast_signal("hello", 42);
        });

        easydbuspp::main_loop::instance().run_async();
        wait_for_service(BUS_NAME);

        easydbuspp::session_manager proxy_session_manager {easydbuspp::bus_type_t::SESSION};
        easydbuspp::proxy           proxy {proxy_session_manager, BUS_NAME, INTERFACE_NAME, OBJECT_PATH};

        const easydbuspp::org_freedesktop_dbus_proxy dbus_proxy {proxy_session_manager};
        const std::string                            unique_name {dbus_proxy.unique_bus_name(BUS_NAME)};

        std::atomic<int>         calls {0};
        std::mutex               mutex;
        std::vector<std::string> problems;
        const auto               check = [&](const easydbuspp::dbus_context& dc, const std::string& s, int32_t i) {
            const std::lock_guard lock {mutex};

            if (s != "hello" || i != 42)
                problems.push_back("unexpected arguments");

            if (dc.bus_name != unique_name)
                problems.push_back("sender is '" + dc.bus_name + "', expected '" + unique_name + "'");

            if (dc.object_path != OBJECT_PATH)
                problems.push_back("unexpected object path '" + dc.object_path.generic_string() + "'");

            if (dc.interface_name != INTERFACE_NAME)
                problems.push_back("unexpected interface '" + dc.interface_name + "'");

            if (dc.name != "TestSignal")
                problems.push_back("unexpected signal name '" + dc.name + "'");
        };

        // The same signal through handlers with no context, and with the context in different positions. The
        // subscription filters on the well-known name, but the handlers must see the unique one.
        proxy_session_manager.signal_subscribe(
            "TestSignal",
            [&](const std::string& s, int32_t i) {
                if (s != "hello" || i != 42) {
                    const std::lock_guard lock {mutex};
                    problems.push_back("unexpected arguments without context");
                }

                ++calls;
            },
            BUS_NAME);

        proxy_session_manager.signal_subscribe(
            "TestSignal",
            [&](const easydbuspp::dbus_context& dc, const std::string& s, int32_t i) {
                check(dc, s, i);
                ++calls;
            },
            BUS_NAME);

        proxy_session_manager.signal_subscribe(
            "TestSignal",
            [&](const std::string& s, const easydbuspp::dbus_context& dc, int32_t i) {
                check(dc, s, i);
                ++calls;
            },
            BUS_NAME);

        proxy_session_manager.signal_subscribe(
            "TestSignal", [&](const std::string& s, int32_t i, const easydbuspp::dbus_context& dc) {
                check(dc, s, i);
                ++calls;
            });

        proxy.call<void>("EmitTestSignal");

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

        while (calls < 4 && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));

        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        {
            const std::lock_guard lock {mutex};

            if (calls != 4)
                throw std::runtime_error("Expected 4 handler calls, got " + std::to_string(calls) + "!");

            if (!problems.empty())
                throw std::runtime_error("Signal context problem: " + problems.front());
        }

        easydbuspp::main_loop::instance().stop();
        easydbuspp::main_loop::instance().wait();

        std::cout << "Test passed.\n";
    } catch (const std::exception& e) {
        std::cerr << "Test failed: " << e.what() << '\n';
        return 1;
    }

    return 0;
}
