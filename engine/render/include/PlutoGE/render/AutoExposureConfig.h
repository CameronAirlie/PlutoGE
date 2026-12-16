#pragma once

// Histogram auto exposure (AutoExposureHistogram.slang, AutoExposure.slang meterMain), shared by C++ and Slang. The
// histogram has PLUTO_EXPOSURE_BINS bins of log2 luminance over [PLUTO_EXPOSURE_LOG_MIN, PLUTO_EXPOSURE_LOG_MAX)
// (a quarter stop each). The build pass reads the image as a PLUTO_EXPOSURE_GRID_X x PLUTO_EXPOSURE_GRID_Y grid of
// cells, four bilinear taps each, whatever the resolution, so its cost is fixed.
#define PLUTO_EXPOSURE_BINS 128
#define PLUTO_EXPOSURE_LOG_MIN -14.0
#define PLUTO_EXPOSURE_LOG_MAX 18.0
#define PLUTO_EXPOSURE_GRID_X 128
#define PLUTO_EXPOSURE_GRID_Y 72
#define PLUTO_EXPOSURE_GROUP_X 16
#define PLUTO_EXPOSURE_GROUP_Y 8
// Fixed-point weight of one tap at Centre Weight 0; the centre counts up to four times this.
#define PLUTO_EXPOSURE_WEIGHT_UNIT 16
