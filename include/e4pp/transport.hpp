#pragma once

#include "e4pp/bev.hpp"
#include <concepts>

namespace e4pp {

// --- Transport concept ---

template<class T>
concept bev_transport = requires(T t, const T ct,
    bufferevent_ptr h, queue_handle_type base,
    evutil_socket_t fd, bev_flag opts,
    const sockaddr* addr, int len,
    dns_handle_type dns, int af, const char* hostname, int port)
{
    { t.create(base, fd, opts) } -> std::same_as<bufferevent_ptr>;
    { t.connect(h, addr, len) };
    { t.connect(h, dns, af, hostname, port) };
    { t.shutdown(h) } noexcept;
};

// --- TCP transport (default, stateless) ---

struct tcp_transport
{
    static bufferevent_ptr create(queue_handle_type base,
        evutil_socket_t fd, bev_flag opts)
    {
        return detail::check_pointer("bufferevent_socket_new",
            bufferevent_socket_new(base, fd, opts));
    }

    static void connect(bufferevent_ptr h,
        const sockaddr* addr, int len)
    {
        assert(h && addr);
        detail::check_result("bufferevent_socket_connect",
            bufferevent_socket_connect(h,
                const_cast<sockaddr*>(addr), len));
    }

    static void connect(bufferevent_ptr h,
        dns_handle_type dns, int af,
        const char* hostname, int port)
    {
        assert(h && dns);
        detail::check_result("bufferevent_socket_connect_hostname",
            bufferevent_socket_connect_hostname(h, dns,
                af, hostname, port));
    }

    static void shutdown(bufferevent_ptr) noexcept
    {
        // TCP: nothing special, bufferevent_free handles close
    }
};

static_assert(bev_transport<tcp_transport>);

} // namespace e4pp
