// Camera model of the headset, read once through HTC's own calibration library (the intrinsics in the calibration file are encoded).
#pragma once
#include <cstdint>
#include <vector>

struct CamModel {
    int w = 0, h = 0;
    // R, t as returned by Calibration::getExtrinsic(cam, 0, coordinate 0), row-major
    double R[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, t[3] = {0, 0, 0};
    // projection of unit directions (camera frame, CV axes) sampled on an equidistant grid: theta-phi free x/y "fisheye plane"
    static constexpr int N = 129;
    static constexpr double kMaxTheta = 1.5; // radians at the grid's edge
    std::vector<float> uv;                   // N*N*2 pixels; NaN = not visible
    bool project_dir(const double d[3], double &u, double &v) const;
};

struct Calib {
    bool ok = false;
    int count = 0;
    CamModel cam[5];
};

bool calib_load(Calib &out); // logs its reasons
bool calib_dump(const Calib &c, const char *path);
