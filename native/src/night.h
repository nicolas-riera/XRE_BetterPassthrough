// Pictures lit by nothing but the dot projector: a few gray levels above black, and noisier than that. This stacks the last ones, each
// turned to where the head is now, and brings the result up to a picture one can see by.
#pragma once
#include <vector>

#include "depth.h"
#include "frames.h"

class NightVision {
public:
    void init(const Calib &calib, const IrGeometry &geo);
    void process(IrSet &set); // img -> show, all four cameras
    void reset() { have_ = false; }
    float ms = 0, noise = 0, depth = 0; // of the last picture: its noise in gray levels, pictures stacked
    float black() const { return black_; }

private:
    static constexpr int W = kIrW / 2, H = kIrH / 2, C = W / 8 + 1, R = H / 8 + 1; // half size; a node of the turn every 8 pixels
    struct Cam {
        std::vector<float> ray;       // per node: direction in the mesh frame, z = 0 0 0 where the lens has none
        std::vector<float> sum, count; // the stack: mean and how many pictures are in it
    } cam_[4];
    IrGeometry geo_;
    CamModel model_[4];
    double pose_[12];
    uint64_t ts_ = 0;
    bool have_ = false;
    float black_ = 4;
    std::vector<float> now_, soft_, was_, wasN_, wasSoft_, tmp_, node_, base_, wide_;
    static void soften(const std::vector<float> &in, std::vector<float> &out, std::vector<float> &tmp);
};
