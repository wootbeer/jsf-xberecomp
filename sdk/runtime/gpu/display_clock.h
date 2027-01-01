#pragma once
#include <chrono>

namespace gpu {

// when the display the window is on begins to show a picture: some time it did, and how far apart those are. A mode's rate
// is a whole number, and what the display does is a little off it
struct DisplayTimes {
    std::chrono::steady_clock::time_point at;
    std::chrono::duration<double> apart{};
    bool known = false;  // false for a display that can't be told, or one that follows the pictures
};

// any thread. Measured from the first call on, for as long as there are more
DisplayTimes GetDisplayTimes();

}  // namespace gpu
