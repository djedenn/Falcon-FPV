#pragma once

#include "app_state.hpp"
#include "radio/radio_rx.hpp"

#include <thread>

namespace falcon {

class SpectrumSweep {
public:
    SpectrumSweep(AppState& state, RadioRx& radio);
    ~SpectrumSweep();

    void trigger_async();

private:
    void run_sim_sweep();

    AppState& state_;
    RadioRx& radio_;
    std::thread worker_;
};

} // namespace falcon
