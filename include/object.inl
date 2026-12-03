// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#ifndef EASYDBUSPP_OBJECT_INL_INCLUDED
#define EASYDBUSPP_OBJECT_INL_INCLUDED

#include "session_manager.h"

namespace easydbuspp {

template <typename C, typename R, typename... A>
object::method_handler_t object::add_method_helper(const std::string& name, C&& callable, const std::function<R(A...)>&,
                                                   const std::vector<std::string>& in_argument_names,
                                                   const std::vector<std::string>& out_argument_names)
{
    if constexpr (!std::is_void_v<R>) {
        if constexpr (is_tuple_like_v<R>) {
            if (!out_argument_names.empty() && out_argument_names.size() != std::tuple_size_v<R>)
                throw std::runtime_error("Method '" + name
                                         + "': number of out argument names does not match output tuple size!");
        } else if (!out_argument_names.empty() && out_argument_names.size() != 1)
            throw std::runtime_error("Method '" + name + "': too many out argument names!");
    }

    size_t      arg_index {0};
    std::string method_xml {"  <method name='" + xml_escape(name) + "'>\n"};

    (
        [&]() {
            if constexpr (!std::is_same_v<std::decay_t<A>, dbus_context>) {
                std::string arg_name = "in_arg" + std::to_string(arg_index);

                if (!in_argument_names.empty()) {
                    if (arg_index == in_argument_names.size())
                        throw std::runtime_error("Method '" + name + "': too few input argument names provided!");
                    arg_name = xml_escape(in_argument_names[arg_index]);
                }

                method_xml
                    += "   <arg name='" + arg_name + "' type='" + to_dbus_type_string<A>() + "' direction='in'/>\n";

                ++arg_index;
            }
        }(),
        ...);

    if (!in_argument_names.empty() && in_argument_names.size() != arg_index)
        throw std::runtime_error("Method '" + name
                                 + "': number of input argument names does not match number of arguments!");

    if constexpr (!std::is_void_v<R>) {
        if constexpr (is_tuple_like_v<R>) {
            R output;
            arg_index = 0;

            std::apply(
                [&method_xml, &out_argument_names, &arg_index](auto&&... args) {
                    ((method_xml += "   <arg name='"
                          + (out_argument_names.empty() ? "out_arg" + std::to_string(arg_index++)
                                                        : xml_escape(out_argument_names[arg_index++]))
                          + "' type='" + to_dbus_type_string(args) + "' direction='out'/>\n"),
                     ...);
                },
                output);
        } else
            method_xml += "   <arg name='"
                + (out_argument_names.empty() ? "out_arg0" : xml_escape(out_argument_names[0])) + "' type='"
                + to_dbus_type_string<R>() + "' direction='out'/>\n";
    }

    method_xml += "  </method>\n";
    methods_xml_ += method_xml;

    // std::function needs copyable handlers, so a shared callable is what allows move-only and mutable ones.
    auto shared_callable = std::make_shared<std::decay_t<C>>(std::forward<C>(callable));

    return [shared_callable](GVariant* parameters, GUnixFDList* fd_list, const dbus_context& context) {
        std::tuple<std::decay_t<A>...> fn_args;
        gsize                          param_index {0};

        auto init = [parameters, &param_index, &context](auto& arg) {
            if constexpr (std::is_same_v<std::decay_t<decltype(arg)>, dbus_context>)
                arg = context;
            else
                arg = extract<decltype(arg)>(parameters, param_index++);
        };

        // Initialize the tuple
        std::apply(
            [&init](auto&&... args) {
                ((init(args)), ...);
            },
            fn_args);

        set_up_from_g_unix_fd_list(fd_list, fn_args);

        // The handler owns the fds it receives, but if it throws it can't be expected to have closed them.
        const auto received_fds = snapshot_fds(fn_args);

        try {
            if constexpr (!std::is_void_v<R>) {
                if constexpr (is_tuple_like_v<R>) {
                    auto ret         = std::apply(*shared_callable, fn_args);
                    auto out_fd_list = extract_g_unix_fd_list(ret);
                    return std::pair {to_gvariant(ret), std::move(out_fd_list)};
                } else {
                    auto wrapper     = std::tuple {std::apply(*shared_callable, fn_args)};
                    auto out_fd_list = extract_g_unix_fd_list(wrapper);
                    return std::pair {to_gvariant(wrapper), std::move(out_fd_list)};
                }
            } else {
                std::apply(*shared_callable, fn_args);
                return std::pair<GVariant*, g_unix_fd_list_ptr> {nullptr, g_unix_fd_list_ptr {nullptr, g_object_unref}};
            }
        } catch (...) {
            close_unchanged_fds(received_fds);
            throw;
        }
    };
}

template <typename C>
void object::add_method(const std::string& name, C&& callable, const std::vector<std::string>& in_argument_names,
                        const std::vector<std::string>& out_argument_names)
{
    const std::lock_guard lock {registry_->mutex};

    if (registration_id_ != 0)
        throw std::runtime_error("Can't add method '" + name + "' to an already registered object!");

    using std_function_type = decltype(std::function {std::forward<C>(callable)});

    if (methods_.find(name) != methods_.end())
        throw std::runtime_error("Method '" + name + "' was already added!");

    auto handler   = add_method_helper(name, std::forward<C>(callable), std_function_type {}, in_argument_names,
                                       out_argument_names);
    methods_[name] = handler;
}

template <typename... A>
std::function<void(A...)> object::add_broadcast_signal(const std::string&              name,
                                                       const std::vector<std::string>& argument_names)
{
    auto ret = add_signal<A...>(name, false, argument_names);

    return [ret](A... args) {
        ret("", args...);
    };
}

template <typename... A>
std::function<void(const std::string&, A...)> object::add_unicast_signal(const std::string&              name,
                                                                         const std::vector<std::string>& argument_names)
{
    return add_signal<A...>(name, true, argument_names);
}

template <typename... A>
std::function<void(const std::string&, A...)> object::add_signal(const std::string& name, bool unicast,
                                                                 const std::vector<std::string>& argument_names)
{
    const std::lock_guard lock {registry_->mutex};

    if (registration_id_ != 0)
        throw std::runtime_error("Can't add signal '" + name + "' to an already registered object!");

    if (!argument_names.empty() && argument_names.size() != sizeof...(A))
        throw std::runtime_error("Signal '" + name
                                 + "': number of in argument names does not match number of arguments!");

    if (!signal_names_.insert(name).second)
        throw std::runtime_error("Signal '" + name + "' was already added!");

    std::string signal_xml {"  <signal name='" + xml_escape(name) + "'>\n"};

    int arg_index = 0;

    ((signal_xml += "   <arg type='" + to_dbus_type_string<A>() + "' name='"
          + (argument_names.empty() ? "arg" + std::to_string(arg_index++) : xml_escape(argument_names[arg_index++]))
          + "'/>\n"),
     ...);

    signal_xml += "  </signal>\n";
    signals_xml_ += signal_xml;

    return [this, name, unicast](const std::string& bus_name, A... args) {
        if (!manager_lifetime_->enter<session_manager>())
            throw std::runtime_error("Unable to send signal '" + name + "': the session_manager no longer exists!");

        const request_scope scope {*manager_lifetime_};

        if (!session_manager_.connection_)
            throw std::runtime_error("Unable to send signal '" + name
                                     + "': the D-Bus connection needs to be established first!");

        std::tuple<A...> fn_args(args...);

        g_dbus_connection_emit_signal(session_manager_.connection_, unicast ? bus_name.c_str() : nullptr,
                                      object_path_.c_str(), interface_name_.c_str(), name.c_str(), to_gvariant(fn_args),
                                      nullptr);
    };
}

template <typename T>
void object::add_property(const std::string& name, T&& value)
{
    const std::lock_guard lock {registry_->mutex};

    if (registration_id_ != 0)
        throw std::runtime_error("Can't add property '" + name + "' to an already registered object!");

    if (properties_.find(name) != properties_.end())
        throw std::runtime_error("Property '" + name + "' was already added!");

    // C strings (including literals) can't be written to, and are stored as std::string so the property owns its value.
    constexpr bool is_c_string = decay_same_v<T, const char*> || decay_same_v<T, char*>;
    using stored_t             = std::conditional_t<is_c_string, std::string, std::decay_t<T>>;

    std::string property_xml {"  <property name='" + xml_escape(name) + "' type='" + to_dbus_type_string<stored_t>()
                              + "' access='"};

    if constexpr (is_c_string || !is_output_type_v<T>) {
        property_xml += "read";
        properties_[name] = std::pair<property_read_handler_t, property_write_handler_t>(
            [stored = stored_t(value)] {
                return to_gvariant(stored);
            },
            {});
    } else {
        property_xml += "readwrite";
        properties_[name] = std::pair<property_read_handler_t, property_write_handler_t>(
            [&value] {
                return to_gvariant(value);
            },
            [this, &value, name](GVariant* new_value) {
                value = from_gvariant<T>(new_value);
                emit_properties_update_signal(name, to_gvariant(value));
                return TRUE;
            });
    }

    property_xml += "'/>\n";
    properties_xml_ += property_xml;
}

template <typename T>
void object::add_property(const std::string& name, std::atomic<T>& value)
{
    const std::lock_guard lock {registry_->mutex};

    if (registration_id_ != 0)
        throw std::runtime_error("Can't add property '" + name + "' to an already registered object!");

    if (properties_.find(name) != properties_.end())
        throw std::runtime_error("Property '" + name + "' was already added!");

    std::string property_xml {"  <property name='" + xml_escape(name) + "' type='" + to_dbus_type_string<T>()
                              + "' access='readwrite'/>\n"};
    properties_xml_ += property_xml;

    properties_[name] = std::pair<property_read_handler_t, property_write_handler_t>(
        [&value] {
            return to_gvariant(value.load());
        },
        [this, &value, name](GVariant* new_value) {
            const T stored_value = from_gvariant<T>(new_value);
            value.store(stored_value);
            emit_properties_update_signal(name, to_gvariant(stored_value));
            return TRUE;
        });
}

template <typename T>
void object::add_property(const std::string& name, T& value, std::shared_mutex& mutex)
{
    const std::lock_guard lock {registry_->mutex};

    if (registration_id_ != 0)
        throw std::runtime_error("Can't add property '" + name + "' to an already registered object!");

    if (properties_.find(name) != properties_.end())
        throw std::runtime_error("Property '" + name + "' was already added!");

    std::string property_xml {"  <property name='" + xml_escape(name) + "' type='" + to_dbus_type_string<T>()
                              + "' access='readwrite'/>\n"};
    properties_xml_ += property_xml;

    properties_[name] = std::pair<property_read_handler_t, property_write_handler_t>(
        [&value, &mutex] {
            const std::shared_lock lock {mutex};
            return to_gvariant(value);
        },
        [this, &value, &mutex, name](GVariant* new_value) {
            T stored_value = from_gvariant<T>(new_value);
            {
                const std::unique_lock lock {mutex};
                value = stored_value;
            }
            emit_properties_update_signal(name, to_gvariant(stored_value));
            return TRUE;
        });
}

template <typename T>
void object::add_property(const std::string& name, const std::function<T()>& getter,
                          const std::function<bool(const T&)>& setter)
{
    const std::lock_guard lock {registry_->mutex};

    if (registration_id_ != 0)
        throw std::runtime_error("Can't add property '" + name + "' to an already registered object!");

    if (!setter && !getter)
        throw std::runtime_error("Property '" + name + "': needs to provide at least a setter or a getter!");

    if (properties_.find(name) != properties_.end())
        throw std::runtime_error("Property '" + name + "' was already added!");

    std::string property_xml {"  <property name='" + xml_escape(name) + "' type='" + to_dbus_type_string<T>()
                              + "' access='"};

    if (!setter)
        property_xml += "read";
    else if (!getter)
        property_xml += "write";
    else
        property_xml += "readwrite";

    property_xml += "'/>\n";
    properties_xml_ += property_xml;

    auto read_lambda = [getter] {
        return to_gvariant(getter());
    };

    auto write_lambda = [this, getter, setter, name](GVariant* new_value) {
        const gboolean ret = setter(from_gvariant<T>(new_value));

        // Announce what the property holds now (the setter may have adjusted it), but never reveal a write-only one.
        // The write has happened by now, so a failure here must not be reported as a failed write.
        if (ret && getter) {
            try {
                emit_properties_update_signal(name, to_gvariant(getter()));
            } catch (const std::exception& e) {
                g_warning("Could not announce the new value of property '%s': %s", name.c_str(), e.what());
            } catch (...) {
                g_warning("Could not announce the new value of property '%s': unknown exception", name.c_str());
            }
        }

        return ret;
    };

    properties_[name] = std::pair {getter ? read_lambda : property_read_handler_t {},
                                   setter ? write_lambda : property_write_handler_t {}};
}

} // end of namespace easydbuspp

#endif // EASYDBUSPP_OBJECT_INL_INCLUDED
