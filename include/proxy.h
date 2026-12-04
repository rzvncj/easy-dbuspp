// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#ifndef EASYDBUSPP_PROXY_H_INCLUDED
#define EASYDBUSPP_PROXY_H_INCLUDED

#include "params.h"
#include "type_mapping.h"
#include "types.h"
#include <chrono>
#include <cstdlib>
#include <functional>
#include <utility>

namespace easydbuspp {

class session_manager;

/*!
 * Proxies connect to D-Bus objects, call their methods, examine and set their properties.
 */
class proxy {

public:
    /*!
     * Use this as the timeout to get GDBus's default (currently 25 seconds, unless the remote object sets its own),
     * which is what proxies do unless told otherwise.
     */
    static constexpr std::chrono::milliseconds default_timeout {-1};

    /*!
     * Use this as the timeout to wait for a reply forever. (This is what GDBus makes of INT_MAX milliseconds; it is
     * not "about 24 days".)
     */
    static constexpr std::chrono::milliseconds no_timeout {G_MAXINT};

    //! Whether creating a proxy fetches the remote object's properties into the cache that cached_property() reads.
    enum class property_loading { LOAD, DO_NOT_LOAD };

    /*!
     * Constructor.
     *
     * @param session_mgr    The session_manager object that manages an established connection to
     *                       the D-Bus.
     * @param bus_name       The bus name that the remote object is connected to.
     * @param interface_name The interface we want to use on the remote object.
     * @param object_path    The path of the remote object.
     * @param timeout        How long method calls and property accesses through this proxy wait for a reply before
     *                       failing with a std::runtime_error. Either default_timeout, no_timeout, or a positive
     *                       number of milliseconds below that. It doesn't apply to creating the proxy itself (see
     *                       'properties').
     * @param properties     property_loading::LOAD (the default) fetches all the properties of the remote object while
     *                       creating the proxy, which is what cached_property() needs. That can take as long as the
     *                       remote object takes to answer (GDBus gives up after its default timeout, whatever the
     *                       'timeout' is) and costs a round trip. property_loading::DO_NOT_LOAD skips it, so creating
     *                       the proxy doesn't depend on the remote object, but cached_property() can't be used.
     * @throw std::invalid_argument if the timeout is out of range.
     */
    proxy(session_manager& session_mgr, const std::string& bus_name, const std::string& interface_name,
          const object_path_t& object_path, std::chrono::milliseconds timeout = default_timeout,
          property_loading properties = property_loading::LOAD);

    //! Destructor. Cleans managed resources up.
    virtual ~proxy() noexcept;

    proxy(const proxy&)            = delete;
    proxy& operator=(const proxy&) = delete;

    /*!
     * Returns the bus name that the proxy is connected to (NOT the bus name of the remote object
     * it represents!).
     *
     * @throw std::runtime_error if the connection has no unique name (e.g. it was closed).
     */
    std::string unique_bus_name() const;

    /*!
     * Calls a method on the remote object.
     *
     * @param method_name The name of the method we want to call on the remote object.
     * @param parameters  Any parameters that the remote method takes. The types and number of
     *                    parameters passed here must match the types and number of arguments
     *                    of the method.
     * @return            Whatever the remote method returns. For multiple return values, this
     *                    will need to be an `std::tuple`.
     * @throw             dbus_error for a remote error with a D-Bus error name; std::runtime_error otherwise,
     *                    including when no reply arrives within the proxy's timeout.
     */
    template <typename R, typename... A>
    [[nodiscard]] R call(const std::string& method_name, const A&... parameters) const;

    /*!
     * Like call(), but waits for the reply for 'timeout' instead of the proxy's own timeout. Useful for the odd
     * operation that needs more (or less) time than the rest.
     *
     * @param timeout     default_timeout, no_timeout, or a positive number of milliseconds below that.
     * @throw             std::invalid_argument if the timeout is out of range, plus whatever call() throws.
     */
    template <typename R, typename... A>
    [[nodiscard]] R call_with_timeout(std::chrono::milliseconds timeout, const std::string& method_name,
                                      const A&... parameters) const;

    /*!
     * Calls a method on the remote object without waiting for, or checking, the answer ("fire and forget"). It is a
     * normal method call for the receiver, which simply isn't asked to send a reply (so no timeout applies and no
     * reply, nor error, ever comes back). Meant for clean-up or shutdown requests to a peer that may be gone or stuck.
     *
     * It only queues the message on the connection and returns, without a main loop having to be running. If the
     * process is about to exit, the message may not have been written yet.
     *
     * @param method_name The name of the method we want to call on the remote object.
     * @param parameters  Any parameters that the remote method takes, as for call().
     * @throw             std::runtime_error if the method name is invalid or the message can't be sent (e.g. the
     *                    connection is closed). Failures on the receiving side are not reported.
     */
    template <typename... A>
    void call_no_reply(const std::string& method_name, const A&... parameters) const;

    /*!
     * Returns a cached property. When we initialize the proxy, it will cache all the properties
     * of the remote object. When one of those are changed, assuming that the remote object
     * triggers the `"PropertiesChanged"` signal, our cache gets updated as well.
     *
     * @param  property_name The name of the property we want to query.
     * @return The value of the requested property.
     * @throw  std::runtime_error if the proxy was created with property_loading::DO_NOT_LOAD, or the property
     *         doesn't exist.
     */
    template <typename T>
    [[nodiscard]] T cached_property(const std::string& property_name) const;

    /*!
     * Sets a cached property. This will only affect the cache of our proxy, not the remote
     * object. If changing the property on the actual remote object is desired, use the
     * `property()` member function instead.
     *
     * @param property_name The name of the property we want to query.
     * @param new_value     The new value we want to set the property to.
     * @throw std::runtime_error if the proxy was created with property_loading::DO_NOT_LOAD.
     */
    template <typename T>
    void cached_property(const std::string& property_name, const T& new_value);

    /*!
     * Sets a property directly on the remote object. Once the call succeeds, our cache is updated
     * with the new value as well (unless the proxy was created with property_loading::DO_NOT_LOAD),
     * so a subsequent read from the cache will reflect the change. If the remote object triggers the
     * `"PropertiesChanged"` signal, the cache is later refreshed with the value it reports.
     *
     * This is expensive, because it incurs a proxy call to `org.freedesktop.DBus.Properties.Set`.
     *
     * @param property_name The name of the property we want to query.
     * @param new_value     The new value we want to set the property to.
     */
    template <typename T>
    void property(const std::string& property_name, const T& new_value);

    /*!
     * Gets a property directly from the remote-object (not from the cache).
     *
     * This is expensive, because it incurs a proxy call to `org.freedesktop.DBus.Properties.Get`.
     *
     * @param property_name The name of the property we want to query.
     * @return The value of the requested property.
     */
    template <typename T>
    [[nodiscard]] T property(const std::string& property_name) const;

private:
    //! Validates the timeout and converts it to what GDBus wants.
    static gint to_gdbus_timeout(std::chrono::milliseconds timeout);

    void send_no_reply(const std::string& method_name, GVariant* parameters, GUnixFDList* fd_list) const;

    template <typename R, typename... A>
    R call_impl(gint timeout_msec, const std::string& method_name, const A&... parameters) const;

    session_manager& session_manager_;
    std::string      bus_name_;
    std::string      interface_name_;
    object_path_t    object_path_;
    gint             timeout_msec_;
    property_loading properties_;
    GDBusProxy*      proxy_ {nullptr};
};

} // end of namespace easydbuspp

#include "proxy.inl"

#endif // EASYDBUSPP_PROXY_H_INCLUDED
