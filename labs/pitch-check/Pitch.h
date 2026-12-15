// SPDX-License-Identifier: MIT
#pragma once
#include <filesystem>
#include <optional>
#include <vector>
#include <stop_token>

namespace pitch {
enum class Channel { Left, Right, Mix };
struct Request {
    std::filesystem::path file;
    double hz=440, offset=0, start=0, duration=1;
    Channel channel=Channel::Left;
};
struct Frame {
    double time;
    std::optional<double> hz;
};
struct Report {
    unsigned rate=0;
    double target=0, median=0, rms=0, low=0, high=0;
    std::size_t valid=0;
    std::vector<Frame> frames;
    double cents(double hz) const;
};
Report analyze(const Request &,std::stop_token cancel={});
}
