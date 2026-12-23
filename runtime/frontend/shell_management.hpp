// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <string>
#include <string_view>

// Synchronous request to the worker's private management socket. Call off the UI thread.
int RequestShellManagement(const std::string &directory, std::string_view action, std::string *reply = nullptr);
