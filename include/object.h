// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#ifndef EASYDBUSPP_OBJECT_H_INCLUDED
#define EASYDBUSPP_OBJECT_H_INCLUDED

#include "g_thread_pool.h"
#include "lifetime_guard.h"
#include "params.h"
#include "session_manager.h"
#include "type_mapping.h"
#include "types.h"
#include <atomic>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace easydbuspp {

class session_manager;

/*!
 * This is the basic building block for a D-Bus service. It's a D-Bus interface and object all rolled into one.
 * When its associated session_manager object gets a bus connection, it will register the object on the bus and
 * start using the registered method callbacks and properties as incoming requests require.
 *
 * Objects should be fully set up (methods, properties, signals added) before the main loop is started. An object
 * that is created after the session_manager already has its bus connection isn't registered automatically: add
 * everything first, then call publish().
 *
 * Objects created before the connection is up are registered automatically at some unpredictable moment once it
 * is, after which methods and properties can't be added anymore. If that's a problem (e.g. when objects are set up
 * on other threads while the main loop is already starting), pass registration_mode::MANUAL: such an object is never
 * registered until publish() is called, so it can be set up at leisure.
 *
 * An object may be destroyed after its session_manager (which then disconnects it from the bus). It can't be
 * published or emit signals anymore: publish() does nothing, and emitting a signal throws std::runtime_error.
 */
class object {

    using method_handler_t
        = std::function<std::pair<GVariant*, g_unix_fd_list_ptr>(GVariant*, GUnixFDList*, const dbus_context&)>;
    using property_read_handler_t  = std::function<GVariant*()>;
    using property_write_handler_t = std::function<gboolean(GVariant*)>;

public:
    //! Used in (optional) pre-request handlers.
    enum class request_type { METHOD, GET_PROPERTY, SET_PROPERTY };

    //! Whether the object gets registered on the bus by itself when its session_manager connects.
    enum class registration_mode { AUTOMATIC, MANUAL };

    //! Type to which all pre-request handler callbacks must conform.
    using pre_request_handler_t = std::function<void(request_type, const dbus_context&)>;

public:
    /*!
     * Constructor.
     *
     * @param session_mgr     This object is responsible for establishing and maintaining the D-Bus connection.
     * @param interface_name  The name of the interface that will get registered on the bus once the
     *                        session_manager connection is up. These things look like a reverse-domain, e.g.
     *                        "net.my_domain.my_host.widget_interface".
     * @param object_path     The object path that will uniquely identify this object. It would look like a
     *                        UNIX filesystem path (e.g. "/net/my_domain/my_host/shiniest_widget").
     * @param mode            registration_mode::AUTOMATIC (the default) registers the object as soon as the bus
     *                        connection is up. registration_mode::MANUAL leaves that to publish().
     */
    object(session_manager& session_mgr, const std::string& interface_name, const object_path_t& object_path,
           registration_mode mode = registration_mode::AUTOMATIC);

    //! Destructor. If applicable, will disconnect the object from its D-Bus connection.
    ~object() noexcept;

    /*!
     * Unregister this object immediately and invoke destroy after all in-flight handlers finish. This is intended for
     * removing an object from one of its own handlers; destroy must release the object's owning storage.
     * The callback may run synchronously or on the thread that finishes the last request, and may race with other
     * destruction paths. It must be idempotent, must not access the object, and should erase the owner entry under its
     * owner's lock.
     *
     * @throw std::runtime_error if the object is not registered, is already being removed, or destroy is empty.
     */
    void remove_later(std::function<void()> destroy);

    object(const object&)            = delete;
    object& operator=(const object&) = delete;

    /*!
     * Associate a callback with a D-Bus method (generates XML introspection data as well).
     *
     * @param name               The name of the method, as displayed when introspecting the D-Bus object.
     * @param callable           Any callable object at all (it can be an `std::function`, a lambda, a
     *                           function pointer, a custom functor, etc.). As long as it can be converted
     *                           to a corresponding `std::function`. Move-only and `mutable` callables are
     *                           fine, but methods run on a thread pool, so the callable may be invoked
     *                           concurrently and must synchronize any state it mutates.
     * @param in_argument_names  (Optional) A list of parameter names that match each of the arguments of
     *                           `callable`. If the number of names differs from the number of parameters
     *                           `callable` takes, you will get an exception thrown.
     *                           If this parameter is missing, unique parameter names will automatically be
     *                           generated.
     * @param out_argument_names (Optional) A list of names that match each of the member of the return tuple
     *                           of `callable` (which is how we return several values). If `callable` returns
     *                           a single value, this vector will have to contain a single argument. Similarly
     *                           to `in_argument_names`, if this is not specified unique output argument names
     *                           will be generated automatically, and if the size of this vector differs from
     *                           the number of returned arguments, you will get an exception thrown at you.
     * @throw                    std::runtime_error if the object is already registered, or if a method with this
     *                           name was already added.
     */
    template <typename C>
    void add_method(const std::string& name, C&& callable, const std::vector<std::string>& in_argument_names = {},
                    const std::vector<std::string>& out_argument_names = {});

    /*!
     * Add a property (generates XML introspection data as well).
     *
     * @param name  The name of the property, as displayed when introspecting the D-Bus object.
     * @param value Any library supported value at all. The machinery behind this function will automatically
     *              detect and decide whether this will be a read-only or a readwrite property, based on
     *              whether it is a non-const C++ lvalue or not. A non-const lvalue is read and written in
     *              place, so it must outlive the object. Anything else (an rvalue, a const lvalue, a C string)
     *              is copied once, right now, and becomes a read-only property that never sees later changes
     *              to the original.
     * @throw std::runtime_error if the object is already registered, or if a property with this name was already
     *                       added.
     */
    template <typename T>
    void add_property(const std::string& name, T&& value);

    /*!
     * Add an atomic read-write property. Reads and writes use the atomic value's
     * load() and store() operations, respectively.
     *
     * @param name  The name of the property, as displayed when introspecting the D-Bus object.
     * @param value The atomic value backing the property. It must outlive the object.
     * @throw std::runtime_error if the object is already registered, or if a property with this name was already
     *                       added.
     */
    template <typename T>
    void add_property(const std::string& name, std::atomic<T>& value);

    /*!
     * Add a mutex-protected read-write property. The mutex must also be used by
     * any other code accessing value.
     * Do not hold the mutex while making synchronous D-Bus calls.
     *
     * @param name  The name of the property, as displayed when introspecting the D-Bus object.
     * @param value The value backing the property. It must outlive the object.
     * @param mutex The shared mutex protecting value. It must outlive the object.
     * @throw std::runtime_error if the object is already registered, or if a property with this name was already
     *                       added.
     */
    template <typename T>
    void add_property(const std::string& name, T& value, std::shared_mutex& mutex);

    /*!
     * Add a property (generates XML introspection data as well). This will create a read, readwrite,
     * or write-only property depending on which callback is being passed in. Default (uninitialized)
     * functors mean that that particular access type to the property is disabled.
     *
     * @param name   The name of the property, as displayed when introspecting the D-Bus object.
     * @param getter A getter function (i.e. anything taking no arguments and returning a `T`). This
     *               will be used to retrieve the value of the property on each property query.
     * @param setter A setter function (i.e. anything taking a `const T&` argument and returning a
     *               `bool` signifying success/failure to set). This will be called when a D-Bus client
     *               will try to set the variable. When it succeeds and there is a getter, a
     *               `"PropertiesChanged"` signal carrying the getter's value is emitted.
     * @throw    std::runtime_error if the object is already registered, neither callback is provided, or a property
     *           with this name was already added.
     */
    template <typename T>
    void add_property(const std::string& name, const std::function<T()>& getter,
                      const std::function<bool(const T&)>& setter);

    /*!
     * Add a broadcast signal (generates XML introspection data as well). Broadcast signals are sent to
     * everybody, on all buses. A signal may have parameters, so when you receive one you may also get
     * additional data with it. This is the "send a signal out part".
     *
     * @param name           The name of the signal, as displayed when introspecting the D-Bus object.
     * @param argument_names (Optional) If this is not empty (which is the default), its values will
     *                       be used to name the signal's parameters (denoted by the template
     *                       arguments). If it is empty, we'll just generate unique names for the
     *                       signal parameters.
     * @return               A function you can now call to emit the signal. Just call it as you would
     *                       any regular function.
     * @throw                std::runtime_error if the object is already registered, or if a signal with this name
     *                       was already added.
     */
    template <typename... A>
    [[nodiscard]] std::function<void(A...)> add_broadcast_signal(const std::string&              name,
                                                                 const std::vector<std::string>& argument_names = {});

    /*!
     * Add an unicast signal (generates XML introspection data as well). Unicast signals are finicky
     * and not used that often, but they're here for completeness. To use them properly, the sender
     * must explicitly specify the destination bus, and the recipient must explicitly specify that it
     * waits for a signal coming from the sender's bus. No match, no signal.
     * A signal may have parameters, so when you receive one you may also get additional data with it.
     * This is the "send a signal out part".
     *
     * @param name           The name of the signal, as displayed when introspecting the D-Bus object.
     * @param argument_names (Optional) If this is not empty (which is the default), its values will
     *                       be used to name the signal's parameters (denoted by the template
     *                       arguments). If it is empty, we'll just generate unique names for the
     *                       signal parameters.
     * @return               A function you can now call to emit the signal. Just call it as you would
     *                       any regular function. Please note that unlike `add_broadcast_signal()`,
     *                       the `std::function` returned here has an additional `std::string` parameter.
     *                       This is the destination bus name. So where for a broadcast signal you'd
     *                       just say `my_signal(parameters)` and it would be sent to everyone, here
     *                       you'd need to say `my_signal(<unique_bus_name>, parameters)`.
     * @throw                std::runtime_error if the object is already registered, or if a signal with this name
     *                       was already added.
     */
    template <typename... A>
    [[nodiscard]] std::function<void(const std::string&, A...)>
    add_unicast_signal(const std::string& name, const std::vector<std::string>& argument_names = {});

    /*!
     * Add a pre-request handler function. This function (if added) will run before a method call, or
     * a property set or get operation. The parameters to the function will be: the request type, and a
     * `dbus_context` holding the sender (as in the bus name of the sender), the interface name, the object
     * path, and the name (method name for methods, property name for properties). If processing the current method or
     * property needs to be denied, throw an std::exception-derived exception from the handler.
     *
     * @param handler Callback to invoke before any method call, setting or getting a property value.
     */
    void pre_request_handler(const pre_request_handler_t& handler);

    //! Returns this object's interface name.
    std::string interface_name() const;

    //! Returns this object's unique object path.
    object_path_t object_path() const;

    /*!
     * Register the object on the bus right now, using what has been added to it so far. Needed for objects created
     * after their session_manager has already established its bus connection, and for registration_mode::MANUAL
     * objects (registration of other objects happens automatically). Calling it again re-registers the object. Methods
     * and properties cannot be added after the object is registered.
     * If there is no bus connection yet, the object is registered as soon as there is one, as if it had been created
     * with registration_mode::AUTOMATIC.
     *
     * @throw std::runtime_error if the registration fails (e.g. another object already uses this path and interface).
     */
    void publish();

private:
    std::string        introspection_xml() const;
    static std::string xml_escape(const std::string& text);

    void connect();
    void disconnect();

    template <typename C, typename R, typename... A>
    method_handler_t add_method_helper(const std::string& name, C&& callable, const std::function<R(A...)>&,
                                       const std::vector<std::string>& in_argument_names,
                                       const std::vector<std::string>& out_argument_names);

    template <typename... A>
    std::function<void(const std::string&, A...)> add_signal(const std::string& name, bool unicast,
                                                             const std::vector<std::string>& argument_names);

    void emit_properties_update_signal(const std::string& property_name, GVariant* value) const;

    static void handle_method_call(GDBusConnection* connection, const gchar* sender, const gchar* object_path,
                                   const gchar* interface_name, const gchar* method_name, GVariant* parameters,
                                   GDBusMethodInvocation* invocation, gpointer user_data);

    static GVariant* handle_get_property(GDBusConnection* connection, const gchar* sender, const gchar* object_path,
                                         const gchar* interface_name, const gchar* property_name, GError** error,
                                         gpointer user_data);

    static gboolean handle_set_property(GDBusConnection* connection, const gchar* sender, const gchar* object_path,
                                        const gchar* interface_name, const gchar* property_name, GVariant* value,
                                        GError** error, gpointer user_data);

    static void g_thread_pool_function(gpointer data, gpointer user_data);

    //! Runs the methods. Created on first use, so programs that never serve a method don't pay for it.
    static g_thread_pool& thread_pool();

private:
    session_manager&                                                                              session_manager_;
    lifetime_guard_ptr                                                                            manager_lifetime_;
    std::shared_ptr<object_registry>                                                              registry_;
    registration_mode                                                                             registration_mode_;
    guint                                                                                         registration_id_ {0};
    std::string                                                                                   interface_name_;
    object_path_t                                                                                 object_path_;
    std::string                                                                                   methods_xml_;
    std::string                                                                                   properties_xml_;
    std::string                                                                                   signals_xml_;
    std::unordered_set<std::string>                                                               signal_names_;
    std::unordered_map<std::string, method_handler_t>                                             methods_;
    std::unordered_map<std::string, std::pair<property_read_handler_t, property_write_handler_t>> properties_;
    g_dbus_node_info_ptr                                                                          introspection_data_;
    pre_request_handler_t                                                                         pre_request_handler_;
    std::mutex                               pre_request_handler_mutex_;
    lifetime_guard_ptr                       lifetime_ {std::make_shared<lifetime_guard>(this)};
    static inline const GDBusInterfaceVTable interface_vtable_ {
        handle_method_call, handle_get_property, handle_set_property, {}};

    friend class session_manager;
};

} // end of namespace easydbuspp

#include "object.inl"

#endif // EASYDBUSPP_OBJECT_H_INCLUDED
