// SPDX-FileCopyrightText: © 2026 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#ifndef EASYDBUSPP_TESTS_TEST_DBUS_SESSION_H_INCLUDED
#define EASYDBUSPP_TESTS_TEST_DBUS_SESSION_H_INCLUDED

#include <gio/gio.h>

namespace {

class test_dbus_session
{
public:
    test_dbus_session() : bus_ {g_test_dbus_new(G_TEST_DBUS_NONE)}
    {
        g_test_dbus_up(bus_);
    }

    ~test_dbus_session()
    {
        g_test_dbus_down(bus_);
        g_object_unref(bus_);
    }

    test_dbus_session(const test_dbus_session&) = delete;
    test_dbus_session& operator=(const test_dbus_session&) = delete;

private:
    GTestDBus* bus_;
};

inline test_dbus_session test_dbus_session_instance;

} // namespace

#endif // EASYDBUSPP_TESTS_TEST_DBUS_SESSION_H_INCLUDED
