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

using namespace std::chrono_literals;

// Runs 'call' and checks that it fails with a plain std::runtime_error after about 'expected' (not a dbus_error: a
// timeout is local, there is no remote error name).
template <typename F>
void expect_timeout(const std::string& what, std::chrono::milliseconds expected, F&& call)
{
    const auto start = std::chrono::steady_clock::now();

    try {
        call();
    } catch (const easydbuspp::dbus_error&) {
        throw std::runtime_error(what + ": a timeout should not be a dbus_error!");
    } catch (const std::runtime_error&) {
        const auto elapsed = std::chrono::steady_clock::now() - start;

        if (elapsed < expected - 50ms || elapsed > expected + 700ms)
            throw std::runtime_error(
                what + ": timed out after "
                + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count())
                + " ms, expected about " + std::to_string(expected.count()) + " ms!");
        return;
    }

    throw std::runtime_error(what + ": the call should have timed out!");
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

        object.add_method("Slow", [] {
            std::this_thread::sleep_for(800ms);
            return std::string {"done"};
        });

        std::atomic<bool> slow_property {false};

        object.add_property<int32_t>("SlowProperty",
                                     [&slow_property] {
                                         if (slow_property)
                                             std::this_thread::sleep_for(800ms);

                                         return int32_t {7};
                                     },
                                     {});

        easydbuspp::main_loop::instance().run_async();
        wait_for_service(BUS_NAME);

        easydbuspp::session_manager proxy_session_manager {easydbuspp::bus_type_t::SESSION};
        easydbuspp::proxy           proxy {proxy_session_manager, BUS_NAME, INTERFACE_NAME, OBJECT_PATH, 300ms};

        expect_timeout("method call", 300ms, [&] {
            (void)proxy.call<std::string>("Slow");
        });

        // A longer per-call timeout wins over the proxy's.
        if (proxy.call_with_timeout<std::string>(5s, "Slow") != "done")
            throw std::runtime_error("The call with the longer timeout should have succeeded!");

        // ... and so does a shorter one, over the default of a proxy without a timeout.
        easydbuspp::proxy default_proxy {proxy_session_manager, BUS_NAME, INTERFACE_NAME, OBJECT_PATH};

        expect_timeout("per-call timeout", 200ms, [&] {
            (void)default_proxy.call_with_timeout<std::string>(200ms, "Slow");
        });

        if (default_proxy.call<std::string>("Slow") != "done")
            throw std::runtime_error("The call with the default timeout should have succeeded!");

        if (proxy.call_with_timeout<std::string>(easydbuspp::proxy::no_timeout, "Slow") != "done")
            throw std::runtime_error("The call without a timeout should have succeeded!");

        // From here on, reading the property takes a while.
        slow_property = true;

        // Property access goes through the proxy's timeout as well.
        expect_timeout("property get", 300ms, [&] {
            (void)proxy.property<int32_t>("SlowProperty");
        });

        // Not loading the properties keeps the creation of the proxy independent of the remote object ...
        const auto start = std::chrono::steady_clock::now();

        easydbuspp::proxy lean_proxy {
            proxy_session_manager, BUS_NAME, INTERFACE_NAME,
            OBJECT_PATH,           300ms,    easydbuspp::proxy::property_loading::DO_NOT_LOAD};

        if (std::chrono::steady_clock::now() - start > 250ms)
            throw std::runtime_error("Creating a proxy without loading properties should not wait for them!");

        // ... the timeout still applies to its calls ...
        expect_timeout("call through a proxy without properties", 300ms, [&] {
            (void)lean_proxy.call<std::string>("Slow");
        });

        // ... and the cache it doesn't have can't be used.
        bool cache_rejected {false};

        try {
            (void)lean_proxy.cached_property<int32_t>("SlowProperty");
        } catch (const std::runtime_error&) {
            cache_rejected = true;
        }

        if (!cache_rejected)
            throw std::runtime_error("cached_property() should fail on a proxy without loaded properties!");

        for (const auto bad : {-2ms, 0ms, std::chrono::milliseconds {int64_t {1} << 40}}) {
            bool rejected {false};

            try {
                easydbuspp::proxy invalid {proxy_session_manager, BUS_NAME, INTERFACE_NAME, OBJECT_PATH, bad};
            } catch (const std::invalid_argument&) {
                rejected = true;
            }

            if (!rejected)
                throw std::runtime_error("An out of range timeout should have been rejected!");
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
