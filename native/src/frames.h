// What the hooks pass around: one set of the four infrared pictures of one instant, and the depth that goes with it.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

struct IrSet {
    uint32_t frame = 0;
    uint64_t ts = 0;       // microseconds, CLOCK_MONOTONIC (the renderer's own depth timestamps)
    int group = -1;        // of the camera's cycle of three. What each is for changes: 2 is a long exposure for hands, or, with the
                           // controllers on, a very short one where only their LEDs show
    float exposure[4] = {1, 1, 1, 1}; // exposure x gain, to bring the four pictures to one brightness
    float mean = 0, mid = 0; // gray level, mean and median, measured for night vision only
    bool dark = false;     // the projector is the only light
    bool posed = false;    // `pose` is known
    double pose[12];       // the head at `ts`: world from device (x right, y up, z backward), row-major 3x4
    uint8_t have = 0;      // bit per camera
    std::vector<uint8_t> img[4];
    bool shown = false;    // `show` is filled in
    std::vector<uint8_t> show[4]; // the same with less noise, for the eyes; infrared mode only
};
using IrSetPtr = std::shared_ptr<const IrSet>;
using DepthPtr = std::shared_ptr<const std::vector<float>>;

constexpr int kIrW = 640, kIrH = 480;
enum Mode { kStock = 0, kInfrared = 1, kColourIrDepth = 2 };
