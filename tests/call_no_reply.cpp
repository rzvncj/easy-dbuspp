// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#include "wait_for_service.h"
#include <atomic>
#include <chrono>
#include <easydbuspp.h>
#include <iostream>
#include <thread>

int main()
{
    using namespace std::chrono_literals;

    try {
        const std::string               BUS_NAME {"net.test.EasyDBuspp.Test"};
        const std::string               INTERFACE_NAME {"net.test.EasyDBuspp.TestInterface"};
        const easydbuspp::object_path_t OBJECT_PATH {"/net/test/EasyDBuspp/TestObject"};

        std::atomic<bool> slow_ran {false};
        std::atomic<int>  received_value {0};

        easydbuspp::session_manager obj_session_manager {easydbuspp::bus_type_t::SESSION, BUS_NAME};
        easydbuspp::object          object {obj_session_manager, INTERFACE_NAME, OBJECT_PATH};

        object.add_method("Slow", [&slow_ran] {
            std::this_thread::sleep_for(2s);
            slow_ran = true;
        });

        object.add_method("Record", [&received_value](int32_t value, const std::string& text) {
            if (text == "hello")
                received_value = value;

            return std::string {"ignored"};
        });

        easydbuspp::main_loop::instance().run_async();
        wait_for_service(BUS_NAME);

        easydbuspp::session_manager proxy_session_manager {easydbuspp::bus_type_t::SESSION};
        easydbuspp::proxy           proxy {proxy_session_manager, BUS_NAME, INTERFACE_NAME, OBJECT_PATH};

        const auto wait_for = [](const auto& condition) {
            const auto deadline = std::chrono::steady_clock::now() + 5s;

            while (!condition() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(10ms);

            return condition();
        };

        // The call returns at once, even though the method takes 2 seconds ...
        const auto start = std::chrono::steady_clock::now();

        proxy.call_no_reply("Slow");

        if (std::chrono::steady_clock::now() - start > 500ms)
            throw std::runtime_error("call_no_reply() should not wait for the method!");

        if (slow_ran)
            throw std::runtime_error("The method can't have finished yet!");

        // ... and the method still runs.
        if (!wait_for([&slow_ran] {
                return slow_ran.load();
            }))
            throw std::runtime_error("The method never ran!");

        // Parameters get through, and a returned value is simply dropped.
        proxy.call_no_reply("Record", int32_t {42}, std::string {"hello"});

        if (!wait_for([&received_value] {
                return received_value.load() == 42;
            }))
            throw std::runtime_error("The method never got its parameters!");

        // Methods that fail on the receiving side are not reported to the caller.
        proxy.call_no_reply("Record", std::string {"wrong"}, std::string {"parameters"});
        proxy.call_no_reply("NoSuchMethod");

        bool rejected {false};

        try {
            proxy.call_no_reply("not a valid method name");
        } catch (const std::runtime_error&) {
            rejected = true;
        }

        if (!rejected)
            throw std::runtime_error("An invalid method name should have been rejected!");

        // The connection still works.
        if (proxy.call<std::string>("Record", int32_t {1}, std::string {"x"}) != "ignored")
            throw std::runtime_error("A regular call after the no-reply ones failed!");

        easydbuspp::main_loop::instance().stop();
        easydbuspp::main_loop::instance().wait();

        std::cout << "Test passed.\n";
    } catch (const std::exception& e) {
        std::cerr << "Test failed: " << e.what() << '\n';
        return 1;
    }

    return 0;
}
