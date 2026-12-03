// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#include "wait_for_service.h"
#include <easydbuspp.h>
#include <iostream>

namespace {

void expect_error(const std::function<void()>& call, const char* expected_name, const char* expected_message)
{
    try {
        call();
    } catch (const easydbuspp::dbus_error& error) {
        if (error.name() != expected_name)
            throw std::runtime_error("The D-Bus error had the wrong name: " + error.name());
        if (error.what() != std::string {expected_message})
            throw std::runtime_error("The D-Bus error had the wrong message: " + std::string {error.what()});
        return;
    } catch (const std::exception& error) {
        throw std::runtime_error("The D-Bus error did not preserve its name: " + std::string {error.what()});
    }

    throw std::runtime_error("The D-Bus call should have failed!");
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

        object.add_method("Fail", []() -> void {
            throw easydbuspp::dbus_error {"net.test.Error.Method", "method failed"};
        });

        object.add_property<int>(
            "Failing",
            [] {
                return 1;
            },
            [](const int&) -> bool {
                throw easydbuspp::dbus_error {"net.test.Error.Property", "property failed"};
            });
        object.add_property<int>("FailingGet",
                                 []() -> int {
                                     throw easydbuspp::dbus_error {"net.test.Error.PropertyGet",
                                                                   "property getter failed"};
                                 },
                                 {});
        object.add_property<int>("FailingGetKnown",
                                 []() -> int {
                                     throw easydbuspp::dbus_error {"org.freedesktop.DBus.Error.AccessDenied",
                                                                   "property access denied"};
                                 },
                                 {});

        easydbuspp::main_loop::instance().run_async();
        wait_for_service(BUS_NAME);

        easydbuspp::session_manager proxy_session_manager {easydbuspp::bus_type_t::SESSION};
        easydbuspp::proxy           proxy {proxy_session_manager, BUS_NAME, INTERFACE_NAME, OBJECT_PATH};

        expect_error(
            [&] {
                proxy.call<void>("Fail");
            },
            "net.test.Error.Method", "method failed");
        expect_error(
            [&] {
                proxy.property("Failing", 2);
            },
            "net.test.Error.Property", "property failed");
        expect_error(
            [&] {
                (void)proxy.property<int>("FailingGet");
            },
            "net.test.Error.PropertyGet", "property getter failed");
        expect_error(
            [&] {
                (void)proxy.property<int>("FailingGetKnown");
            },
            "org.freedesktop.DBus.Error.AccessDenied", "property access denied");

        easydbuspp::main_loop::instance().stop();
        easydbuspp::main_loop::instance().wait();
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return 1;
    }

    return 0;
}
