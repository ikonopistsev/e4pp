#pragma once

#include "e4pp/bev.hpp"
#include "e4pp/transport.hpp"
#include "e4pp/functional.hpp"
#include <functional>
#include <utility>
#include <type_traits>

namespace e4pp {

// --- std::function-based handler for buffer events ---

struct bev_fun
{
    std::function<void(short)> on_event{};
    std::function<void(buffer_ref)> on_read{};
    std::function<void()> on_write{};
};

// proxy_call overload for bev_fun
// Returns tuple: (arg, event_cb, read_cb, write_cb)
// Same order as proxy_call(event_fn<T>&)
inline auto proxy_call(bev_fun& fn)
{
    return std::make_tuple(&fn,
        [](struct bufferevent*, short what, void *arg){
            assert(arg);
            try {
                if (auto& f = static_cast<bev_fun*>(arg)->on_event)
                    f(what);
            }
            catch (...)
            {   }
        },
        [](struct bufferevent* bev, void *arg){
            assert(arg);
            try {
                if (auto& f = static_cast<bev_fun*>(arg)->on_read)
                    f(buffer_ref(bufferevent_get_input(bev)));
            }
            catch (...)
            {   }
        },
        [](struct bufferevent*, void *arg){
            assert(arg);
            try {
                if (auto& f = static_cast<bev_fun*>(arg)->on_write)
                    f();
            }
            catch (...)
            {   }
        });
}

// --- basic_buffer_event ---

template<class H, class T = tcp_transport>
class basic_buffer_event;

using buffer_event = basic_buffer_event<bev_fun>;

template<class H, class T>
class basic_buffer_event final
    : bev
{
    H handler_;
    [[no_unique_address]] T transport_{};
    using parent_type = bev;

    // Wire handler callbacks to the underlying bufferevent
    // proxy_call returns: (arg, event_cb, read_cb, write_cb)
    // set_cb expects:     (read_cb, write_cb, event_cb, arg)
    void wire() noexcept
    {
        if (handle())
        {
            auto t = proxy_call(handler_);
            parent_type::set_cb(
                std::get<2>(t),   // read_cb
                std::get<3>(t),   // write_cb
                std::get<1>(t),   // event_cb
                std::get<0>(t));  // arg
        }
    }

    void unwire() noexcept
    {
        if (handle())
            parent_type::set_cb(nullptr, nullptr, nullptr, nullptr);
    }

public:
    // --- Expose parent API ---
    using parent_type::handle;
    using parent_type::operator bufferevent_ptr;
    using parent_type::operator bool;
    using parent_type::ref;
    using parent_type::input;
    using parent_type::output;
    using parent_type::input_handle;
    using parent_type::output_handle;
    using parent_type::input_buffer;
    using parent_type::output_buffer;
    using parent_type::queue_handle;
    using parent_type::queue;
    using parent_type::get_fd;
    using parent_type::get_dns_error;
    using parent_type::enable;
    using parent_type::disable;
    using parent_type::set_watermark;
    using parent_type::get_max_to_read;
    using parent_type::get_max_to_write;
    using parent_type::lock;
    using parent_type::unlock;
    using parent_type::write;
    using parent_type::read;
    using parent_type::set_timeout;

    // --- Construction / Destruction ---

    basic_buffer_event()
        requires (std::is_default_constructible_v<H> &&
                  std::is_default_constructible_v<T>)
    = default;

    basic_buffer_event(const basic_buffer_event&) = delete;
    basic_buffer_event& operator=(const basic_buffer_event&) = delete;

    basic_buffer_event(basic_buffer_event&& that) noexcept
        : parent_type(std::move(that))
        , handler_(std::move(that.handler_))
        , transport_(std::move(that.transport_))
    {
        wire();
    }

    basic_buffer_event& operator=(basic_buffer_event&& that) noexcept
    {
        if (this != &that)
        {
            unwire();
            parent_type::operator=(std::move(that));
            handler_ = std::move(that.handler_);
            transport_ = std::move(that.transport_);
            wire();
        }
        return *this;
    }

    ~basic_buffer_event()
    {
        if (handle())
        {
            unwire();
            transport_.shutdown(handle());
        }
    }

    // Create bufferevent via transport and wire handler
    basic_buffer_event(queue_handle_type queue, H handler,
        evutil_socket_t fd = -1, bev_flag opt = bev_close_on_free)
        requires std::is_default_constructible_v<T>
        : handler_(std::move(handler))
    {
        parent_type::attach(transport_.create(queue, fd, opt));
        wire();
    }

    // Create bufferevent via transport with explicit transport instance
    basic_buffer_event(queue_handle_type queue, H handler,
        T transport, evutil_socket_t fd = -1,
        bev_flag opt = bev_close_on_free)
        : handler_(std::move(handler))
        , transport_(std::move(transport))
    {
        parent_type::attach(transport_.create(queue, fd, opt));
        wire();
    }

    // Attach existing bufferevent_ptr (takes ownership)
    basic_buffer_event(bufferevent_ptr ptr, H handler)
        requires std::is_default_constructible_v<T>
        : handler_(std::move(handler))
    {
        parent_type::attach(ptr);
        wire();
    }

    // Attach existing bufferevent_ptr with explicit transport
    basic_buffer_event(bufferevent_ptr ptr, H handler, T transport)
        : handler_(std::move(handler))
        , transport_(std::move(transport))
    {
        parent_type::attach(ptr);
        wire();
    }

    // --- Attach / Release / Reset ---

    void attach(bufferevent_ptr ptr) noexcept
    {
        parent_type::attach(ptr);
        wire();
    }

    auto release() noexcept
    {
        unwire();
        return parent_type::release();
    }

    void reset() noexcept
    {
        if (handle())
        {
            unwire();
            transport_.shutdown(handle());
        }
        parent_type::reset();
    }

    // Create and attach via transport
    void create(queue_handle_type queue,
        evutil_socket_t fd = -1, bev_flag opt = bev_close_on_free)
    {
        parent_type::attach(transport_.create(queue, fd, opt));
        wire();
    }

    // --- Configuration ---

    void set(queue_handle_type queue)
    {
        parent_type::set(queue);
    }

    void set(evutil_socket_t fd)
    {
        parent_type::set(fd);
    }

    // --- Connect (delegated to transport) ---

    void connect(const sockaddr* sa, int salen)
    {
        transport_.connect(assert_handle(), sa, salen);
    }

    void connect(dns_handle_type dns, int af,
        const std::string& hostname, int port)
    {
        transport_.connect(assert_handle(),
            dns, af, hostname.c_str(), port);
    }

    void connect(dns_handle_type dns,
        const std::string& hostname, int port)
    {
        connect(dns, AF_UNSPEC, hostname, port);
    }

    void connect4(dns_handle_type dns,
        const std::string& hostname, int port)
    {
        connect(dns, AF_INET, hostname, port);
    }

    void connect6(dns_handle_type dns,
        const std::string& hostname, int port)
    {
        connect(dns, AF_INET6, hostname, port);
    }

    // --- Shutdown (delegated to transport) ---

    void shutdown() noexcept
    {
        transport_.shutdown(handle());
    }

    // --- Sync (thread-safe access) ---

    template<typename F>
    void sync(F fn)
    {
        parent_type::lock();
        try {
            fn(*this);
        }
        catch (...) {
            parent_type::unlock();
            throw;
        }
        parent_type::unlock();
    }

    // --- Handler access ---

    H& handler() noexcept
    {
        return handler_;
    }

    const H& handler() const noexcept
    {
        return handler_;
    }

    // --- Transport access ---

    T& transport() noexcept
    {
        return transport_;
    }

    const T& transport() const noexcept
    {
        return transport_;
    }
};

} // namespace e4pp
