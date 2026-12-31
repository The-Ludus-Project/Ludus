#pragma once
// Shared host/shader layout constants for in-focus camera aperture diffraction in Wave Tracing
// (design #3802, implementation #3803; docs/architecture/rendering-algorithms.md).
// One owner for group sizes, parameter buffer packing, mode tags, and profile limits.

#define LUDUS_CAMERA_APERTURE_GROUP_SIZE 8u
#define LUDUS_CAMERA_APERTURE_KERNEL_GROUP_SIZE 8u

// Domain identifier for FoundationMath Philox4x32-10 randomized-phase ensemble draws ('CAPD').
#define LUDUS_CAMERA_APERTURE_RANDOM_DOMAIN 0x43415044u

// CameraApertureMode numeric tags shared by C++ and LUSL.
#define LUDUS_CAMERA_APERTURE_MODE_BYPASS 0u
#define LUDUS_CAMERA_APERTURE_MODE_INTENSITY_MEAN 1u
#define LUDUS_CAMERA_APERTURE_MODE_RANDOM_PHASE_ENSEMBLE 2u
#define LUDUS_CAMERA_APERTURE_MODE_EQUAL_PHASE_CONTROL 3u

// Parameter buffer record counts (float32x4 / uint32x4 words).
#define LUDUS_CAMERA_APERTURE_PSF_PARAM_RECORDS 4u
#define LUDUS_CAMERA_APERTURE_CONVOLVE_PARAM_RECORDS 1u
#define LUDUS_CAMERA_APERTURE_ENSEMBLE_PARAM_RECORDS 2u

// Admitted blade counts for the first in-focus profile: 0 is circular; 6 is a regular hexagon.
#define LUDUS_CAMERA_APERTURE_CIRCLE_BLADES 0u
#define LUDUS_CAMERA_APERTURE_HEXAGON_BLADES 6u
#define LUDUS_CAMERA_APERTURE_MIN_POLYGON_BLADES 3u

// Profile sampling and image extent bounds.
#define LUDUS_CAMERA_APERTURE_MAX_PUPIL_RESOLUTION 256u
#define LUDUS_CAMERA_APERTURE_MAX_KERNEL_RADIUS 64u
#define LUDUS_CAMERA_APERTURE_MAX_SUBSAMPLES 8u
#define LUDUS_CAMERA_APERTURE_MAX_REALIZATIONS 4096u
#define LUDUS_CAMERA_APERTURE_MAX_IMAGE_EXTENT 4096u
