/* SPDX-License-Identifier:        GPL-3.0
 * based on https://github.com/rs1729/RS/blob/master/rs92/nav_gps_vel.c
 *
 * Ported for CUFSonde 0.2 from RX_FSK/src/nav_gps_vel.h of rdz_ttgo_sonde (Hansi Reiser,
 * DL9RDZ), which is rs1729/RS nav_gps_vel.c by Zilog80 adapted to the ESP32.
 * Changes: namespace cuf::gps, C++ struct declarations, declarations for the helper
 * functions that the original kept file-local, read_RNXpephs() replaced by
 * cuf/gps/rinex.hpp.
 *
 * GPS single point positioning from pseudoranges, used by the RS92 decoder.
 * Units: metres, seconds, radians unless a comment says otherwise; ecef2elli() returns
 * degrees.
 */
#pragma once

#include <cstdint>

namespace cuf::gps {

/// Most satellites the solvers accept (the RS92 reports at most 12).
inline constexpr int kMaxSats = 12;



struct EPHEM_t {
    std::uint16_t prn;
    std::uint16_t week;
    std::uint32_t toa;
    char   epoch[20];
    double toe;
    double toc;
    double e;
    double delta_n;
    double delta_i;
    double i0;
    double OmegaDot;
    double sqrta;
    double Omega0;
    double w;
    double M0;
    double tgd;
    double idot;
    double cuc;
    double cus;
    double crc;
    double crs;
    double cic;
    double cis;
    double af0;
    double af1;
    double af2;
    int gpsweek;
    std::uint16_t svn;
    std::uint8_t  ura;
    std::uint8_t  health;
    std::uint8_t  conf;
};


struct SAT_t {
    std::uint32_t t;
    double pseudorange;
    double pseudorate;
    double clock_corr;
    double clock_drift;
    double X;
    double Y;
    double Z;
    double vX;
    double vY;
    double vZ;
    int ephhr;
    double PR;
    double ephtime;
    int prn;
};


struct LOC_t {double X; double Y; double Z;};

struct VEL_t {double  X;  double Y;  double Z;
                double vX; double vY; double vZ;};


double dist(double X1, double Y1, double Z1, double X2, double Y2, double Z2);

void GPS_SatelliteClockCorrection(
  const unsigned short transmission_gpsweek,   // GPS week when signal was transmit (0-1024+)            [weeks]
  const double         transmission_gpstow,    // GPS time of week when signal was transmit              [s]
  const unsigned short ephem_week,             // ephemeris: GPS week (0-1024+)                          [weeks]
  const double         toe,                    // ephemeris: time of week                                [s]
  const double         toc,                    // ephemeris: clock reference time of week                [s]
  const double         af0,                    // ephemeris: polynomial clock correction coefficient     [s],
  const double         af1,                    // ephemeris: polynomial clock correction coefficient     [s/s],
  const double         af2,                    // ephemeris: polynomial clock correction coefficient     [s/s^2]
  const double         ecc,                    // ephemeris: eccentricity of satellite orbit             []
  const double         sqrta,                  // ephemeris: square root of the semi-major axis of orbit [m^(1/2)]
  const double         delta_n,                // ephemeris: mean motion difference from computed value  [rad]
  const double         m0,                     // ephemeris: mean anomaly at reference time              [rad]
  const double         tgd,                    // ephemeris: group delay differential between L1 and L2  [s]
  double*  clock_correction );

void GPS_SatellitePosition_Ephem(
  const unsigned short gpsweek,      // gps week of signal transmission (0-1024+)            [week]
  const double         gpstow,       // time of week of signal transmission  (gpstow-psr/c)  [s]
  EPHEM_t ephem,
  double* clock_correction,  // clock correction for this satellite for this epoch           [m]
  double* satX,              // satellite X position WGS84 ECEF                              [m]
  double* satY,              // satellite Y position WGS84 ECEF                              [m]
  double* satZ               // satellite Z position WGS84 ECEF                              [m]
  );

void GPS_SatelliteClockDriftCorrection(
  const unsigned short transmission_gpsweek,   // GPS week when signal was transmit (0-1024+)            [weeks]
  const double         transmission_gpstow,    // GPS time of week when signal was transmit              [s]
  const unsigned short ephem_week,             // ephemeris: GPS week (0-1024+)                          [weeks]
  const double         toe,                    // ephemeris: time of week                                [s]
  const double         toc,                    // ephemeris: clock reference time of week                [s]
  const double         af0,                    // ephemeris: polynomial clock correction coefficient     [s],
  const double         af1,                    // ephemeris: polynomial clock correction coefficient     [s/s],
  const double         af2,                    // ephemeris: polynomial clock correction coefficient     [s/s^2]
  const double         ecc,                    // ephemeris: eccentricity of satellite orbit             []
  const double         sqrta,                  // ephemeris: square root of the semi-major axis of orbit [m^(1/2)]
  const double         delta_n,                // ephemeris: mean motion difference from computed value  [rad]
  const double         m0,                     // ephemeris: mean anomaly at reference time              [rad]
  const double         tgd,                    // ephemeris: group delay differential between L1 and L2  [s]
  double*  clock_correction,                   // ephemeris: satellite clock correction                  [m]
  double*  clock_drift )  ;

void GPS_SatellitePositionVelocity_Ephem(
  const unsigned short gpsweek,      // gps week of signal transmission (0-1024+)            [week]
  const double         gpstow,       // time of week of signal transmission  (gpstow-psr/c)  [s]
  EPHEM_t ephem,
  double* clock_correction,   // clock correction for this satellite for this epoch           [m]
  double* clock_drift,        // clock correction for this satellite for this epoch           [m]
  double* satX,               // satellite X position WGS84 ECEF                              [m]
  double* satY,               // satellite Y position WGS84 ECEF                              [m]
  double* satZ,               // satellite Z position WGS84 ECEF                              [m]
  double* satvX,              // satellite X velocity WGS84 ECEF                              [m]
  double* satvY,              // satellite Y velocity WGS84 ECEF                              [m]
  double* satvZ               // satellite Z velocity WGS84 ECEF                              [m]
  );


  int NAV_ClosedFormSolution_FromPseudorange(
  SAT_t sats[4],          // input:  satellite position and pseudorange
  double* latitude,       // output: ellipsoid latitude  [rad]
  double* longitude,      //         ellipsoid longitude [rad]
  double* height,         //         ellipsoid height    [m]
  double* rx_clock_bias,  //         receiver clock bias [m]
  double pos_ecef[3] );  

int calc_DOPn(int n, SAT_t satss[], double pos_ecef[3], double DOP[4]);

void ecef2elli(double X, double Y, double Z, double *lat, double *lon, double *alt);

int NAV_LinP(int N, SAT_t satv[], double pos_ecef[3], double dt,
                    double dpos_ecef[3], double *cc); 

int NAV_LinV(int N, SAT_t satv[], double pos_ecef[3],
                    double vel_ecef[3], double dt,
                    double dvel_ecef[3], double *cc);

int NAV_bancroft1(int N, SAT_t sats[], double pos_ecef[3], double *cc);

// Helpers that were file-local in the original.
void rotZ(double x1, double y1, double z1, double angle, double *x2, double *y2, double *z2);
int rotE(SAT_t sat, double *x, double *y, double *z);
double lorentz(double a[4], double b[4]);
int matrix_invert(double mat[4][4], double inv[4][4]);
int trace_invert(double mat[4][4], double trinv[4]);
double NAV_relVel(LOC_t loc, VEL_t vel);
int NAV_bancroft2(int N, SAT_t sats[], double pos_ecef[3], double *cc);
int NAV_bancroft3(int N, SAT_t sats[], double pos_ecef1[3], double *cc1, double pos_ecef2[3], double *cc2);

void GPS_ComputeSatellitePosition(
  const unsigned short transmission_gpsweek, const double transmission_gpstow,
  const unsigned short ephem_week, const double toe, const double m0, const double delta_n,
  const double ecc, const double sqrta, const double omega0, const double i0, const double w,
  const double omegadot, const double idot, const double cuc, const double cus,
  const double crc, const double crs, const double cic, const double cis,
  double* x, double* y, double* z );

void GPS_ComputeSatellitePositionVelocity(
  const unsigned short transmission_gpsweek, const double transmission_gpstow,
  const unsigned short ephem_week, const double toe, const double m0, const double delta_n,
  const double ecc, const double sqrta, const double omega0, const double i0, const double w,
  const double omegadot, const double idot, const double cuc, const double cus,
  const double crc, const double crs, const double cic, const double cis,
  double* x, double* y, double* z, double* vx, double* vy, double* vz );

using Ephemeris = EPHEM_t;
using Satellite = SAT_t;

}  // namespace cuf::gps
