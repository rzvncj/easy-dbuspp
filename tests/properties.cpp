// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#include "wait_for_service.h"
#include <algorithm>
#include <atomic>
#include <easydbuspp.h>
#include <iostream>
#include <shared_mutex>

int main()
{
    try {
        const std::string               BUS_NAME {"net.test.EasyDBuspp.Test"};
        const std::string               INTERFACE_NAME {"net.test.EasyDBuspp.TestInterface"};
        const easydbuspp::object_path_t OBJECT_PATH {"/net/test/EasyDBuspp/TestObject"};

        // Set up an object.
        easydbuspp::session_manager obj_session_manager {easydbuspp::bus_type_t::SESSION, BUS_NAME};
        easydbuspp::object          object {obj_session_manager, INTERFACE_NAME, OBJECT_PATH};

        object.add_property("ReadOnlyLiteral", 42);

        std::atomic<double> double_property {3.14};
        object.add_property("ReadWriteDouble", double_property);

        std::shared_mutex        musicians_mutex;
        std::vector<std::string> musicians;
        object.add_property("Musicians", musicians, musicians_mutex);

        std::string write_only_string_property;

        object.add_property<std::string>("WriteOnlyString", {},
                                         [&write_only_string_property](const std::string& input) {
                                             write_only_string_property = input;
                                             return true;
                                         });

        std::vector<std::string> free_jazz_musicians {"Albert Ayler", "Peter Brötzmann"};

        // Read/write property, because we're passing both a setter and a getter.
        object.add_property<std::vector<std::string>>(
            "FreeJazzMusicians",
            [&free_jazz_musicians] {
                return free_jazz_musicians;
            },
            [&free_jazz_musicians](const std::vector<std::string>& new_value) {
                free_jazz_musicians = new_value;
                return true;
            });

        easydbuspp::main_loop::instance().run_async();

        wait_for_service(BUS_NAME);

        // Set up a proxy to access the object.
        easydbuspp::session_manager proxy_session_manager {easydbuspp::bus_type_t::SESSION};
        easydbuspp::proxy           proxy {proxy_session_manager, BUS_NAME, INTERFACE_NAME, OBJECT_PATH};

        if (proxy.cached_property<int>("ReadOnlyLiteral") != 42)
            throw std::runtime_error("'ReadOnlyLiteral' is not the expected value!");

        bool exception_caught {false};

        try {
            proxy.property("ReadOnlyLiteral", 43);
        } catch (const std::exception&) {
            exception_caught = true;
        }

        if (!exception_caught)
            throw std::runtime_error("Write to 'ReadOnlyLiteral' succeeded, and it shouldn't have!");

        if (proxy.cached_property<double>("ReadWriteDouble") != double_property.load())
            throw std::runtime_error("'ReadWriteDouble' is not the expected value!");

        const double new_double_value {1.5};
        proxy.property("ReadWriteDouble", new_double_value);

        if (proxy.cached_property<double>("ReadWriteDouble") != new_double_value)
            throw std::runtime_error("'ReadWriteDouble' (cached read) is not the expected value!");

        if (proxy.property<double>("ReadWriteDouble") != new_double_value)
            throw std::runtime_error("'ReadWriteDouble' (method read) is not the expected value!");

        proxy.property("WriteOnlyString", "test value");

        if (write_only_string_property != "test value")
            throw std::runtime_error("'WriteOnlyString' is not the expected value!");

        proxy.property("Musicians", std::vector<std::string> {"Alice", "Bob"});

        if (proxy.property<std::vector<std::string>>("Musicians") != std::vector<std::string> {"Alice", "Bob"})
            throw std::runtime_error("'Musicians' is not the expected value!");

        exception_caught = false;

        try {
            auto ret_try_to_read = proxy.property<std::string>("WriteOnlyString");
        } catch (const std::exception&) {
            exception_caught = true;
        }

        if (!exception_caught)
            throw std::runtime_error("Read from 'WriteOnlyString' succeeded, and it shouldn't have!");

        auto rw_prop_ret = proxy.cached_property<std::vector<std::string>>("FreeJazzMusicians");

        rw_prop_ret.emplace_back("John Coltrane");
        proxy.property("FreeJazzMusicians", rw_prop_ret);

        // Cached.
        auto rw_prop_ret2 = proxy.cached_property<std::vector<std::string>>("FreeJazzMusicians");

        auto it1 = std::find(rw_prop_ret2.begin(), rw_prop_ret2.end(), "John Coltrane");
        auto it2 = std::find(rw_prop_ret2.begin(), rw_prop_ret2.end(), "Albert Ayler");

        if (it1 == rw_prop_ret2.end() || it2 == rw_prop_ret2.end())
            throw std::runtime_error("'FreeJazzMusicians' (cached read) is not the expected value!");

        // Remote method call.
        auto rw_prop_ret3 = proxy.property<std::vector<std::string>>("FreeJazzMusicians");

        it1 = std::find(rw_prop_ret3.begin(), rw_prop_ret3.end(), "John Coltrane");
        it2 = std::find(rw_prop_ret3.begin(), rw_prop_ret3.end(), "Albert Ayler");

        if (it1 == rw_prop_ret3.end() || it2 == rw_prop_ret3.end())
            throw std::runtime_error("'FreeJazzMusicians' (method read) is not the expected value!");

        easydbuspp::main_loop::instance().stop();
        easydbuspp::main_loop::instance().wait();

    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }
}
