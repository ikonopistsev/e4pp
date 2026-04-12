#pragma once

#include "e4pp/e4pp.hpp"
#include "e4pp/buffer.hpp"
#include <wslay/wslay.h>
#include <functional>
#include <string_view>

namespace e4pp {
namespace wslay {

using context_ptr = wslay_event_context*;
using opcode = wslay_opcode;
using status_code = wslay_status_code;
using event_msg = wslay_event_msg;
using on_msg_recv_arg = wslay_event_on_msg_recv_arg;

// Forward declaration
template<class A>
class basic_context;

namespace detail {

using recv_native_fn = wslay_event_recv_callback;
using send_native_fn = wslay_event_send_callback;
using genmask_native_fn = wslay_event_genmask_callback;
using on_msg_recv_native_fn = wslay_event_on_msg_recv_callback;
using on_frame_recv_start_native_fn = wslay_event_on_frame_recv_start_callback;
using on_frame_recv_chunk_native_fn = wslay_event_on_frame_recv_chunk_callback;
using on_frame_recv_end_native_fn = wslay_event_on_frame_recv_end_callback;

struct context_ref_allocator final
{
    constexpr static inline context_ptr allocate(context_ptr other) noexcept
    {
        return other;
    }

    constexpr static inline void free(context_ptr) noexcept
    {   }
};

struct context_client_allocator final
{
    static auto allocate(const wslay_event_callbacks* cbs, void *arg)
    {
        context_ptr ctx = nullptr;
        auto rc = wslay_event_context_client_init(&ctx, cbs, arg);
        if (rc != 0)
            throw std::runtime_error("wslay_event_context_client_init");
        return e4pp::detail::check_pointer(
            "wslay_event_context_client_init", ctx);
    }

    static void free(context_ptr ptr) noexcept
    {
        wslay_event_context_free(ptr);
    }
};

struct context_server_allocator final
{
    static auto allocate(const wslay_event_callbacks* cbs, void *arg)
    {
        context_ptr ctx = nullptr;
        auto rc = wslay_event_context_server_init(&ctx, cbs, arg);
        if (rc != 0)
            throw std::runtime_error("wslay_event_context_server_init");
        return e4pp::detail::check_pointer(
            "wslay_event_context_server_init", ctx);
    }

    static void free(context_ptr ptr) noexcept
    {
        wslay_event_context_free(ptr);
    }
};

} // namespace detail

// Type aliases
using context_ref = basic_context<detail::context_ref_allocator>;
using client_context = basic_context<detail::context_client_allocator>;
using server_context = basic_context<detail::context_server_allocator>;

// Callback struct for member function pointers
// recv_fn, send_fn, on_msg_recv_fn
template<class T>
struct context_fn final
{
    using recv_fn_type = ssize_t (T::*)(uint8_t*, size_t, int);
    using send_fn_type = ssize_t (T::*)(const uint8_t*, size_t, int);
    using genmask_fn_type = int (T::*)(uint8_t*, size_t);
    using on_msg_recv_fn_type = void (T::*)(context_ref, const on_msg_recv_arg&);
    using self_type = T;

    recv_fn_type recv_fn_{};
    send_fn_type send_fn_{};
    genmask_fn_type genmask_fn_{};
    on_msg_recv_fn_type on_msg_recv_fn_{};
    T& self_;

    ssize_t recv(uint8_t *buf, size_t len, int flags) noexcept
    {
        assert(recv_fn_);
        try {
            return (self_.*recv_fn_)(buf, len, flags);
        } 
        catch (...)
        {   return -1; }
    }

    ssize_t send(const uint8_t *data, size_t len, int flags) noexcept
    {
        assert(send_fn_);
        try {
            return (self_.*send_fn_)(data, len, flags);
        } 
        catch (...)
        {   return -1; }
    }

    int genmask(uint8_t *buf, size_t len) noexcept
    {
        if (!genmask_fn_)
            return -1;
        try {
            return (self_.*genmask_fn_)(buf, len);
        } 
        catch (...)
        {   return -1; }
    }

    void on_msg_recv(context_ptr ctx, const on_msg_recv_arg *arg) noexcept
    {
        assert(on_msg_recv_fn_);
        try {
            (self_.*on_msg_recv_fn_)(context_ref{ctx}, *arg);
        } 
        catch (...)
        {   }
    }
};

template<class T>
auto make_callbacks(context_fn<T>& fn)
{
    auto cbs = wslay_event_callbacks{
        // recv_callback
        [](wslay_event_context_ptr, uint8_t *buf, size_t len, 
            int flags, void *arg) -> ssize_t {
            assert(arg);
            return static_cast<context_fn<T>*>(arg)->recv(buf, len, flags);
        },
        // send_callback
        [](wslay_event_context_ptr, const uint8_t *data, size_t len, 
            int flags, void *arg) -> ssize_t {
            assert(arg);
            return static_cast<context_fn<T>*>(arg)->send(data, len, flags);
        },
        // genmask_callback
        [](wslay_event_context_ptr, uint8_t *buf, size_t len, 
            void *arg) -> int {
            assert(arg);
            return static_cast<context_fn<T>*>(arg)->genmask(buf, len);
        },
        // on_frame_recv_start_callback
        nullptr,
        // on_frame_recv_chunk_callback
        nullptr,
        // on_frame_recv_end_callback
        nullptr,
        // on_msg_recv_callback
        [](wslay_event_context_ptr ctx, 
            const wslay_event_on_msg_recv_arg *arg, void *user_data) {
            assert(user_data);
            static_cast<context_fn<T>*>(user_data)->on_msg_recv(ctx, arg);
        }
    };
    return std::make_pair(cbs, &fn);
}

// std::function-based callback types
using recv_fun = std::function<ssize_t(uint8_t*, size_t, int)>;
using send_fun = std::function<ssize_t(const uint8_t*, size_t, int)>;
using genmask_fun = std::function<int(uint8_t*, size_t)>;
using on_msg_recv_fun = std::function<void(context_ref, const on_msg_recv_arg&)>;

// Callback bundle for std::function-based usage
struct context_fun final
{
    recv_fun recv_fn_{};
    send_fun send_fn_{};
    genmask_fun genmask_fn_{};
    on_msg_recv_fun on_msg_recv_fn_{};
};

inline auto make_callbacks(context_fun& fn)
{
    auto cbs = wslay_event_callbacks{
        // recv_callback
        [](wslay_event_context_ptr, uint8_t *buf, size_t len, 
            int flags, void *arg) -> ssize_t {
            assert(arg);
            auto& f = static_cast<context_fun*>(arg)->recv_fn_;
            try {
                return f ? f(buf, len, flags) : ssize_t(-1);
            }
            catch (...)
            {   return -1; }
        },
        // send_callback
        [](wslay_event_context_ptr, const uint8_t *data, size_t len, 
            int flags, void *arg) -> ssize_t {
            assert(arg);
            auto& f = static_cast<context_fun*>(arg)->send_fn_;
            try {
                return f ? f(data, len, flags) : ssize_t(-1);
            }
            catch (...)
            {   return -1; }
        },
        // genmask_callback
        [](wslay_event_context_ptr, uint8_t *buf, size_t len, 
            void *arg) -> int {
            assert(arg);
            auto& f = static_cast<context_fun*>(arg)->genmask_fn_;
            try {
                return f ? f(buf, len) : -1;
            }
            catch (...)
            {   return -1; }
        },
        // on_frame_recv_start_callback
        nullptr,
        // on_frame_recv_chunk_callback
        nullptr,
        // on_frame_recv_end_callback
        nullptr,
        // on_msg_recv_callback
        [](wslay_event_context_ptr ctx, 
            const wslay_event_on_msg_recv_arg *arg, void *user_data) {
            assert(user_data);
            auto& f = static_cast<context_fun*>(user_data)->on_msg_recv_fn_;
            try {
                if (f)
                    f(context_ref{ctx}, *arg);
            }
            catch (...)
            {   }
        }
    };
    return std::make_pair(cbs, &fn);
}

// Helper to create client context with member function callbacks
template<class T>
client_context create_client(context_fn<T>& cb)
{
    auto [cbs, arg] = make_callbacks(cb);
    return client_context{&cbs, arg};
}

// Helper to create server context with member function callbacks
template<class T>
server_context create_server(context_fn<T>& cb)
{
    auto [cbs, arg] = make_callbacks(cb);
    return server_context{&cbs, arg};
}

// Helper to create client context with std::function callbacks
inline client_context create_client(context_fun& cb)
{
    auto [cbs, arg] = make_callbacks(cb);
    return client_context{&cbs, arg};
}

// Helper to create server context with std::function callbacks
inline server_context create_server(context_fun& cb)
{
    auto [cbs, arg] = make_callbacks(cb);
    return server_context{&cbs, arg};
}

// Basic context wrapper
template<class A>
class basic_context final
{
    using this_type = basic_context<A>;

public:
    using handle_type = context_ptr;

private:
    struct free_wslay_context
    {
        void operator()(handle_type ptr) noexcept
        {
            A::free(ptr);
        }
    };

    std::unique_ptr<wslay_event_context, 
        free_wslay_context> ctx_{};

    auto assert_handle() const noexcept
    {
        auto h = handle();
        assert(h);
        return h;
    }

public:
    basic_context() = default;

    // Constructor from raw pointer (only for ref types)
    explicit basic_context(context_ptr ptr) noexcept
        : ctx_{ptr}
    {
        static_assert(std::is_same<this_type, context_ref>::value);
        assert(ptr);
    }

    ~basic_context() = default;

    // Create owning context with callbacks
    template<class ... Args>
    explicit basic_context(Args&&... args) noexcept
        : ctx_{A::allocate(std::forward<Args>(args)...)}
    {
        static_assert(!std::is_same<this_type, context_ref>::value);
        assert(handle());
    }

    // Copy only for ref
    basic_context(const basic_context& other) noexcept
        : ctx_{other.handle()}
    {
        static_assert(std::is_same<this_type, context_ref>::value);
    }

    basic_context& operator=(const basic_context& other) noexcept
    {
        static_assert(std::is_same<this_type, context_ref>::value);
        ctx_.reset(other.handle());
        return *this;
    }

    basic_context(basic_context&& that) noexcept
    {
        std::swap(ctx_, that.ctx_);
    }

    basic_context& operator=(basic_context&& that) noexcept
    {
        std::swap(ctx_, that.ctx_);
        return *this;
    }

    auto handle() const noexcept
    {
        return ctx_.get();
    }

    operator context_ptr() const noexcept
    {
        return handle();
    }

    explicit operator context_ref() const noexcept
    {
        return ref();
    }

    context_ref ref() const noexcept
    {
        return context_ref(handle());
    }

    operator bool() const noexcept
    {
        return nullptr != handle();
    }

    void close()
    {
        ctx_.reset();
    }

    auto release() noexcept
    {
        static_assert(!std::is_same<this_type, context_ref>::value);
        return ctx_.release();
    }

    // --- recv/send ---

    // Receives messages from peer
    int recv()
    {
        return wslay_event_recv(assert_handle());
    }

    // Sends queued messages to peer
    int send()
    {
        return wslay_event_send(assert_handle());
    }

    // Write queued messages to buffer
    ssize_t write(uint8_t *buf, size_t buflen)
    {
        return wslay_event_write(assert_handle(), buf, buflen);
    }

    // --- queue messages ---

    // Queue a message for sending
    void queue_msg(const event_msg& msg)
    {
        e4pp::detail::check_result("wslay_event_queue_msg",
            wslay_event_queue_msg(assert_handle(), &msg));
    }

    void queue_msg(uint8_t op, const uint8_t *data, size_t len)
    {
        auto msg = event_msg{op, data, len};
        queue_msg(msg);
    }

    // Queue text message
    void queue_text(const char *data, size_t len)
    {
        queue_msg(WSLAY_TEXT_FRAME, 
            reinterpret_cast<const uint8_t*>(data), len);
    }

    void queue_text(std::string_view text)
    {
        queue_text(text.data(), text.size());
    }

    // Queue binary message
    void queue_binary(const uint8_t *data, size_t len)
    {
        queue_msg(WSLAY_BINARY_FRAME, data, len);
    }

    void queue_binary(const void *data, size_t len)
    {
        queue_binary(static_cast<const uint8_t*>(data), len);
    }

    // Queue a message with extended options (reserved bits)
    void queue_msg_ex(const event_msg& msg, uint8_t rsv)
    {
        e4pp::detail::check_result("wslay_event_queue_msg_ex",
            wslay_event_queue_msg_ex(assert_handle(), &msg, rsv));
    }

    // Queue close frame
    void queue_close(uint16_t code  = WSLAY_CODE_NORMAL_CLOSURE,
        const uint8_t *reason = nullptr, size_t reason_length = 0)
    {
        e4pp::detail::check_result("wslay_event_queue_close",
            wslay_event_queue_close(assert_handle(), 
                code, reason, reason_length));
    }

    void queue_close(uint16_t code, std::string_view reason)
    {
        queue_close(code, reinterpret_cast<const uint8_t*>(reason.data()), 
            reason.size());
    }

    // --- state queries ---

    bool want_read() const noexcept
    {
        return wslay_event_want_read(assert_handle()) != 0;
    }

    bool want_write() const noexcept
    {
        return wslay_event_want_write(assert_handle()) != 0;
    }

    bool close_received() const noexcept
    {
        return wslay_event_get_close_received(assert_handle()) != 0;
    }

    bool close_sent() const noexcept
    {
        return wslay_event_get_close_sent(assert_handle()) != 0;
    }

    uint16_t status_code_received() const noexcept
    {
        return wslay_event_get_status_code_received(assert_handle());
    }

    uint16_t status_code_sent() const noexcept
    {
        return wslay_event_get_status_code_sent(assert_handle());
    }

    bool read_enabled() const noexcept
    {
        return wslay_event_get_read_enabled(assert_handle()) != 0;
    }

    bool write_enabled() const noexcept
    {
        return wslay_event_get_write_enabled(assert_handle()) != 0;
    }

    size_t queued_msg_count() const noexcept
    {
        return wslay_event_get_queued_msg_count(assert_handle());
    }

    size_t queued_msg_length() const noexcept
    {
        return wslay_event_get_queued_msg_length(assert_handle());
    }

    // --- shutdown ---

    void shutdown_read() noexcept
    {
        wslay_event_shutdown_read(assert_handle());
    }

    void shutdown_write() noexcept
    {
        wslay_event_shutdown_write(assert_handle());
    }

    // --- config ---

    void set_allowed_rsv_bits(uint8_t rsv) noexcept
    {
        wslay_event_config_set_allowed_rsv_bits(assert_handle(), rsv);
    }

    void set_no_buffering(int val) noexcept
    {
        wslay_event_config_set_no_buffering(assert_handle(), val);
    }

    void set_max_recv_msg_length(uint64_t val) noexcept
    {
        wslay_event_config_set_max_recv_msg_length(assert_handle(), val);
    }

    void set_callbacks(const wslay_event_callbacks& cbs) noexcept
    {
        wslay_event_config_set_callbacks(assert_handle(), &cbs);
    }

    // --- error ---

    void set_error(int val) noexcept
    {
        wslay_event_set_error(assert_handle(), val);
    }
};

} // namespace wslay
} // namespace e4pp
