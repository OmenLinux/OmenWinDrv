// SPDX-License-Identifier: GPL-3.0-only
// Windows implementations: WMI firmware access, sensors, state files.
#pragma once
#include <windows.h>

#include <functional>
#include <memory>
#include <string>

#include "hal.h"

namespace omen {

// Null if the firmware exposes no HP WMI BIOS interface. Needs admin rights.
std::unique_ptr<IBios> openWmiBios();

// Delivers hpqBEvnt hotkey events until `stop` is signalled.
void watchWmiEvents(HANDLE stop, const std::function<void(uint32_t id, uint32_t data)>& onEvent);

std::unique_ptr<IPlatform> openWindowsPlatform();

// With `protect`, the directory is made writable by administrators only.
std::unique_ptr<IStore> openFileStore(const std::wstring& dir, bool protect);
std::wstring defaultStateDir();

} // namespace omen
