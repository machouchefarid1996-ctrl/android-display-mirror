#include "uinput_gamepad_proto.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {

volatile sig_atomic_t g_running = 1;

void handle_signal(int) {
    g_running = 0;
}

constexpr uint8_t TRIGGER_DIGITAL_THRESHOLD = 32;

inline int32_t invert_stick_y(int16_t y) {
    int32_t inv = -static_cast<int32_t>(y);
    return std::clamp(inv, -32768, 32767);
}

struct VirtualGamepad {
    int fd = -1;

    bool create(uint8_t index) {
        if (fd >= 0) {
            return true;
        }

        int ufd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
        if (ufd < 0) {
            std::fprintf(stderr, "ERROR: Failed to open /dev/uinput: %s (errno=%d)\n",
                         std::strerror(errno), errno);
            std::fflush(stderr);
            return false;
        }

        auto fail = [&]() -> bool {
            std::fprintf(stderr, "ERROR: Failed to configure /dev/uinput device: %s (errno=%d)\n",
                         std::strerror(errno), errno);
            std::fflush(stderr);
            close(ufd);
            return false;
        };

        if (ioctl(ufd, UI_SET_EVBIT, EV_KEY) < 0) return fail();
        if (ioctl(ufd, UI_SET_EVBIT, EV_ABS) < 0) return fail();
        if (ioctl(ufd, UI_SET_EVBIT, EV_SYN) < 0) return fail();

        constexpr int keys[] = {
            BTN_SOUTH,
            BTN_EAST,
            BTN_NORTH,
            BTN_WEST,
            BTN_TL,
            BTN_TR,
            BTN_TL2,
            BTN_TR2,
            BTN_SELECT,
            BTN_START,
            BTN_MODE,
            BTN_THUMBL,
            BTN_THUMBR,
        };
        for (int key : keys) {
            if (ioctl(ufd, UI_SET_KEYBIT, key) < 0) return fail();
        }

        constexpr int axes[] = {
            ABS_X,
            ABS_Y,
            ABS_RX,
            ABS_RY,
            ABS_Z,
            ABS_RZ,
            ABS_HAT0X,
            ABS_HAT0Y,
        };
        for (int axis : axes) {
            if (ioctl(ufd, UI_SET_ABSBIT, axis) < 0) return fail();
        }

        // Use uinput_user_dev for broadest Android kernel compatibility (3.x through 6.x).
        struct uinput_user_dev uidev {};
        std::snprintf(uidev.name, sizeof(uidev.name), "Sunshine Virtual Gamepad %u",
                      static_cast<unsigned>(index + 1));
        uidev.id.bustype = BUS_USB;
        uidev.id.vendor = 0x045e;  // Microsoft
        uidev.id.product = 0x028e; // Xbox 360 Controller (built-in Android .kl mapping)
        uidev.id.version = 0x0110;

        auto set_abs = [&](int code, int32_t min_val, int32_t max_val, int32_t fuzz, int32_t flat) {
            uidev.absmin[code] = min_val;
            uidev.absmax[code] = max_val;
            uidev.absfuzz[code] = fuzz;
            uidev.absflat[code] = flat;
        };

        set_abs(ABS_X, -32768, 32767, 16, 128);
        set_abs(ABS_Y, -32768, 32767, 16, 128);
        set_abs(ABS_RX, -32768, 32767, 16, 128);
        set_abs(ABS_RY, -32768, 32767, 16, 128);
        set_abs(ABS_Z, 0, 255, 0, 0);
        set_abs(ABS_RZ, 0, 255, 0, 0);
        set_abs(ABS_HAT0X, -1, 1, 0, 0);
        set_abs(ABS_HAT0Y, -1, 1, 0, 0);

        if (write(ufd, &uidev, sizeof(uidev)) != static_cast<ssize_t>(sizeof(uidev))) {
            return fail();
        }
        if (ioctl(ufd, UI_DEV_CREATE) < 0) {
            return fail();
        }

        fd = ufd;
        return true;
    }

    void update(const uinput_gamepad::Packet &pkt) {
        if (fd < 0) {
            return;
        }

        struct input_event events[24];
        size_t count = 0;

        auto emit = [&](uint16_t type, uint16_t code, int32_t value) {
            events[count].time.tv_sec = 0;
            events[count].time.tv_usec = 0;
            events[count].type = type;
            events[count].code = code;
            events[count].value = value;
            ++count;
        };

        const uint32_t bf = pkt.buttonFlags;

        // Face & shoulder buttons
        emit(EV_KEY, BTN_SOUTH, (bf & uinput_gamepad::BTN_FLAG_A) ? 1 : 0);
        emit(EV_KEY, BTN_EAST, (bf & uinput_gamepad::BTN_FLAG_B) ? 1 : 0);
        emit(EV_KEY, BTN_NORTH, (bf & uinput_gamepad::BTN_FLAG_X) ? 1 : 0);
        emit(EV_KEY, BTN_WEST, (bf & uinput_gamepad::BTN_FLAG_Y) ? 1 : 0);
        emit(EV_KEY, BTN_TL, (bf & uinput_gamepad::BTN_FLAG_LEFT_BUTTON) ? 1 : 0);
        emit(EV_KEY, BTN_TR, (bf & uinput_gamepad::BTN_FLAG_RIGHT_BUTTON) ? 1 : 0);
        emit(EV_KEY, BTN_TL2, pkt.lt >= TRIGGER_DIGITAL_THRESHOLD ? 1 : 0);
        emit(EV_KEY, BTN_TR2, pkt.rt >= TRIGGER_DIGITAL_THRESHOLD ? 1 : 0);
        emit(EV_KEY, BTN_SELECT, (bf & uinput_gamepad::BTN_FLAG_BACK) ? 1 : 0);
        emit(EV_KEY, BTN_START, (bf & uinput_gamepad::BTN_FLAG_START) ? 1 : 0);
        emit(EV_KEY, BTN_MODE, (bf & uinput_gamepad::BTN_FLAG_HOME) ? 1 : 0);
        emit(EV_KEY, BTN_THUMBL, (bf & uinput_gamepad::BTN_FLAG_LEFT_STICK) ? 1 : 0);
        emit(EV_KEY, BTN_THUMBR, (bf & uinput_gamepad::BTN_FLAG_RIGHT_STICK) ? 1 : 0);

        // D-Pad hat axes (-1..1)
        const int32_t hat_x = ((bf & uinput_gamepad::BTN_FLAG_DPAD_RIGHT) ? 1 : 0) -
                              ((bf & uinput_gamepad::BTN_FLAG_DPAD_LEFT) ? 1 : 0);
        const int32_t hat_y = ((bf & uinput_gamepad::BTN_FLAG_DPAD_DOWN) ? 1 : 0) -
                              ((bf & uinput_gamepad::BTN_FLAG_DPAD_UP) ? 1 : 0);
        emit(EV_ABS, ABS_HAT0X, hat_x);
        emit(EV_ABS, ABS_HAT0Y, hat_y);

        // Analog sticks (invert Y from Moonlight positive-up to evdev positive-down)
        emit(EV_ABS, ABS_X, static_cast<int32_t>(pkt.lsX));
        emit(EV_ABS, ABS_Y, invert_stick_y(pkt.lsY));
        emit(EV_ABS, ABS_RX, static_cast<int32_t>(pkt.rsX));
        emit(EV_ABS, ABS_RY, invert_stick_y(pkt.rsY));

        // Analog triggers (0..255)
        emit(EV_ABS, ABS_Z, static_cast<int32_t>(pkt.lt));
        emit(EV_ABS, ABS_RZ, static_cast<int32_t>(pkt.rt));

        // Commit state report
        emit(EV_SYN, SYN_REPORT, 0);

        const auto bytes = static_cast<ssize_t>(count * sizeof(struct input_event));
        (void) write(fd, events, bytes);
    }

    void destroy() {
        if (fd >= 0) {
            ioctl(fd, UI_DEV_DESTROY);
            close(fd);
            fd = -1;
        }
    }
};

struct VirtualMouse {
    int fd = -1;

    bool create() {
        if (fd >= 0) {
            return true;
        }

        int ufd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
        if (ufd < 0) {
            std::fprintf(stderr, "ERROR: Failed to open /dev/uinput for mouse: %s (errno=%d)\n",
                         std::strerror(errno), errno);
            std::fflush(stderr);
            return false;
        }

        auto fail = [&]() -> bool {
            std::fprintf(stderr, "ERROR: Failed to configure /dev/uinput mouse: %s (errno=%d)\n",
                         std::strerror(errno), errno);
            std::fflush(stderr);
            close(ufd);
            return false;
        };

        if (ioctl(ufd, UI_SET_EVBIT, EV_KEY) < 0) return fail();
        if (ioctl(ufd, UI_SET_EVBIT, EV_REL) < 0) return fail();
        if (ioctl(ufd, UI_SET_EVBIT, EV_SYN) < 0) return fail();

        if (ioctl(ufd, UI_SET_KEYBIT, BTN_LEFT) < 0) return fail();
        if (ioctl(ufd, UI_SET_KEYBIT, BTN_RIGHT) < 0) return fail();
        if (ioctl(ufd, UI_SET_KEYBIT, BTN_MIDDLE) < 0) return fail();

        if (ioctl(ufd, UI_SET_RELBIT, REL_X) < 0) return fail();
        if (ioctl(ufd, UI_SET_RELBIT, REL_Y) < 0) return fail();

        struct uinput_user_dev uidev {};
        std::snprintf(uidev.name, sizeof(uidev.name), "Sunshine Virtual Gyro Mouse");
        uidev.id.bustype = BUS_USB;
        uidev.id.vendor = 0x046d;  // Logitech
        uidev.id.product = 0xc077; // Standard USB Optical Mouse
        uidev.id.version = 0x0111;

        if (write(ufd, &uidev, sizeof(uidev)) != static_cast<ssize_t>(sizeof(uidev))) {
            return fail();
        }
        if (ioctl(ufd, UI_DEV_CREATE) < 0) {
            return fail();
        }

        fd = ufd;
        return true;
    }

    void move_rel(int16_t dx, int16_t dy) {
        if (fd < 0 && !create()) {
            return;
        }
        struct input_event events[3];
        size_t count = 0;

        auto emit = [&](uint16_t type, uint16_t code, int32_t value) {
            events[count].time.tv_sec = 0;
            events[count].time.tv_usec = 0;
            events[count].type = type;
            events[count].code = code;
            events[count].value = value;
            ++count;
        };

        if (dx != 0) emit(EV_REL, REL_X, dx);
        if (dy != 0) emit(EV_REL, REL_Y, dy);
        if (count == 0) return;
        emit(EV_SYN, SYN_REPORT, 0);

        (void) write(fd, events, static_cast<ssize_t>(count * sizeof(struct input_event)));
    }

    void destroy() {
        if (fd >= 0) {
            ioctl(fd, UI_DEV_DESTROY);
            close(fd);
            fd = -1;
        }
    }
};

bool read_exact(int fd, void *buf, size_t len) {
    auto *p = static_cast<uint8_t *>(buf);
    size_t remaining = len;
    while (remaining > 0 && g_running) {
        ssize_t n = read(fd, p, remaining);
        if (n > 0) {
            p += n;
            remaining -= static_cast<size_t>(n);
        } else if (n == 0) {
            return false; // EOF
        } else {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
    }
    return remaining == 0;
}

int connect_unix_socket(const char *socket_path) {
    int sock = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sock < 0) {
        std::fprintf(stderr, "ERROR: socket(AF_UNIX) failed: %s\n", std::strerror(errno));
        std::fflush(stderr);
        return -1;
    }

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    if (std::strlen(socket_path) >= sizeof(addr.sun_path)) {
        std::fprintf(stderr, "ERROR: Socket path too long: %s\n", socket_path);
        std::fflush(stderr);
        close(sock);
        return -1;
    }
    std::strncpy(addr.sun_path, socket_path, sizeof(addr.sun_path) - 1);

    // Retry briefly in case server socket is still binding
    for (int attempt = 0; attempt < 40 && g_running; ++attempt) {
        if (connect(sock, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0) {
            return sock;
        }
        usleep(25000); // 25 ms
    }

    std::fprintf(stderr, "ERROR: Failed to connect to %s: %s (errno=%d)\n",
                 socket_path, std::strerror(errno), errno);
    std::fflush(stderr);
    close(sock);
    return -1;
}

} // namespace

int main(int argc, char **argv) {
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    std::signal(SIGHUP, handle_signal);
    std::signal(SIGPIPE, SIG_IGN);

    // Verify /dev/uinput can be opened immediately so failures report fast.
    int probe_fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (probe_fd < 0) {
        std::fprintf(stderr, "ERROR: Cannot open /dev/uinput: %s (errno=%d)\n",
                     std::strerror(errno), errno);
        std::fflush(stderr);
        return 2;
    }
    close(probe_fd);

    int input_fd = STDIN_FILENO;
    bool close_input_fd = false;

    if (argc >= 2 && argv[1][0] != '\0' && std::strcmp(argv[1], "-") != 0) {
        input_fd = connect_unix_socket(argv[1]);
        if (input_fd < 0) {
            return 3;
        }
        close_input_fd = true;
    }

    std::array<VirtualGamepad, uinput_gamepad::MAX_CONTROLLERS> gamepads {};
    VirtualMouse mouse {};
    uinput_gamepad::Packet pkt {};

    while (g_running && read_exact(input_fd, &pkt, sizeof(pkt))) {
        if (pkt.magic != uinput_gamepad::PROTO_MAGIC) {
            continue;
        }
        if (pkt.cmd == uinput_gamepad::CMD_SHUTDOWN) {
            break;
        }
        if (pkt.cmd == uinput_gamepad::CMD_MOUSE_REL) {
            mouse.move_rel(pkt.lsX, pkt.lsY);
            continue;
        }
        if (pkt.controller >= uinput_gamepad::MAX_CONTROLLERS) {
            continue;
        }

        auto &gp = gamepads[pkt.controller];
        switch (pkt.cmd) {
            case uinput_gamepad::CMD_ALLOC:
                gp.create(pkt.controller);
                break;
            case uinput_gamepad::CMD_UPDATE:
                if (gp.fd < 0) {
                    gp.create(pkt.controller);
                }
                gp.update(pkt);
                break;
            case uinput_gamepad::CMD_FREE:
                gp.destroy();
                break;
            default:
                break;
        }
    }

    for (auto &gp : gamepads) {
        gp.destroy();
    }
    mouse.destroy();

    if (close_input_fd) {
        close(input_fd);
    }

    return 0;
}
