// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#include "wait_for_service.h"
#include <easydbuspp.h>
#include <iostream>

int main()
{
    try {
        const std::string               BUS_NAME {"net.test.EasyDBuspp.Test"};
        const std::string               INTERFACE_NAME {"net.test.EasyDBuspp.TestInterface"};
        const easydbuspp::object_path_t OBJECT_PATH {"/net/test/EasyDBuspp/TestObject"};

        easydbuspp::session_manager obj_session_manager {easydbuspp::bus_type_t::SESSION, BUS_NAME};
        easydbuspp::object          object {obj_session_manager, INTERFACE_NAME, OBJECT_PATH,
                                            easydbuspp::object::registration_mode::MANUAL};

        // Published before there is a connection: it must get registered once there is one.
        const easydbuspp::object_path_t EARLY_OBJECT_PATH {"/net/test/EasyDBuspp/EarlyObject"};
        easydbuspp::object              early_object {obj_session_manager, INTERFACE_NAME, EARLY_OBJECT_PATH,
                                                      easydbuspp::object::registration_mode::MANUAL};

        early_object.add_method("EarlyPing", [] {
            return std::string {"early pong"};
        });

        early_object.publish();

        easydbuspp::main_loop::instance().run_async();
        wait_for_service(BUS_NAME);

        // The connection is up, but the object must not have been registered, so it can still be set up.
        object.add_method("Ping", [] {
            return std::string {"pong"};
        });

        easydbuspp::session_manager proxy_session_manager {easydbuspp::bus_type_t::SESSION};
        easydbuspp::proxy           proxy {proxy_session_manager, BUS_NAME, INTERFACE_NAME, OBJECT_PATH};

        easydbuspp::proxy early_proxy {proxy_session_manager, BUS_NAME, INTERFACE_NAME, EARLY_OBJECT_PATH};

        if (early_proxy.call<std::string>("EarlyPing") != "early pong")
            throw std::runtime_error("An object published before the connection should have been registered!");

        bool exception_caught {false};

        try {
            static_cast<void>(proxy.call<std::string>("Ping"));
        } catch (const std::exception&) {
            exception_caught = true;
        }

        if (!exception_caught)
            throw std::runtime_error("A manually registered object answered before publish()!");

        object.publish();

        if (proxy.call<std::string>("Ping") != "pong")
            throw std::runtime_error("The object should answer after publish()!");

        easydbuspp::main_loop::instance().stop();
        easydbuspp::main_loop::instance().wait();

        std::cout << "Test passed.\n";
    } catch (const std::exception& e) {
        std::cerr << "Test failed: " << e.what() << '\n';
        return 1;
    }

    return 0;
}
