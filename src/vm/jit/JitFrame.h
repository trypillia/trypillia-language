#pragma once

#include <algorithm>
#include <array>
#include <vector>

class JitFrame
{
  public:
    JitFrame(int frameSlots, int argCount)
    {
        int size = std::max(frameSlots, argCount + 1);
        if (size > static_cast<int>(local.size()))
            overflow.resize(size);
    }

    double *data() { return overflow.empty() ? local.data() : overflow.data(); }

  private:
    std::array<double, 16> local{};
    std::vector<double> overflow;
};
