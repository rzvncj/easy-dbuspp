// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#include <main_loop.h>
#include <object.h>
#include <session_manager.h>

namespace easydbuspp {

session_manager::session_manager(bus_type_t bus_type)
{
    GError* raw_error {nullptr};

    connection_ = g_bus_get_sync(to_g_bus_type(bus_type), nullptr, &raw_error);
    g_error_ptr error {raw_error, g_error_free};

    if (!connection_)
        throw std::runtime_error("Can't connect to the bus: " + std::string {error->message});
}

session_manager::session_manager(bus_type_t bus_type, const std::string& bus_name) : bus_name_ {bus_name}
{
    // Done here, once every member exists, because the callbacks may run on a main loop thread right away.
    owner_id_ = g_bus_own_name(
        to_g_bus_type(bus_type), bus_name.c_str(),
        static_cast<GBusNameOwnerFlags>(G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT | G_BUS_NAME_OWNER_FLAGS_REPLACE),
        on_bus_acquired, on_name_acquired, on_name_lost, new lifetime_guard_ptr {lifetime_}, free_lifetime_guard_ptr);
}

session_manager::~session_manager() noexcept
{
    decltype(signal_subscriptions_) subscriptions;

    {
        const std::lock_guard lock {signal_subscriptions_mutex_};
        subscriptions.swap(signal_subscriptions_);
    }

    if (connection_) {
        for (const auto& subscription : subscriptions)
            g_dbus_connection_signal_unsubscribe(connection_, subscription.first);
    }

    // The connection is shared and outlives us, so signals may still be in flight, and so may be the bus name
    // callbacks. Wait for them.
    lifetime_->close();

    {
        const std::lock_guard lock {registry_->mutex};

        if (connection_) {
            for (auto&& object_ptr : registry_->objects)
                object_ptr->disconnect();
        }

        // Objects that outlive us must not be reached through us anymore. One being destroyed right now is
        // waiting for this lock, and finds it gone from the registry.
        registry_->objects.clear();
    }

    if (owner_id_ != 0)
        g_bus_unown_name(owner_id_);

    if (connection_)
        g_object_unref(connection_);
}

void session_manager::attach(object* object_ptr)
{
    if (!object_ptr)
        throw std::runtime_error("Won't register a nullptr object!");

    const std::lock_guard lock {registry_->mutex};
    registry_->objects.insert(object_ptr);
}

void session_manager::set_connection(GDBusConnection* connection)
{
    if (!connection)
        return;

    // The connection passed to g_bus_own_name callbacks is not owned by us, so take our own reference
    // that we can g_object_unref() in the destructor.
    GDBusConnection* expected {nullptr};
    auto* const      ref = static_cast<GDBusConnection*>(g_object_ref(connection));

    if (!connection_.compare_exchange_strong(expected, ref))
        g_object_unref(ref);
}

void session_manager::on_bus_acquired(GDBusConnection* connection, const gchar* /* name */, gpointer user_data)
{
    const auto guard   = *static_cast<lifetime_guard_ptr*>(user_data);
    auto*      manager = guard->enter<session_manager>();

    if (!manager)
        return;

    const request_scope scope {*guard};

    manager->set_connection(connection);

    const std::lock_guard lock {manager->registry_->mutex};

    for (auto&& obj_ptr : manager->registry_->objects) {
        if (obj_ptr->registration_mode_ == object::registration_mode::MANUAL)
            continue;

        try {
            obj_ptr->connect();
        } catch (const std::exception& e) {
            g_critical("Could not connect object '%s': %s", obj_ptr->object_path().c_str(), e.what());
        } catch (...) {
            g_critical("Could not connect object '%s': unknown exception", obj_ptr->object_path().c_str());
        }
    }
}

void session_manager::on_name_acquired(GDBusConnection* connection, const gchar* /* name */, gpointer user_data)
{
    const auto guard   = *static_cast<lifetime_guard_ptr*>(user_data);
    auto*      manager = guard->enter<session_manager>();

    if (!manager)
        return;

    const request_scope scope {*guard};

    manager->set_connection(connection);
}

void session_manager::on_name_lost(GDBusConnection* connection, const gchar* /* name */, gpointer user_data)
{
    const auto guard   = *static_cast<lifetime_guard_ptr*>(user_data);
    auto*      manager = guard->enter<session_manager>();

    if (!manager)
        return;

    const request_scope scope {*guard};

    manager->set_connection(connection);

    name_lost_handler_t handler;

    {
        const std::lock_guard lock {manager->name_lost_handler_mutex_};
        handler = manager->name_lost_handler_;
    }

    // Called without the lock, so the handler is free to replace itself.
    if (handler) {
        try {
            handler(manager->bus_name_);
        } catch (const std::exception& e) {
            g_warning("Exception in name_lost_handler: %s", e.what());
        } catch (...) {
            g_warning("Unknown exception in name_lost_handler");
        }
    } else {
        g_critical("Lost D-Bus name '%s' (is another application that owns it already running?)",
                   manager->bus_name_.c_str());
        main_loop::instance().stop();
    }
}

void session_manager::name_lost_handler(const name_lost_handler_t& handler)
{
    const std::lock_guard lock {name_lost_handler_mutex_};
    name_lost_handler_ = handler;
}

guint session_manager::subscribe_to_signal(const std::string& signal_name, const signal_handler_t& handler,
                                           const std::string& sender, const std::string& interface_name,
                                           const object_path_t& object_path)
{
    if (!connection_) {
        g_critical("Can't subscribe to signal '%s': there is no D-Bus connection yet", signal_name.c_str());
        return 0;
    }

    // GDBus rejects invalid arguments without freeing the user data, so check them first.
    if (!g_dbus_is_member_name(signal_name.c_str()))
        throw std::runtime_error("Can't subscribe to signal: '" + signal_name + "' is not a valid signal name");

    if (!sender.empty() && !g_dbus_is_name(sender.c_str()))
        throw std::runtime_error("Can't subscribe to signal '" + signal_name + "': '" + sender
                                 + "' is not a valid sender name");

    if (!interface_name.empty() && !g_dbus_is_interface_name(interface_name.c_str()))
        throw std::runtime_error("Can't subscribe to signal '" + signal_name + "': '" + interface_name
                                 + "' is not a valid interface name");

    if (!object_path.empty() && !g_variant_is_object_path(object_path.generic_string().c_str()))
        throw std::runtime_error("Can't subscribe to signal '" + signal_name + "': '" + object_path.generic_string()
                                 + "' is not a valid object path");

    // GDBus keeps this (and calls free_signal_subscription()) until the subscription is gone and no
    // delivery is pending anymore. Every subscription has its own handler.
    auto* subscription      = new signal_subscription {lifetime_, nullptr, handler};
    subscription->own_guard = std::make_shared<lifetime_guard>(subscription);
    const auto own_guard    = subscription->own_guard;

    const guint id = g_dbus_connection_signal_subscribe(
        connection_, sender.empty() ? nullptr : sender.c_str(),
        interface_name.empty() ? nullptr : interface_name.c_str(), signal_name.c_str(),
        object_path.empty() ? nullptr : object_path.generic_string().c_str(), nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
        on_signal, subscription, free_signal_subscription);

    const std::lock_guard lock {signal_subscriptions_mutex_};
    signal_subscriptions_.emplace(id, own_guard);
    return static_cast<signal_subscription_id_t>(id);
}

void session_manager::signal_unsubscribe(signal_subscription_id_t subscription_id)
{
    if (subscription_id == 0)
        return;

    lifetime_guard_ptr guard;

    {
        const std::lock_guard lock {signal_subscriptions_mutex_};
        const auto            it = signal_subscriptions_.find(static_cast<guint>(subscription_id));
        if (it == signal_subscriptions_.end())
            return;

        guard = std::move(it->second);
        signal_subscriptions_.erase(it);
    }

    if (auto* connection = connection_.load())
        g_dbus_connection_signal_unsubscribe(connection, static_cast<guint>(subscription_id));

    // GDBus may still deliver signals it had already queued, and the handler may be running right now.
    if (request_scope::is_handling_request_of(*guard))
        guard->close_without_waiting();
    else
        guard->close();
}

void session_manager::free_signal_subscription(gpointer data) noexcept
{
    delete static_cast<signal_subscription*>(data);
}

void session_manager::on_signal(GDBusConnection* /* connection */, const gchar* sender_name, const gchar* object_path,
                                const gchar* interface_name, const gchar* signal_name, GVariant* parameters,
                                gpointer user_data)
{
    const auto& subscription = *static_cast<signal_subscription*>(user_data);

    if (!subscription.guard->enter<session_manager>())
        return;

    const request_scope manager_scope {*subscription.guard};

    if (!subscription.own_guard->enter<signal_subscription>())
        return;

    const request_scope scope {*subscription.own_guard};

    try {
        const dbus_context context {sender_name ? sender_name : "", interface_name ? interface_name : "",
                                    object_path ? object_path : "", signal_name ? signal_name : ""};

        subscription.handler(parameters, context);
    } catch (const std::exception& e) {
        g_warning("Exception in signal handler for '%s': %s", signal_name, e.what());
    } catch (...) {
        g_warning("Unknown exception in signal handler for '%s'", signal_name);
    }
}

} // end of namespace easydbuspp
