// Draws the passthrough mesh with the infrared pictures in place of the colour one. Lives on the renderer's thread and GL context.
#pragma once
#include "depth.h"
#include "frames.h"

struct IrLook { float gain = 1, black = 0; bool night = false; };

// Is `program` HTC's depth-warped passthrough program?
bool ir_is_passthrough_program(int program);
// Replaces one eye's draw. false: nothing was drawn, let the stock draw go on.
bool ir_draw(int program, int count, const Calib &calib, const IrGeometry &geo, const IrSet &set, const IrLook &look,
             void (*draw)(unsigned, int, unsigned, const void *));
