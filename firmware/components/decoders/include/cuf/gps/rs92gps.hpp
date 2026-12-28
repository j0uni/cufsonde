/*  SPDX-License-Identifier:        GPL-3.0
 *  based on https://github.com/rs1729/RS/blob/master/rs92/rs92gps.c
 *
 *  radiosonde RS92
 *
 *  Ported for CUFSonde 0.2 from RX_FSK/src/rs92gps.cpp and rs92gps.h of rdz_ttgo_sonde
 *  (Hansi Reiser, DL9RDZ), which is rs1729/RS rs92gps.c by Zilog80 adapted to the ESP32.
 *  Changes: the file-scope state became the members of one object, the frame and the
 *  ephemeris table are passed in, nothing is printed, the code paths that the fixed
 *  options of the old build switched off (almanac, raw input, the Bancroft all-satellite
 *  solution, 1 s delta velocity, aux data) are left out.
 */
#pragma once

#include <cstdint>
#include <mutex>
#include <span>

#include "cuf/gps/nav_gps_vel.hpp"
#include "cuf/gps/rinex.hpp"

namespace cuf::gps {

inline constexpr int kRs92FrameLen = 240;

/// Convert GPS Week and Seconds to a calendar date (ignores UTC leap seconds).
/// Replaces Gps2Date().
void Gps2Date(long GpsWeek, long GpsSeconds, int *Year, int *Month, int *Day);

/// What one RS92 frame gave; the `gpx_t gpx` record of rs92gps.cpp. Fields keep their
/// last value when a frame does not update them, as the global did.
struct Rs92Gpx {
    int frnr = 0;        ///< frame number
    char id[11] = {};    ///< sonde id, 8 characters
    int week = 0;        ///< GPS week (from the ephemeris used)
    int gpssec = 0;      ///< GPS time of week [s]
    int jahr = 0; int monat = 0; int tag = 0;
    int wday = 0;
    int std = 0; int min = 0; float sek = 0;
    double lat = 0; double lon = 0; double alt = 0;  ///< degrees, degrees, m
    double vH = 0; double vD = 0; double vU = 0;     ///< m/s, degrees, m/s (velocity option only)
    int k = 0;           ///< satellites usable in this frame
    int sats[4] = {};    ///< PRNs of the chosen solution
    double dop = 0;      ///< GDOP of the chosen solution, -1 if none
    int freq = 0;        ///< kHz, from calibration frame 0
    unsigned short aux[4] = {};
    double diter = 0;    ///< size of the last position correction step [m]
};

/// rs92gps.c's `option_vel`: 0 = no velocity (the old firmware), 4 = velocity from the
/// Doppler values of the four chosen satellites.
enum class Rs92Velocity : int { Off = 0, Doppler = 4 };

class Rs92Gps {
public:
    struct Result {
        int err = -1;     ///< return value of print_position(): 0 ok, otherwise id/time not usable
        int k = 0;        ///< usable satellites
        int n = 0;        ///< number of 4-satellite solutions found (k >= 4)
        int fix2d = 0;    ///< naiv_2Dfix() result when k == 3: 1 good, 0 not converged, -1 off
        bool position() const { return err == 0 && (n > 0 || fix2d > 0); }
    };

    /// Ephemerides to use (not copied; must outlive the calls) or nullptr for none.
    /// Replaces get_eph(). With `mutex`, the table is read only while it is held.
    void set_ephemeris(const EphemerisTable *table, std::mutex *mutex = nullptr) {
        ephs = table ? table->eph.data() : nullptr;
        ephs_mutex = mutex;
    }
    bool has_ephemeris() const { return ephs != nullptr; }

    void set_velocity(Rs92Velocity v) { option_vel = static_cast<int>(v); }
    void set_check_crc(bool on) { option_crc = on ? 1 : 0; }  ///< off in the old firmware

    /// Processes one frame (up to 240 bytes, after Reed-Solomon correction). alt2d is the
    /// assumed height for the three-satellite 2D fix (`rs92.alt2d` of the old config).
    /// Replaces print_frame(data, len).
    Result process_frame(std::span<const std::uint8_t> data, int alt2d);

    const Rs92Gpx &gpx() const { return gpx_; }

private:
    struct RANGE_t {
        std::uint32_t tow;
        std::uint8_t status;
        int chips;
        int deltachips;
    };

    std::uint8_t framebyte(int pos) const { return frame[pos]; }
    int crc16(int start, int len) const;
    int get_FrameNb();
    int get_SondeID();
    int get_GPStime();
    int get_Cal();
    int prnbits_le(std::uint16_t byte16, std::uint8_t bits[64], int block);
    void prn12(std::uint8_t *prn_le, std::uint8_t prns[12]);
    int calc_satpos_rnx2(const EPHEM_t *eph, double t, SAT_t *satp);
    int get_pseudorange();
    int get_GPSvel(double lat, double lon, double vel_ecef[3], double *vH, double *vD, double *vU);
    int naiv_2Dfix(int N, SAT_t sats[], double alt);
    int get_GPSkoord(int N);

    Rs92Gpx gpx_{};
    int option_crc = 0;
    int option_vel = 0;
    int rollover = 0;
    int exSat = -1;
    std::uint8_t frame[kRs92FrameLen] = {0x2A, 0x2A, 0x2A, 0x2A, 0x2A, 0x10};
    const EPHEM_t *ephs = nullptr;
    std::mutex *ephs_mutex = nullptr;
    SAT_t sat[33] = {};
    SAT_t sat1s[33] = {};
    std::uint8_t prn_le[12 * 5 + 4] = {};
    std::uint8_t prns[12] = {};  // PRNs in data
    std::uint8_t sat_status[12] = {};
    int prn32toggle = 0x1;
    int ind_prn32 = 0;
    int prn32next = 0;
    RANGE_t range[33] = {};
    int prn[12] = {};  // valide PRN 0,..,k-1
    double pr_ofs = 0;
    double GPSsatAlt = 20200e3;
    double DOP[4] = {};
};

}  // namespace cuf::gps
