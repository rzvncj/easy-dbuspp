// SPDX-FileCopyrightText: © 2024 Răzvan Cojocaru <razvanc@mailbox.org>
//
// SPDX-License-Identifier: AGPL-3.0-only

#ifndef EASYDBUSPP_SESSION_MANAGER_INL_INCLUDED
#define EASYDBUSPP_SESSION_MANAGER_INL_INCLUDED

#include "params.h"

namespace easydbuspp {

namespace detail {

//! The tuple of what a signal carries for a handler with parameters A..., i.e. without any dbus_context.
template <typename... A>
using signal_arguments_t
    = decltype(std::tuple_cat(std::declval<std::conditional_t<std::is_same_v<std::decay_t<A>, dbus_context>,
                                                              std::tuple<>, std::tuple<std::decay_t<A>>>>()...));

} // end of namespace detail

template <typename C, typename... A>
session_manager::signal_handler_t session_manager::generate_signal_handler(C&& callable,
                                                                           const std::function<void(A...)>&)
{
    // std::function needs copyable handlers, so a shared callable is what allows move-only and mutable ones.
    auto shared_callable = std::make_shared<std::decay_t<C>>(std::forward<C>(callable));

    return [shared_callable](GVariant* parameters, const dbus_context& context) {
        using arguments_t = detail::signal_arguments_t<A...>;

        // Anybody can emit a signal with any parameters, so don't trust them.
        if (!parameters || !g_variant_is_of_type(parameters, to_dbus_type<arguments_t>()))
            throw std::runtime_error {"Signal parameters are of type '"
                                      + std::string {parameters ? g_variant_get_type_string(parameters) : "(null)"}
                                      + "', expected '" + to_dbus_type_string<arguments_t>() + "'!"};

        std::tuple<std::decay_t<A>...> fn_args;
        gsize                          arg_index {0};

        auto init = [parameters, &arg_index, &context](auto& arg) {
            if constexpr (std::is_same_v<std::decay_t<decltype(arg)>, dbus_context>)
                arg = context;
            else
                arg = extract<decltype(arg)>(parameters, arg_index++);
        };

        // Initialize the tuple
        std::apply(
            [&init](auto&&... args) {
                ((init(args)), ...);
            },
            fn_args);

        std::apply(*shared_callable, fn_args);
    };
}

template <typename C>
session_manager::signal_subscription_id_t
session_manager::signal_subscribe(const std::string& signal_name, C&& callable, const std::string& sender,
                                  const std::string& interface_name, const object_path_t& object_path)
{
    using std_function_type = decltype(std::function {std::forward<C>(callable)});

    return subscribe_to_signal(signal_name, generate_signal_handler(std::forward<C>(callable), std_function_type {}),
                               sender, interface_name, object_path);
}

} // end of namespace easydbuspp

#endif // EASYDBUSPP_SESSION_MANAGER_INL_INCLUDED
