#pragma once

#include <cstdint>
#include <string>

#include "platform/common.h"

namespace uinput_gamepad_client {

void set_enabled(bool enabled);
bool is_enabled();
bool is_connected();

void set_socket_path(const std::string &path);

// Starts the UNIX domain listener and asks Java to launch the root helper if enabled.
void ensure_started();

// Sends CMD_SHUTDOWN, closes sockets, and stops the accept thread.
void shutdown();

int alloc_gamepad(int nr);
void free_gamepad(int nr);
void gamepad_update(int nr, const platf::gamepad_state_t &state);

} // namespace uinput_gamepad_client
