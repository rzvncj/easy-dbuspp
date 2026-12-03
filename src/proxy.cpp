// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#include <proxy.h>
#include <session_manager.h>
#include <stdexcept>

namespace easydbuspp {

proxy::proxy(session_manager& session_mgr, const std::string& bus_name, const std::string& interface_name,
             const object_path_t& object_path, std::chrono::milliseconds timeout, property_loading properties)
    : session_manager_ {session_mgr}, bus_name_ {bus_name}, interface_name_ {interface_name},
      object_path_ {object_path}, timeout_msec_ {to_gdbus_timeout(timeout)}, properties_ {properties}
{
    if (!session_manager_.connection_)
        throw std::runtime_error("Could not create proxy: no live D-Bus connection!");

    GError* raw_error {nullptr};

    proxy_ = g_dbus_proxy_new_sync(session_manager_.connection_,
                                   properties == property_loading::LOAD ? G_DBUS_PROXY_FLAGS_NONE
                                                                        : G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES,
                                   nullptr /* GDBusInterfaceInfo */, bus_name.c_str(),
                                   object_path.generic_string().c_str(), interface_name.c_str(), nullptr, &raw_error);
    g_error_ptr error {raw_error, g_error_free};

    if (!proxy_)
        throw std::runtime_error("Could not create proxy: " + std::string {error->message});
}

proxy::~proxy() noexcept
{
    if (proxy_)
        g_object_unref(proxy_);
}

gint proxy::to_gdbus_timeout(std::chrono::milliseconds timeout)
{
    // 0 is valid for GDBus, but it makes every call fail before a reply can arrive.
    if (timeout != default_timeout && (timeout < std::chrono::milliseconds {1} || timeout > no_timeout))
        throw std::invalid_argument("Proxy timeout out of range: " + std::to_string(timeout.count()) + " ms");

    return static_cast<gint>(timeout.count());
}

std::string proxy::unique_bus_name() const
{
    // NULL when the connection is closed.
    const gchar* name = g_dbus_connection_get_unique_name(g_dbus_proxy_get_connection(proxy_));

    if (!name)
        throw std::runtime_error("The proxy's D-Bus connection has no unique bus name (is it closed?)");

    return name;
}

} // end of namespace easydbuspp
