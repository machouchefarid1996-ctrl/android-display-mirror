#include "uinput_gamepad_client.h"
#include "uinput_gamepad_proto.h"
#include "logging.h"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

namespace sunshine_callbacks {
    void callJavaStartUinputHelper(const std::string &socketPath);
    void callJavaStopUinputHelper();
}

namespace uinput_gamepad_client {

namespace {

std::atomic<bool> g_enabled {false};
std::atomic<bool> g_stopping {false};
std::atomic<int> g_client_fd {-1};

std::mutex g_lifecycle_mutex;
std::mutex g_send_mutex;

std::string g_socket_path;
int g_server_fd = -1;
std::thread g_accept_thread;
std::atomic<uint16_t> g_allocated_mask {0};

bool send_packet_locked(const uinput_gamepad::Packet &pkt) {
    int fd = g_client_fd.load(std::memory_order_acquire);
    if (fd < 0) {
        return false;
    }

    const auto *buf = reinterpret_cast<const uint8_t *>(&pkt);
    size_t remaining = sizeof(pkt);
    while (remaining > 0) {
        ssize_t n = send(fd, buf, remaining, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0) {
            buf += n;
            remaining -= static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                BOOST_LOG(warning) << "uinput helper socket write failed: " << std::strerror(errno);
                int expected = fd;
                if (g_client_fd.compare_exchange_strong(expected, -1, std::memory_order_acq_rel)) {
                    close(fd);
                }
            }
            return false;
        }
    }
    return true;
}

bool send_packet(const uinput_gamepad::Packet &pkt) {
    std::lock_guard<std::mutex> lock(g_send_mutex);
    return send_packet_locked(pkt);
}

void accept_loop(int server_fd) {
    while (!g_stopping.load(std::memory_order_acquire)) {
        int cfd = accept(server_fd, nullptr, nullptr);
        if (cfd < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }

        BOOST_LOG(info) << "uinput root helper connected";

        {
            std::lock_guard<std::mutex> send_lock(g_send_mutex);
            int prev = g_client_fd.exchange(cfd, std::memory_order_acq_rel);
            if (prev >= 0) {
                close(prev);
            }

            uint16_t mask = g_allocated_mask.load(std::memory_order_acquire);
            for (uint8_t i = 0; i < uinput_gamepad::MAX_CONTROLLERS; ++i) {
                if (mask & (1u << i)) {
                    uinput_gamepad::Packet pkt {};
                    pkt.magic = uinput_gamepad::PROTO_MAGIC;
                    pkt.cmd = uinput_gamepad::CMD_ALLOC;
                    pkt.controller = i;
                    send_packet_locked(pkt);
                }
            }
        }
    }
}

void stop_locked() {
    g_stopping.store(true, std::memory_order_release);

    {
        std::lock_guard<std::mutex> send_lock(g_send_mutex);
        int cfd = g_client_fd.load(std::memory_order_acquire);
        if (cfd >= 0) {
            uinput_gamepad::Packet pkt {};
            pkt.magic = uinput_gamepad::PROTO_MAGIC;
            pkt.cmd = uinput_gamepad::CMD_SHUTDOWN;
            send_packet_locked(pkt);
            if (g_client_fd.exchange(-1, std::memory_order_acq_rel) == cfd) {
                close(cfd);
            }
        }
    }

    if (g_server_fd >= 0) {
        ::shutdown(g_server_fd, SHUT_RDWR);
        close(g_server_fd);
        g_server_fd = -1;
    }

    if (g_accept_thread.joinable()) {
        g_accept_thread.join();
    }

    if (!g_socket_path.empty()) {
        unlink(g_socket_path.c_str());
    }

    g_allocated_mask.store(0, std::memory_order_release);
}

} // namespace

void set_enabled(bool enabled) {
    bool prev = g_enabled.exchange(enabled, std::memory_order_acq_rel);
    if (prev && !enabled) {
        shutdown();
    }
}

bool is_enabled() {
    return g_enabled.load(std::memory_order_acquire);
}

bool is_connected() {
    return g_client_fd.load(std::memory_order_acquire) >= 0;
}

void set_socket_path(const std::string &path) {
    std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
    g_socket_path = path;
}

void ensure_started() {
    if (!g_enabled.load(std::memory_order_acquire)) {
        return;
    }

    std::string path_to_launch;
    {
        std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
        if (g_server_fd >= 0) {
            return;
        }
        if (g_socket_path.empty()) {
            BOOST_LOG(error) << "uinput socket path not configured";
            return;
        }

        unlink(g_socket_path.c_str());

        int sfd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (sfd < 0) {
            BOOST_LOG(error) << "Failed to create uinput UNIX socket: " << std::strerror(errno);
            return;
        }

        struct sockaddr_un addr {};
        addr.sun_family = AF_UNIX;
        if (g_socket_path.size() >= sizeof(addr.sun_path)) {
            BOOST_LOG(error) << "uinput socket path too long: " << g_socket_path;
            close(sfd);
            return;
        }
        std::strncpy(addr.sun_path, g_socket_path.c_str(), sizeof(addr.sun_path) - 1);

        if (bind(sfd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) < 0) {
            BOOST_LOG(error) << "Failed to bind uinput socket " << g_socket_path << ": " << std::strerror(errno);
            close(sfd);
            return;
        }

        chmod(g_socket_path.c_str(), 0666);

        if (listen(sfd, 2) < 0) {
            BOOST_LOG(error) << "Failed to listen on uinput socket: " << std::strerror(errno);
            close(sfd);
            unlink(g_socket_path.c_str());
            return;
        }

        g_stopping.store(false, std::memory_order_release);
        g_server_fd = sfd;
        g_accept_thread = std::thread(accept_loop, sfd);
        path_to_launch = g_socket_path;
    }

    sunshine_callbacks::callJavaStartUinputHelper(path_to_launch);
}

void shutdown() {
    {
        std::lock_guard<std::mutex> lock(g_lifecycle_mutex);
        stop_locked();
    }
    sunshine_callbacks::callJavaStopUinputHelper();
}

int alloc_gamepad(int nr) {
    if (!g_enabled.load(std::memory_order_acquire)) {
        return 0;
    }
    if (nr < 0 || nr >= uinput_gamepad::MAX_CONTROLLERS) {
        return -1;
    }

    ensure_started();

    g_allocated_mask.fetch_or(static_cast<uint16_t>(1u << nr), std::memory_order_acq_rel);

    uinput_gamepad::Packet pkt {};
    pkt.magic = uinput_gamepad::PROTO_MAGIC;
    pkt.cmd = uinput_gamepad::CMD_ALLOC;
    pkt.controller = static_cast<uint8_t>(nr);
    send_packet(pkt);
    return 0;
}

void free_gamepad(int nr) {
    if (nr < 0 || nr >= uinput_gamepad::MAX_CONTROLLERS) {
        return;
    }

    g_allocated_mask.fetch_and(static_cast<uint16_t>(~(1u << nr)), std::memory_order_acq_rel);

    if (!g_enabled.load(std::memory_order_acquire)) {
        return;
    }

    uinput_gamepad::Packet pkt {};
    pkt.magic = uinput_gamepad::PROTO_MAGIC;
    pkt.cmd = uinput_gamepad::CMD_FREE;
    pkt.controller = static_cast<uint8_t>(nr);
    send_packet(pkt);
}

void gamepad_update(int nr, const platf::gamepad_state_t &state) {
    if (!g_enabled.load(std::memory_order_acquire)) {
        return;
    }
    if (nr < 0 || nr >= uinput_gamepad::MAX_CONTROLLERS) {
        return;
    }

    uinput_gamepad::Packet pkt {};
    pkt.magic = uinput_gamepad::PROTO_MAGIC;
    pkt.cmd = uinput_gamepad::CMD_UPDATE;
    pkt.controller = static_cast<uint8_t>(nr);
    pkt.buttonFlags = state.buttonFlags;
    pkt.lt = state.lt;
    pkt.rt = state.rt;
    pkt.lsX = state.lsX;
    pkt.lsY = state.lsY;
    pkt.rsX = state.rsX;
    pkt.rsY = state.rsY;
    send_packet(pkt);
}

} // namespace uinput_gamepad_client
