#pragma once

#include "e4pp/buffer.hpp"
#include "e4pp/dns.hpp"
#include "e4pp/queue.hpp"
#include <event2/bufferevent.h>
#include <cassert>
#include <string>
#include <mutex>
#include <utility>
#include <type_traits>

namespace e4pp {

using bufferevent_ptr = bufferevent*;

using bev_flag = detail::ev_mask_flag<bufferevent, BEV_OPT_CLOSE_ON_FREE|
    BEV_OPT_THREADSAFE|BEV_OPT_DEFER_CALLBACKS|BEV_OPT_UNLOCK_CALLBACKS>;

constexpr detail::ev_flag_tag<bufferevent, BEV_OPT_CLOSE_ON_FREE>
    bev_close_on_free{};
constexpr detail::ev_flag_tag<bufferevent, BEV_OPT_THREADSAFE>
    bev_threadsafe{};
constexpr detail::ev_flag_tag<bufferevent, BEV_OPT_DEFER_CALLBACKS>
    bev_defer_callbacks{};
constexpr detail::ev_flag_tag<bufferevent, BEV_OPT_UNLOCK_CALLBACKS>
    bev_unlock_callbacks{};

namespace detail {

struct bev_ref_traits final
{
    static constexpr bufferevent_ptr allocate() noexcept
    {
        return nullptr;
    }

    static constexpr void free(bufferevent_ptr) noexcept
    {   }
};

struct bev_traits final
{
    static constexpr bufferevent_ptr allocate() noexcept
    {
        return nullptr;
    }

    static void free(bufferevent_ptr ptr) noexcept
    {
        if (ptr)
            bufferevent_free(ptr);
    }
};

} // namespace detail

template<class A>
class basic_bev;

using bev_ref = basic_bev<detail::bev_ref_traits>;
using bev = basic_bev<detail::bev_traits>;

template<class A>
class basic_bev
{
    using this_type = basic_bev<A>;

private:
    bufferevent_ptr handle_{A::allocate()};

protected:
    auto assert_handle() const noexcept
    {
        auto h = handle();
        assert(h);
        return h;
    }

public:
    auto handle() const noexcept
    {
        return handle_;
    }

    operator bufferevent_ptr() const noexcept
    {
        return handle();
    }

    explicit operator bool() const noexcept
    {
        return handle_ != nullptr;
    }

    explicit operator bev_ref() const noexcept
    {
        return ref();
    }

    bev_ref ref() const noexcept
    {
        return bev_ref(handle());
    }

    // --- Construction / Destruction ---

    basic_bev() = default;

    ~basic_bev() noexcept
    {
        A::free(handle_);
    }

    // Copy — only for ref type
    basic_bev(const basic_bev& other) noexcept
        : handle_{other.handle()}
    {
        static_assert(std::is_same_v<this_type, bev_ref>);
    }

    basic_bev& operator=(const basic_bev& other) noexcept
    {
        static_assert(std::is_same_v<this_type, bev_ref>);
        handle_ = other.handle();
        return *this;
    }

    // Move
    basic_bev(basic_bev&& that) noexcept
    {
        std::swap(handle_, that.handle_);
    }

    basic_bev& operator=(basic_bev&& that) noexcept
    {
        std::swap(handle_, that.handle_);
        return *this;
    }

    // Construct ref from raw pointer (only for ref type)
    explicit basic_bev(bufferevent_ptr ptr) noexcept
        : handle_{ptr}
    {
        static_assert(std::is_same_v<this_type, bev_ref>);
        assert(ptr);
    }

    // --- WTL-style Attach / Release ---

    // Attach: take ownership of ptr (owning type frees old handle first)
    void attach(bufferevent_ptr ptr) noexcept
    {
        A::free(handle_);
        handle_ = ptr;
    }

    // Release: give up ownership, return raw pointer (only for owning type)
    auto release() noexcept
    {
        static_assert(!std::is_same_v<this_type, bev_ref>);
        return std::exchange(handle_, A::allocate());
    }

    // Reset to empty (owning type frees the handle)
    void reset() noexcept
    {
        A::free(handle_);
        handle_ = A::allocate();
    }

    // --- Buffer access ---

    auto output_handle() const noexcept
    {
        return bufferevent_get_output(assert_handle());
    }

    auto input_handle() const noexcept
    {
        return bufferevent_get_input(assert_handle());
    }

    auto input() const noexcept
    {
        return buffer_ref(input_handle());
    }

    auto output() const noexcept
    {
        return buffer_ref(output_handle());
    }

    auto input_buffer() const noexcept
    {
        return buffer_ref{detail::check_pointer("bufferevent_get_input",
            bufferevent_get_input(assert_handle()))};
    }

    auto output_buffer() const noexcept
    {
        return buffer_ref{detail::check_pointer("bufferevent_get_output",
            bufferevent_get_output(assert_handle()))};
    }

    // --- Queue ---

    auto queue_handle() const noexcept
    {
        return bufferevent_get_base(assert_handle());
    }

    auto queue() const noexcept
    {
        return queue_handle();
    }

    // --- Socket ---

    evutil_socket_t get_fd() const noexcept
    {
        return bufferevent_getfd(assert_handle());
    }

    auto get_dns_error() const noexcept
    {
        return bufferevent_socket_get_dns_error(assert_handle());
    }

    // --- Enable / Disable ---

    void enable(short event)
    {
        detail::check_result("bufferevent_enable",
            bufferevent_enable(assert_handle(), event));
    }

    void disable(short event)
    {
        detail::check_result("bufferevent_disable",
            bufferevent_disable(assert_handle(), event));
    }

    // --- Watermarks ---

    void set_watermark(short events, std::size_t lowmark,
                       std::size_t highmark) noexcept
    {
        bufferevent_setwatermark(assert_handle(), events, lowmark, highmark);
    }

    ev_ssize_t get_max_to_read() const noexcept
    {
        return bufferevent_get_max_to_read(assert_handle());
    }

    ev_ssize_t get_max_to_write() const noexcept
    {
        return bufferevent_get_max_to_write(assert_handle());
    }

    // --- Locking ---

    void lock() noexcept
    {
        bufferevent_lock(assert_handle());
    }

    void unlock() noexcept
    {
        bufferevent_unlock(assert_handle());
    }

    template<typename F>
    void sync(F fn)
    {
        std::lock_guard<basic_bev> l(*this);
        fn(*this);
    }

    // --- I/O ---

    void write(const void *data, std::size_t size)
    {
        detail::check_result("bufferevent_write",
            bufferevent_write(assert_handle(), data, size));
    }

    void write(std::string_view text)
    {
        write(text.data(), text.size());
    }

    template<class Ref>
    void write(basic_buffer<Ref> buf)
    {
        detail::check_result("bufferevent_write_buffer",
            bufferevent_write_buffer(assert_handle(), buf));
    }

    auto read()
    {
        buffer result;
        detail::check_result("bufferevent_read_buffer",
            bufferevent_read_buffer(assert_handle(), result));
        return result;
    }

    // --- Configuration ---

    // Assign a bufferevent to a specific event_base.
    // NOTE: only socket bufferevents support this.
    void set(queue_handle_type queue)
    {
        assert(queue);
        detail::check_result("bufferevent_base_set",
            bufferevent_base_set(queue, assert_handle()));
    }

    void set(evutil_socket_t fd)
    {
        detail::check_result("bufferevent_setfd",
            bufferevent_setfd(assert_handle(), fd));
    }

    void set_cb(bufferevent_data_cb rdfn, bufferevent_data_cb wrfn,
        bufferevent_event_cb evfn, void *arg) noexcept
    {
        bufferevent_setcb(assert_handle(), rdfn, wrfn, evfn, arg);
    }

    void set_timeout(timeval *timeout_read, timeval *timeout_write)
    {
        bufferevent_set_timeouts(assert_handle(), timeout_read, timeout_write);
    }

    // --- Swap ---

    void swap(basic_bev& other) noexcept
    {
        std::swap(handle_, other.handle_);
    }
};

} // namespace e4pp