/*
 * dxlAPRS toolchain
 *
 * Copyright (C) Christian Rabler <oe5dxl@oevsv.at>
 *
 * SPDX-License-Identifier:	GPL-2.0+
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/RS41.cpp and RX_FSK/src/MP3H.cpp of
 * rdz_ttgo_sonde by Hansi Reiser, DL9RDZ. See cuf/dsp/geodesy.hpp.
 */
#include "cuf/dsp/geodesy.hpp"

#include <cmath>

namespace cuf::dsp {

#define X2C_DIVR(a, b) ((b) != 0.0f ? (a) / (b) : (a))
#define X2C_DIVL(a, b) ((a) / (b))

double atang2(double x, double y)
{
    double w;
    if (fabs(x) > fabs(y)) {
        w = (double)atan(X2C_DIVL(y, x));
        if (x < 0.0) {
            if (y > 0.0) w = 3.1415926535898 + w;
            else w = w - 3.1415926535898;
        }
    } else if (y != 0.0) {
        w = (double)(1.5707963267949f - atan(X2C_DIVL(x, y)));
        if (y < 0.0) w = w - 3.1415926535898;
    } else w = 0.0;
    return w;
} /* end atang2() */

Geodetic wgs84r(double x, double y, double z)
{
    Geodetic g;
    double *lat = &g.lat;
    double *long0 = &g.lon;
    double *heig = &g.alt;
    double sl;
    double ct;
    double st;
    double t;
    double rh;
    double xh;
    double h;
    h = x * x + y * y;
    if (h > 0.0) {
        rh = sqrt(h);
        xh = x + rh;
        *long0 = atang2(xh, y) * 2.0;
        if (*long0 > 3.1415926535898) *long0 = *long0 - 6.2831853071796;
        t = atan(X2C_DIVL(z * 1.003364089821, rh));
        st = sin(t);
        ct = cos(t);
        *lat = atan((X2C_DIVL(z + 4.2841311513312E+4 * st * st * st,
                              rh - 4.269767270718E+4 * ct * ct * ct)));
        sl = sin(*lat);
        *heig = X2C_DIVL(rh, cos(*lat)) - (X2C_DIVR(6.378137E+6f,
                                                    sqrt((1.0 - 6.6943799901413E-3 * sl * sl))));
    } else {
        *lat = 0.0;
        *long0 = 0.0;
        *heig = 0.0;
    }
    /*  lat:=atan(z/(rh*(1.0 - E2))); */
    /*  heig:=sqrt(h + z*z) - EARTHA; */
    return g;
} /* end wgs84r() */

double LocalVelocity::horizontal() const
{
    const double vn = north;
    const double ve = east;
    return sqrt(vn * vn + ve * ve);
}

LocalVelocity ecef_velocity_to_local(double lat, double lon, double vx, double vy, double vz)
{
    double sinlat = sin(lat);
    double coslat = cos(lat);
    double sinlng = sin(lon);
    double coslng = cos(lon);
    LocalVelocity v;
    v.north = -vx * sinlat * coslng - vy * sinlat * sinlng + vz * coslat;
    v.east = -vx * sinlng + vy * coslng;
    v.up = vx * coslat * coslng + vy * coslat * sinlng + vz * sinlat;
    return v;
}

EcefFix ecef_fix_rs41(double x, double y, double z, double vx, double vy, double vz)
{
    const Geodetic g = wgs84r(x, y, z);
    const double lat = g.lat;
    const double long0 = g.lon;
    EcefFix f;
    f.lat_rad = g.lat;
    f.lon_rad = g.lon;
    f.alt_m = g.alt;
    f.lat = (float)(X2C_DIVL(lat, 1.7453292519943E-2));
    f.lon = (float)(X2C_DIVL(long0, 1.7453292519943E-2));
    /*speed */
    const LocalVelocity v = ecef_velocity_to_local(lat, long0, vx, vy, vz);
    const double vn = v.north;
    const double ve = v.east;
    double dir = X2C_DIVL(atang2(vn, ve), 1.7453292519943E-2);
    if (dir < 0.0) dir = 360.0 + dir;
    f.dir = dir;
    f.hs = sqrt(vn * vn + ve * ve);
    f.vs = v.up;
    f.alt = g.alt;
    return f;
}

EcefFix ecef_fix_mp3h(double wx, double wy, double wz, double vx, double vy, double vz)
{
    constexpr double PI = 3.1415926535897932384626433832795;
    constexpr double RAD = (PI / 180);
    constexpr double DEG = (180 / PI);
    const Geodetic g = wgs84r(wx, wy, wz);
    const double lat = g.lat;
    const double lng = g.lon;
    EcefFix f;
    f.lat_rad = g.lat;
    f.lon_rad = g.lon;
    f.alt_m = g.alt;
    f.lat = (float)(lat * DEG);
    f.lon = (float)(lng * DEG);
    f.alt = g.alt;
    // speeddir
    const LocalVelocity v = ecef_velocity_to_local(lat, lng, vx, vy, vz);
    const double vn = v.north;
    const double ve = v.east;
    double dir = atang2(vn, ve) / RAD;
    if (dir < 0.0) dir += 360.0;
    f.dir = dir;
    f.vs = v.up;
    f.hs = sqrt(vn * vn + ve * ve);
    return f;
}

#undef X2C_DIVR
#undef X2C_DIVL

}  // namespace cuf::dsp
