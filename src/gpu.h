// SPDX-License-Identifier: GPL-3.0-only
// GPU mode switching, standing in for optimus-manager on Linux:
//   nvidia      firmware MUX in discrete mode (needs a restart)
//   hybrid      MUX in hybrid mode, NVIDIA enabled
//   integrated  MUX in hybrid mode, NVIDIA device disabled
// The rule that matters: never disable the NVIDIA GPU while it drives, or is
// about to drive, the panel.
#pragma once
#include <string>

#include "hal.h"

namespace omen {

class Gpu {
public:
    Gpu(IBios& bios, IPlatform& platform, IStore& store) : bios_(bios), platform_(platform), store_(store) {}

    void init();
    // "supported=1 mode=hybrid next=nvidia modes=integrated,hybrid,nvidia"
    std::string status();
    // "" or "restart" on success, otherwise the error message.
    struct Result {
        bool ok;
        std::string text;
    };
    Result setMode(const std::string& mode);

private:
    bool nvidiaPresent();
    bool nvidiaEnabled();
    bool integratedUsable();
    bool writeMux(bool discrete);
    void save();

    IBios& bios_;
    IPlatform& platform_;
    IStore& store_;
    bool mux_ = false;
    bool activeDiscrete_ = false;  // how this boot was set up
    bool pendingDiscrete_ = false; // what the next boot will use
};

} // namespace omen
