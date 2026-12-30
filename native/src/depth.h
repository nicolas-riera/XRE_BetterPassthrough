// Infrared depth for the VIVE XR Elite: the Quest1-SteamOS stereo engine (third_party/quest1) on the headset's own camera pairs, sampled on
// the renderer's mesh.
//
// Frames: "mesh" is the frame of HTC's passthrough mesh (origin between the eyes, x right, y down, z forward, metres); the engine
// works in "device": the same origin, x right, y up, z backward.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "calib.h"

struct CamPose { double R[9]; double c[3]; }; // camera direction = R * mesh direction; c: camera centre in the mesh frame

struct IrGeometry {
    CamPose cam[5];
    void set(const Calib &calib); // from the calibration, for this headset
};

struct DepthStats { float match_ms = 0, grid_ms = 0; int cells = 0, known = 0, matched = 0, pixels = 0; };

class IrDepth {
public:
    IrDepth();
    ~IrDepth();
    // mesh: unit directions, 3 floats per vertex
    bool init(const Calib &calib, const IrGeometry &geo, const float *mesh, size_t vertices);
    // world_from_mesh: row-major 3x4 head pose at the frame, or null. Images are 640x480 gray. colour: for the colour picture (kept inside it). out: metres per vertex
    bool compute(const uint8_t *left, const uint8_t *right, const double *world_from_mesh, double dt, bool colour, std::vector<float> &out);
    const DepthStats &stats() const { return stats_; }
    const std::vector<float> &grid() const { return grid_; }
    int cols() const;
    int rows() const;
    const class StereoDenseRig &rig() const;

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
    DepthStats stats_;
    std::vector<float> grid_;
};
