// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#ifndef EASYDBUSPP_SESSION_MANAGER_H_INCLUDED
#define EASYDBUSPP_SESSION_MANAGER_H_INCLUDED

#include "lifetime_guard.h"
#include "types.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <gio/gio.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace easydbuspp {

class object;
class proxy;

//! The objects attached to a session_manager. Shared with them, so they can synchronize with its destruction.
struct object_registry {
    std::mutex                  mutex; // Guards objects, and is held while they connect/disconnect.
    std::unordered_set<object*> objects;
};

/*!
 * session_manager manages the D-Bus connection and runs (if asked to) the main loop, which makes sure
 * events such as method calls, property queries and signal deliveries are processed.
 */
class session_manager {

    using signal_handler_t = std::function<void(GVariant*, const dbus_context&)>;

public:
    //! Identifies one signal subscription.
    using signal_subscription_id_t = std::uint32_t;

    /*!
     * Constructor. This synchronously connects to the D-Bus, but does not request a bus name.
     * It's the constructor to use when you only need to create proxies.
     *
     * @param bus_type Which bus to connect to (the session or system bus).
     */
    explicit session_manager(bus_type_t bus_type);

    /*!
     * Constructor. This connects to the D-Bus to request a bus name.
     * It's the constructor to use when you want to use objects (to provide a service).
     * You may use proxies with it as well.
     *
     * @param bus_type Which bus to connect to (the session or system bus).
     * @param bus_name The requested bus name.
     */
    session_manager(bus_type_t bus_type, const std::string& bus_name);

    //! Destructor. Detaches attached objects, drops signal subscriptions, releases the bus name. Waits for running
    //! callbacks, so don't destroy a session_manager from one of its own handlers.
    ~session_manager() noexcept;

    session_manager(const session_manager&)            = delete;
    session_manager& operator=(const session_manager&) = delete;

    //! Type for the name-lost handler callback.
    using name_lost_handler_t = std::function<void(const std::string& bus_name)>;

    /*!
     * Set a handler to be called when the bus name is lost. If no handler is set,
     * a `g_critical()` message will be logged and the main loop will be stopped.
     *
     * @param handler A callable that receives the lost bus name as a parameter.
     */
    void name_lost_handler(const name_lost_handler_t& handler);

    /*!
     * Register a callback to be called when a signal is received.
     *
     * @param name           The signal name.
     * @param callable       Any callable object (as long as it can be converted to an `std::function`).
     *                       So a lambda, a function pointer, a custom functor, etc. The parameter
     *                       types and number must match the types and number of arguments of the signal.
     *                       Move-only and `mutable` callables are fine. It may also take a
     *                       `const dbus_context&` parameter, anywhere in the list, that doesn't count as a
     *                       signal argument. It gets filled in with the signal's origin: `bus_name` is the
     *                       sender's unique bus name (even if the subscription filters on a well-known one),
     *                       `object_path` and `interface_name` are the emitter's, and `name` is the signal name.
     * @param sender         (Optional) If this is not empty, the unique bus name of the sender of the
     *                       signal. It would only not be empty for unicast signals. Broadcast signals
     *                       do not require this.
     * @param interface_name (Optional) The interface name that defines the signal we're expecting.
     *                       Again, this will be missing for broadcast signals.
     * @param object_path    (Optional) The path of the object that is emitting the signal. Leave empty
     *                       when expecting broadcast signals.
     * @return               An ID that can be passed to signal_unsubscribe(). Returns 0 if there is no connection yet.
     *
     * @throw std::runtime_error if the signal name, sender, interface name or object path isn't valid.
     */
    template <typename C>
    signal_subscription_id_t signal_subscribe(const std::string& signal_name, C&& callable,
                                              const std::string& sender = {}, const std::string& interface_name = {},
                                              const object_path_t& object_path = {});

    /**
     * Remove one signal subscription. Safe to call with 0 or an already removed ID.
     *
     * Once this returns, the subscription's handler is not running and will never run again: a handler that is
     * running on another thread is waited for, and deliveries GDBus already queued are discarded. That makes it
     * safe to free what the handler uses right after unsubscribing. The exception is a call from within the
     * subscription's own handler (e.g. for a one-shot subscription): it can't wait for itself, so it only prevents
     * later deliveries.
     *
     * Don't call this while holding a lock the handler needs, or the two would wait for each other.
     *
     * @param subscription_id An ID returned by signal_subscribe().
     */
    void signal_unsubscribe(signal_subscription_id_t subscription_id);

private:
    void attach(object* object_ptr);

    //! Take a reference on the connection GDBus hands to our callbacks, unless we already have one.
    void set_connection(GDBusConnection* connection);

    //! What GDBus passes to on_signal() for one subscription.
    struct signal_subscription {
        lifetime_guard_ptr guard;     // The session_manager's.
        lifetime_guard_ptr own_guard; // Lets signal_unsubscribe() wait for this subscription's handler.
        signal_handler_t   handler;
    };

    guint subscribe_to_signal(const std::string& signal_name, const signal_handler_t& handler,
                              const std::string& sender, const std::string& interface_name,
                              const object_path_t& object_path);

    static void free_signal_subscription(gpointer data) noexcept;

    template <typename C, typename... A>
    signal_handler_t generate_signal_handler(C&& callable, const std::function<void(A...)>&);

    static void on_bus_acquired(GDBusConnection* connection, const gchar* name, gpointer user_data);
    static void on_name_acquired(GDBusConnection* connection, const gchar* name, gpointer user_data);
    static void on_name_lost(GDBusConnection* connection, const gchar* name, gpointer user_data);

    static void on_signal(GDBusConnection* connection, const gchar* sender_name, const gchar* object_path,
                          const gchar* interface_name, const gchar* signal_name, GVariant* parameters,
                          gpointer user_data);

private:
    guint                                         owner_id_ {0};
    std::string                                   bus_name_;
    std::shared_ptr<object_registry>              registry_ {std::make_shared<object_registry>()};
    std::mutex                                    signal_subscriptions_mutex_;
    std::atomic<GDBusConnection*>                 connection_ {nullptr}; // Set (once) from the main loop thread.
    name_lost_handler_t                           name_lost_handler_;
    std::mutex                                    name_lost_handler_mutex_;
    std::unordered_map<guint, lifetime_guard_ptr> signal_subscriptions_; // Guarded by the mutex above.
    lifetime_guard_ptr                            lifetime_ {std::make_shared<lifetime_guard>(this)};

    friend class object;
    friend class proxy;
};

} // end of namespace easydbuspp

#include "session_manager.inl"

#endif // EASYDBUSPP_SESSION_MANAGER_H_INCLUDED
