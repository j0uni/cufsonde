/* SPDX-License-Identifier:        GPL-3.0
 * based on https://github.com/rs1729/RS/blob/master/rs92/nav_gps_vel.c
 *
 * Ported for CUFSonde 0.2 from read_RNXpephs() in RX_FSK/src/nav_gps_vel.cpp of
 * rdz_ttgo_sonde (Hansi Reiser, DL9RDZ; after rs1729/RS nav_gps_vel.c by Zilog80).
 * See cuf/gps/rinex.hpp.
 */
#include "cuf/gps/rinex.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace cuf::gps {

namespace {

// The file access of the original (Arduino `File`) on a memory buffer.
class Reader {
public:
    explicit Reader(std::string_view text) : text_(text) {}

    std::size_t available() const { return text_.size() - pos_; }

    // File::read(buf, n): copies what is there, returns the count.
    std::size_t read(char *buf, std::size_t n)
    {
        const std::size_t got = n < available() ? n : available();
        memcpy(buf, text_.data() + pos_, got);
        pos_ += got;
        return got;
    }

    // fread(buf, siz, 1, fp) of the original: 1 only if all bytes were there.
    bool read_all(char *buf, std::size_t n) { return read(buf, n) == n; }

    // File::read(): next byte or -1.
    int get()
    {
        if (!available()) return -1;
        return static_cast<unsigned char>(text_[pos_++]);
    }

    // Stream::readStringUntil('\n'): the terminator is consumed and not returned.
    std::string_view read_line()
    {
        const std::size_t start = pos_;
        while (pos_ < text_.size() && text_[pos_] != '\n') pos_++;
        const std::string_view line = text_.substr(start, pos_ - start);
        if (pos_ < text_.size()) pos_++;
        return line;
    }

    // `while ((c=fgetc(fp)) != '\n') { if (c == EOF) break; }`: skips the rest of the line.
    // (On the ESP32, where char is unsigned, the original could not see EOF here and would
    // not return on a file that ends inside a line; this stops at the end of the buffer.)
    void skip_line()
    {
        for (;;) {
            const int c = get();
            if (c == '\n' || c == -1) break;
        }
    }

private:
    std::string_view text_;
    std::size_t pos_ = 0;
};

// readDbl(): 19 characters, Fortran 'D' exponent at position 15. A field that does not
// parse leaves *dbl as it was.
int readDbl(Reader *fp, double *dbl)
{
    char buf[20];
    const std::size_t l = fp->read(buf, 19);
    if (l != 19) return -1;
    if (buf[15] == 'D') buf[15] = 'E';
    buf[19] = 0;
    char *end = nullptr;
    const double v = strtod(buf, &end);
    if (end != buf) *dbl = v;
    return 0;
}

// sscanf(buf, "%d", &ui) for a three character field; false if there is no number.
bool scan_int3(const char *buf, unsigned *ui)
{
    char *end = nullptr;
    const long v = strtol(buf, &end, 10);
    if (end == buf) return false;
    *ui = static_cast<unsigned>(static_cast<int>(v));
    return true;
}

bool contains(std::string_view haystack, std::string_view needle)
{
    // strstr() on the C string: stop at an embedded NUL like the original
    const std::size_t nul = haystack.find('\0');
    if (nul != std::string_view::npos) haystack = haystack.substr(0, nul);
    return haystack.find(needle) != std::string_view::npos;
}

// What a record leaves behind for the next one: a field that does not parse keeps its value.
struct Record {
    EPHEM_t ephem{};
    unsigned ui = 0;
    double dbl = 0.0;
};

// One record of eight lines; false when the text ends inside it.
bool read_record(Reader &fp, Record &r)
{
    int i;
    char buf[64], str[20];
    int c;

    if (!fp.read_all(buf, 3)) return false;
    buf[3] = 0;
    scan_int3(buf, &r.ui);
    r.ephem.prn = r.ui;

    for (i = 0; i < 16; i++) r.ephem.epoch[i] = '0';
    r.ephem.epoch[16] = '\0';

    if (!fp.read_all(buf, 19)) return false;
    buf[19] = 0;

    for (i = 0; i < 6; i++) {
        c = buf[3 * i];     if (c == ' ') c = '0'; str[2 * i] = c;
        c = buf[3 * i + 1]; if (c == ' ') c = '0'; str[2 * i + 1] = c;
    }
    str[12] = buf[17];
    str[13] = buf[18];
    str[14] = '\0';

    r.ephem.epoch[0] = '2';  // vorausgesetzt 21.Jhd; Datum steht auch im Header
    r.ephem.epoch[1] = '0';
    memcpy(r.ephem.epoch + 2, str, 15);  // 14 characters and the NUL; GCC -O2 rejects strncpy here
    r.ephem.epoch[16] = '\0';

    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.af0 = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.af1 = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.af2 = r.dbl;
    fp.skip_line();

    if (!fp.read_all(buf, 3)) return false;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    //r.ephem.iode = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.crs = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.delta_n = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.M0 = r.dbl;
    fp.skip_line();

    if (!fp.read_all(buf, 3)) return false;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.cuc = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.e = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.cus = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.sqrta = r.dbl;
    fp.skip_line();

    if (!fp.read_all(buf, 3)) return false;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.toe = r.dbl; r.ephem.toc = r.ephem.toe;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.cic = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.Omega0 = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.cis = r.dbl;
    fp.skip_line();

    if (!fp.read_all(buf, 3)) return false;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.i0 = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.crc = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.w = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.OmegaDot = r.dbl;
    fp.skip_line();

    if (!fp.read_all(buf, 3)) return false;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.idot = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    //r.ephem.codeL2 = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.gpsweek = !(r.dbl > -2147483648.0) ? INT32_MIN : r.dbl >= 2147483647.0 ? INT32_MAX : (int)r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    //r.ephem.iodc = r.dbl;
    fp.skip_line();

    if (!fp.read_all(buf, 3)) return false;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    //r.ephem.sva = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    // Damaged text can hold any number, and only one that fits may be cast.
    const double health = r.dbl + 0.1;
    r.ephem.health = !(health > -2147483648.0) ? 0 : health >= 2147483647.0 ? 0xFF : (std::uint8_t)(int)health;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    r.ephem.tgd = r.dbl;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    //r.ephem.iodc = r.dbl;
    fp.skip_line();

    if (!fp.read_all(buf, 3)) return false;
    if (readDbl(&fp, &r.dbl) < 0) return false;
    //r.ephem.ttom = r.dbl;
    // die letzten beiden Felder (spare) sind manchmal leer (statt 0.00); manchmal fehlt sogar das drittletzte Feld
    fp.read_line();

    r.ephem.week = 1;  // ephem.gpsweek
    return true;
}

}  // namespace

bool parse_rinex_nav(std::string_view text, EphemerisTable &out)
{
    Record record;
    EPHEM_t *te = out.eph.data();

    out = EphemerisTable{};

    Reader fp(text);

    std::string_view line;
    do {  // header-Zeilen: 80 Zeichen
        line = fp.read_line();
    } while (fp.available() && !contains(line, "END OF HEADER"));
    if (!fp.available()) return false;

    while (read_record(fp, record)) {  // brdc/hour-rinex sollte nur Daten von einem Tag enthalten
        if (record.ui < 33) {
            // no need to do it the difficult way, most recent data is at end of file :-)
            te[record.ui] = record.ephem;
        }
        if (!fp.available()) break;
    }
    te[33].prn = 0;
    return true;
}

namespace {
double reference_time(const EPHEM_t &e) { return e.gpsweek * 604800.0 + e.toe; }
}  // namespace

void keep_latest(EphemerisTable &table, const EPHEM_t &record)
{
    if (record.prn < 1 || record.prn > 32) return;
    EPHEM_t &place = table.eph[record.prn];
    if (place.prn == 0 || reference_time(record) >= reference_time(place)) place = record;
}

void drop_older(EphemerisTable &table, double gpsSeconds)
{
    for (EPHEM_t &e : table.eph) {
        if (e.prn != 0 && reference_time(e) < gpsSeconds) e = {};
    }
}

void RinexStream::feed(std::string_view text)
{
    for (const char c : text) {
        if (text_.size() < kMaxRecord) text_ += c;
        if (c == '\n') line();
    }
}

void RinexStream::finish()
{
    if (header_done_ && lines_ == 7 && !text_.empty()) {
        text_ += '\n';
        line();
    }
}

void RinexStream::line()
{
    if (!header_done_) {
        header_done_ = contains(text_, "END OF HEADER");
        text_.clear();
        return;
    }
    if (++lines_ < 8) return;
    Reader fp(text_);
    Record record;
    if (read_record(fp, record) && record.ui >= 1 && record.ui <= 32) sink_(record.ephem);
    text_.clear();
    lines_ = 0;
}

}  // namespace cuf::gps
