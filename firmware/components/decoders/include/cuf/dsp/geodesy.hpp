/*
 * dxlAPRS toolchain
 *
 * Copyright (C) Christian Rabler <oe5dxl@oevsv.at>
 *
 * SPDX-License-Identifier:	GPL-2.0+
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/RS41.cpp (atang2(), wgs84r(), the position and
 * speed part of posrs41()) and RX_FSK/src/MP3H.cpp (calcgps()) of rdz_ttgo_sonde by Hansi
 * Reiser, DL9RDZ. Changes: results are returned as values, nothing is written to a global
 * sonde record. The arithmetic (including the single-precision constants of the original)
 * is kept so that results are bit-identical.
 */
#pragma once

namespace cuf::dsp {

/// atan2 with the argument order and the constants of dxlAPRS: angle of the point (x, y).
double atang2(double x, double y);

struct Geodetic {
    double lat;  ///< rad
    double lon;  ///< rad
    double alt;  ///< m above the WGS84 ellipsoid
};

/// ECEF metres to WGS84 latitude, longitude, height. x = y = 0 gives all zeros.
/// Replaces wgs84r(x, y, z, &lat, &long0, &heig).
Geodetic wgs84r(double x, double y, double z);

struct LocalVelocity {
    double north;  ///< m/s
    double east;   ///< m/s
    double up;     ///< m/s, climb rate
    double horizontal() const;  ///< m/s, sqrt(north^2 + east^2)
};

/// ECEF velocity to north/east/up at the given position (radians).
LocalVelocity ecef_velocity_to_local(double lat, double lon, double vx, double vy, double vz);

/// Position and motion as the old decoders stored them in the sonde record.
struct EcefFix {
    float lat;    ///< degrees
    float lon;    ///< degrees
    float alt;    ///< m
    float vs;     ///< m/s, vertical
    float hs;     ///< m/s, horizontal
    float dir;    ///< degrees, 0..360
    double lat_rad;
    double lon_rad;
    double alt_m;
};

/// RS41 GPS position block: ECEF position [m] and velocity [m/s] to the values posrs41()
/// stored (degrees by division with 1.7453292519943E-2).
/// The caller keeps posrs41()'s rules for all-zero positions.
EcefFix ecef_fix_rs41(double x, double y, double z, double vx, double vy, double vz);

/// MP3-H1: the same for calcgps() (degrees by multiplication with 180/pi).
EcefFix ecef_fix_mp3h(double x, double y, double z, double vx, double vy, double vz);

}  // namespace cuf::dsp
