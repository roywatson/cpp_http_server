// The kqueue backend of http::Poller, for macOS and the BSDs.

#include "http/poller.hpp"
#include "last_error.hpp"

#include <sys/event.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <climits>
#include <ctime>
#include <system_error>
#include <unistd.h>

namespace http {

namespace {

/// One change to a kqueue registration. Wraps the EV_SET macro.
[[nodiscard]] struct kevent make_change(int fd, short filter, unsigned short flags,
                                        void* udata) noexcept {
    struct kevent change{};
    EV_SET(&change, fd, filter, flags, 0, 0, udata);
    return change;
}

// kqueue watches reading and writing as two separate filters, each switched
// on or off. EV_ADD creates a filter or updates an existing one, so the same
// change list serves both add() and modify().
void apply(int kq, int fd, Interest interest, std::uint64_t token) {
    // udata is a pointer-sized field; the token travels in it as an integer.
    static_assert(sizeof(void*) >= sizeof(std::uint64_t), "kqueue udata must hold a token");
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast,performance-no-int-to-ptr)
    auto* const udata = reinterpret_cast<void*>(token);

    const auto flags = [&](Interest bit) -> unsigned short {
        return EV_ADD | (has(interest, bit) ? EV_ENABLE : EV_DISABLE);
    };
    const std::array changes{
        make_change(fd, EVFILT_READ, flags(Interest::Read), udata),
        make_change(fd, EVFILT_WRITE, flags(Interest::Write), udata),
    };
    if (::kevent(kq, changes.data(), static_cast<int>(changes.size()), nullptr, 0, nullptr) != 0) {
        throw std::system_error(detail::last_error(), "kevent");
    }
}

} // namespace

Poller::Poller()
    : fd_{::kqueue()} {
    if (fd_ < 0) {
        throw std::system_error(detail::last_error(), "kqueue");
    }
}

Poller::~Poller() {
    static_cast<void>(::close(fd_));
}

void Poller::add(int fd, Interest interest, std::uint64_t token) {
    apply(fd_, fd, interest, token);
}

void Poller::add_shared(int fd, std::uint64_t token) {
    // kqueue has no counterpart of EPOLLEXCLUSIVE: every kqueue watching `fd`
    // is woken.
    apply(fd_, fd, Interest::Read, token);
}

void Poller::modify(int fd, Interest interest, std::uint64_t token) {
    apply(fd_, fd, interest, token);
}

void Poller::remove(int fd) noexcept {
    const std::array changes{
        make_change(fd, EVFILT_READ, EV_DELETE, nullptr),
        make_change(fd, EVFILT_WRITE, EV_DELETE, nullptr),
    };
    // Errors only mean a filter was already gone (closing a descriptor
    // removes its filters too).
    static_cast<void>(
        ::kevent(fd_, changes.data(), static_cast<int>(changes.size()), nullptr, 0, nullptr));
}

std::size_t Poller::wait(std::span<PollEvent> events,
                         std::optional<std::chrono::milliseconds> timeout) {
    if (events.empty()) {
        return 0;
    }
    native_events_.resize(std::min<std::size_t>(events.size(), INT_MAX));

    timespec ts{};
    if (timeout) {
        const auto ms = std::max<std::chrono::milliseconds::rep>(timeout->count(), 0);
        ts.tv_sec = static_cast<time_t>(ms / 1000);
        ts.tv_nsec = static_cast<long>((ms % 1000) * 1'000'000);
    }

    const int n = ::kevent(fd_, nullptr, 0, native_events_.data(),
                           static_cast<int>(native_events_.size()), timeout ? &ts : nullptr);
    if (n < 0) {
        if (errno == EINTR) {
            return 0;
        }
        throw std::system_error(detail::last_error(), "kevent");
    }

    const auto count = static_cast<std::size_t>(n);
    for (std::size_t i = 0; i < count; ++i) {
        const struct kevent& native = native_events_[i];
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): see apply()
        const auto token = reinterpret_cast<std::uintptr_t>(native.udata);
        const bool failed = (native.flags & EV_ERROR) != 0;
        events[i] = PollEvent{
            .token = token,
            .readable = native.filter == EVFILT_READ,
            .writable = native.filter == EVFILT_WRITE,
            .hangup = (native.flags & EV_EOF) != 0 || failed,
        };
    }
    return count;
}

} // namespace http
