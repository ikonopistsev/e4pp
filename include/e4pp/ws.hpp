/*
 * e4pp::http::ws — C++ wrapper over e4ws client WebSocket library.
 *
 * Usage:
 *   1. Create http::connection to the server.
 *   2. Create http::request, add Upgrade headers, make_request().
 *   3. In the HTTP response callback (101 Switching Protocols),
 *      create ws::session from the evhttp_request*:
 *
 *        ws::session ses{req, on_msg_fn, &ctx};
 *      or
 *        auto ses = ws::create_session(req, msg_cb);
 *
 *   The session takes over the underlying connection/bufferevent
 *   from the HTTP request and manages its lifetime.
 */
#pragma once

#include "e4pp/http/request.hpp"
#include <e4ws/e4ws.h>
#include <functional>
#include <string_view>

namespace e4pp {
namespace http {
namespace ws {

// ---- native callback type aliases ----

using session_handle = e4ws_connection*;

namespace detail {

using msg_native_fn = e4ws_on_msg_cb;
using close_native_fn = e4ws_on_close_cb;
using frame_start_native_fn = e4ws_on_frame_start_cb;
using frame_chunk_native_fn = e4ws_on_frame_chunk_cb;
using frame_end_native_fn = e4ws_on_frame_end_cb;
using genmask_native_fn = e4ws_genmask_cb;

// ---- allocator: non-owning reference (no-op free) ----

struct session_ref_allocator final
{
    constexpr static session_handle allocate(session_handle other) noexcept
    {
        return other;
    }

    constexpr static void free(session_handle) noexcept
    {   }
};

// ---- allocator: owning (calls e4ws_connection_free) ----

struct session_allocator final
{
    // Primary: create from evhttp_request* (after 101 Upgrade).
    // Extracts evhttp_connection, takes over its bufferevent.
    static auto allocate(evhttp_request* req,
        msg_native_fn fn, void *arg)
    {
        assert(fn);
        assert(req);
        return e4pp::detail::check_pointer(
            "e4ws_connection_new_from_request",
            e4ws_connection_new_from_request(req, fn, arg));
    }

    // From evhttp_connection* (after 101 Upgrade).
    // Takes over the bufferevent; evcon must not be used for HTTP after.
    static auto allocate(evhttp_connection* evcon,
        msg_native_fn fn, void *arg)
    {
        assert(fn);
        assert(evcon);
        return e4pp::detail::check_pointer(
            "e4ws_connection_new_take_over",
            e4ws_connection_new_take_over(evcon, fn, arg));
    }

    // From raw bufferevent (caller keeps bev ownership).
    static auto allocate(bufferevent* bev,
        msg_native_fn fn, void *arg)
    {
        assert(fn);
        assert(bev);
        return e4pp::detail::check_pointer(
            "e4ws_connection_new",
            e4ws_connection_new(bev, fn, arg));
    }

    static void free(session_handle ptr) noexcept
    {
        e4ws_connection_free(ptr);
    }
};

} // namespace detail

// ---- forward declarations ----

template<class A>
class basic_session;

using session = basic_session<detail::session_allocator>;
using session_ref = basic_session<detail::session_ref_allocator>;

// ===================================================================
// basic_session<A> — WebSocket session wrapper.
//
//   session      — owning (unique_ptr frees via e4ws_connection_free)
//   session_ref  — non-owning reference (no-op deleter)
// ===================================================================

template<class A>
class basic_session final
{
    using this_type = basic_session<A>;

public:
    using handle_type = session_handle;

private:
    struct deleter final
    {
        void operator()(handle_type ptr) noexcept
        {
            A::free(ptr);
        }
    };

    std::unique_ptr<e4ws_connection, deleter> handle_{};

    auto assert_handle() const noexcept
    {
        auto h = handle();
        assert(h);
        return h;
    }

public:
    basic_session() = default;
    ~basic_session() = default;

    // Non-owning ref from raw pointer (session_ref only)
    explicit basic_session(session_handle ptr) noexcept
        : handle_{ptr}
    {
        static_assert(std::is_same_v<this_type, session_ref>);
        assert(ptr);
    }

    // Owning constructor — forwards args to A::allocate()
    template<class ... Args>
    explicit basic_session(Args&&... args)
        : handle_{A::allocate(std::forward<Args>(args)...)}
    {
        static_assert(!std::is_same_v<this_type, session_ref>);
        assert(handle());
    }

    // Copy (session_ref only — shallow)
    basic_session(const basic_session& other) noexcept
        : handle_{other.handle()}
    {
        static_assert(std::is_same_v<this_type, session_ref>);
    }

    basic_session& operator=(const basic_session& other) noexcept
    {
        static_assert(std::is_same_v<this_type, session_ref>);
        handle_.reset(other.handle());
        return *this;
    }

    // Move
    basic_session(basic_session&& that) noexcept
    {
        std::swap(handle_, that.handle_);
    }

    basic_session& operator=(basic_session&& that) noexcept
    {
        std::swap(handle_, that.handle_);
        return *this;
    }

    // ---- handle access ----

    auto handle() const noexcept
    {
        return handle_.get();
    }

    operator session_handle() const noexcept
    {
        return handle();
    }

    explicit operator session_ref() const noexcept
    {
        return ref();
    }

    session_ref ref() const noexcept
    {
        return session_ref{handle()};
    }

    operator bool() const noexcept
    {
        return nullptr != handle();
    }

    // ---- send ----

    void send_text(const char *data, std::size_t len)
    {
        e4ws_send_text(assert_handle(), data, len);
    }

    void send_text(std::string_view text)
    {
        e4ws_send_text(assert_handle(), text.data(), text.size());
    }

    void send_binary(const char *data, std::size_t len)
    {
        e4ws_send_binary(assert_handle(), data, len);
    }

    void send_binary(const void *data, std::size_t len)
    {
        e4ws_send_binary(assert_handle(),
            static_cast<const char*>(data), len);
    }

    void send_ping(const char *data = nullptr, std::size_t len = 0)
    {
        e4ws_send_ping(assert_handle(), data, len);
    }

    void send_pong(const char *data = nullptr, std::size_t len = 0)
    {
        e4ws_send_pong(assert_handle(), data, len);
    }

    // ---- close ----

    void close(uint16_t reason = E4WS_CR_NORMAL)
    {
        e4ws_close(assert_handle(), reason);
    }

    // ---- callbacks ----

    void on_close(detail::close_native_fn fn, void *arg)
    {
        e4ws_connection_set_closecb(assert_handle(), fn, arg);
    }

    template<class F>
    void on_close(F& fn)
    {
        auto pair = proxy_call(fn);
        on_close(pair.second, pair.first);
    }

    void on_frame(detail::frame_start_native_fn start_fn,
        detail::frame_chunk_native_fn chunk_fn,
        detail::frame_end_native_fn end_fn, void *arg)
    {
        e4ws_connection_set_frame_cbs(assert_handle(),
            start_fn, chunk_fn, end_fn, arg);
    }

    // ---- options ----

    void set_no_buffering(bool val)
    {
        e4ws_set_no_buffering(assert_handle(), val ? 1 : 0);
    }

    void set_genmask(detail::genmask_native_fn fn, void *arg)
    {
        e4ws_set_genmask(assert_handle(), fn, arg);
    }

    // ---- accessors ----

    auto buffer_event() const noexcept
    {
        return e4ws_connection_get_bufferevent(assert_handle());
    }

    // ---- lifetime ----

    void destroy()
    {
        handle_.reset();
    }

    auto release() noexcept
    {
        static_assert(!std::is_same_v<this_type, session_ref>);
        return handle_.release();
    }
};

// ===================================================================
// Callback wrappers (member-function-pointer style)
// ===================================================================

// Message callback: void (T::*)(session_ref, int opcode, const unsigned char*, size_t)
template<class T>
struct msg_fn final
{
    using fn_type = void (T::*)(session_ref, int,
        const unsigned char*, std::size_t);
    using self_type = T;

    fn_type fn_{};
    T& self_;

    void call(session_handle ses, int type,
        const unsigned char* data, std::size_t len) noexcept
    {
        assert(fn_);
        try {
            (self_.*fn_)(session_ref{ses}, type, data, len);
        }
        catch (...)
        {   }
    }
};

// Close callback: void (T::*)(session_ref)
template<class T>
struct closecb_fn final
{
    using fn_type = void (T::*)(session_ref);
    using self_type = T;

    fn_type fn_{};
    T& self_;

    void call(session_handle ses) noexcept
    {
        assert(fn_);
        try {
            (self_.*fn_)(session_ref{ses});
        }
        catch (...)
        {   }
    }
};

// ---- proxy_call for member-function wrappers ----

template<class T>
auto proxy_call(msg_fn<T>& fn)
{
    return std::make_pair(&fn,
        [](e4ws_connection* ses, int type,
            const unsigned char* data, size_t len, void *arg) {
            assert(arg);
            try {
                static_cast<msg_fn<T>*>(arg)->call(ses, type, data, len);
            }
            catch (...)
            {   }
        });
}

template<class T>
auto proxy_call(closecb_fn<T>& fn)
{
    return std::make_pair(&fn,
        [](e4ws_connection* ses, void *arg) {
            assert(arg);
            try {
                static_cast<closecb_fn<T>*>(arg)->call(ses);
            }
            catch (...)
            {   }
        });
}

// ===================================================================
// std::function callback types
// ===================================================================

using msg_fun = std::function<void(session_ref, int,
    const unsigned char*, std::size_t)>;
using closecb_fun = std::function<void(session_ref)>;

// ---- proxy_call for std::function ----

inline auto proxy_call(msg_fun& fn)
{
    return std::make_pair(&fn,
        [](e4ws_connection* ses, int type,
            const unsigned char* data, size_t len, void *arg) {
            assert(arg);
            auto fn = static_cast<msg_fun*>(arg);
            try {
                (*fn)(session_ref{ses}, type, data, len);
            }
            catch (...)
            {   }
        });
}

inline auto proxy_call(closecb_fun& fn)
{
    return std::make_pair(&fn,
        [](e4ws_connection* ses, void *arg) {
            assert(arg);
            auto fn = static_cast<closecb_fun*>(arg);
            try {
                (*fn)(session_ref{ses});
            }
            catch (...)
            {   }
        });
}

// ===================================================================
// create_session helpers
// ===================================================================

// ---- from evhttp_request* (primary — after 101 Upgrade) ----

template<class T>
session create_session(evhttp_request* req, msg_fn<T>& cb)
{
    auto pair = proxy_call(cb);
    return session{req, pair.second, pair.first};
}

inline session create_session(evhttp_request* req, msg_fun& cb)
{
    auto pair = proxy_call(cb);
    return session{req, pair.second, pair.first};
}

inline session create_session(evhttp_request* req,
    detail::msg_native_fn fn, void *arg)
{
    return session{req, fn, arg};
}

// ---- from evhttp_connection* (after 101 Upgrade) ----

template<class T>
session create_session(evhttp_connection* evcon, msg_fn<T>& cb)
{
    auto pair = proxy_call(cb);
    return session{evcon, pair.second, pair.first};
}

inline session create_session(evhttp_connection* evcon, msg_fun& cb)
{
    auto pair = proxy_call(cb);
    return session{evcon, pair.second, pair.first};
}

inline session create_session(evhttp_connection* evcon,
    detail::msg_native_fn fn, void *arg)
{
    return session{evcon, fn, arg};
}

// ---- from raw bufferevent* ----

template<class T>
session create_session(bufferevent* bev, msg_fn<T>& cb)
{
    auto pair = proxy_call(cb);
    return session{bev, pair.second, pair.first};
}

inline session create_session(bufferevent* bev, msg_fun& cb)
{
    auto pair = proxy_call(cb);
    return session{bev, pair.second, pair.first};
}

inline session create_session(bufferevent* bev,
    detail::msg_native_fn fn, void *arg)
{
    return session{bev, fn, arg};
}

} // namespace ws
} // namespace http
} // namespace e4pp
