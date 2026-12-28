// SPDX-License-Identifier: GPL-3.0-or-later
#include <string>
#include <vector>

#include "check.hpp"
#include "cuf/app_position_input.hpp"
#include "cuf/sd_files.hpp"

using namespace cuf;

int main() {
    AppPositionInput parser;
    std::vector<AppPosition> fixes;
    const auto fix = [&](const AppPosition &position) { fixes.push_back(position); };

    parser.feed(R"({"la)", fix);
    CHECK(fixes.empty());
    parser.feed(R"(t":-90,"lon":180,"alt":-20.5,"speed":0,"course":360})", fix);
    CHECK(fixes.size() == 1 && fixes[0].latitudeDeg == -90 && fixes[0].longitudeDeg == 180);
    CHECK(fixes[0].altitudeM == -20.5F && fixes[0].speedMs == 0 && fixes[0].courseDeg == 360);

    const std::string packed = R"({"lon":-180,"note":"brace } inside string","lat":90}{"lat":0,"lon":0,"alt":null})";
    for (const char c : packed) parser.feed(std::string_view(&c, 1), fix);
    CHECK(fixes.size() == 3 && fixes[1].latitudeDeg == 90 && fixes[1].longitudeDeg == -180);
    CHECK(fixes[2].latitudeDeg == 0 && fixes[2].longitudeDeg == 0 && !fixes[2].altitudeM);

    for (const auto invalid : {
        R"(garbage {"lat":1,"lon":2})", R"({"lat":1})", R"({"lon":1})", R"({"lat":null,"lon":0})",
        R"({"lat":"1","lon":2})", R"({"lat":NaN,"lon":2})", R"({"lat":0,"lon":1e999})",
        R"({"lat":1,"lon":-180.00001})", R"({"lat":91,"lon":0})", R"({"lat":0,"lon":2,"lat":4})",
        R"({"lat":false,"lon":0})", R"({"lat":0,"lon":0,"speed":-1})",
        R"({"lat":0,"lon":0,"course":361})", R"({"lat":0,"lon":0,"alt":1e39})",
        R"({"lat":1,"lon":2,})", R"({"lat":1,"lon":2,"extra":{"bad":[]})",
        R"([{"lat":1,"lon":2}])", R"({"cmd":"reboot"})",
    }) {
        parser.feed(invalid, fix);
        parser.feed("\r\n", fix);
        CHECK(fixes.size() == 3);
    }
    parser.feed("{\"long\":\"" + std::string(512, 'x'), fix);
    parser.feed(R"(","nested":{"lat":1,"lon":2},"lat":1,"lon":2})", fix);
    CHECK(fixes.size() == 3);
    parser.feed(R"({"lat":-1,"lon":2,"extra":{"t":[1,2]}})", fix);
    CHECK(fixes.size() == 4 && fixes.back().latitudeDeg == -1);
    parser.feed(R"({"lat":0,)", fix);
    parser.reset();  // a replacement connection cannot finish an earlier client's record
    parser.feed(R"("lon":2})", fix);
    CHECK(fixes.size() == 4);

    for (const auto path : {"/", "/2412/A-1.CSV", "/file with spaces.txt", "/été/Å one.csv",
                            "/abc.def", "/zero%00.csv", "/file+1#.csv"}) {
        CHECK(validSdPath(path));
    }
    for (const auto path : {"", "foo.csv", "\\name", "//a", "/a/", "/a//b", "/..", "/a/../b",
                            "/a/./b", "/abc..def", "/a/.hidden", "/.hidden/file", "/.hidden.", "/a/ ..", "/a/ b",
                            "/a/b ", "/a/b.", "/C:/notes", "/a\\b", "/a\r\nb", "/a\x7f", "/\xC0\x80",
                            "/a\"b", "/a?b", "/a*b", "/a|b", "/a<b", "/a>b"}) {
        CHECK(!validSdPath(path));
    }
    CHECK(!validSdPath(std::string_view("/a\0b", 4)));
    CHECK(validSdPath("/" + std::string(kMaxSdPath - 1, 'x')));
    CHECK(!validSdPath("/" + std::string(kMaxSdPath, 'x')));
    CHECK(decodeSdPath("%2f2412%2fTag+log.csv", true) == "/2412/Tag log.csv");
    CHECK(decodeSdPath("/file%23%26%2b.csv") == "/file#&+.csv");
    CHECK(decodeSdPath("/%252e%252e") == "/%2e%2e");  // never decode a second time
    CHECK(decodeSdPath("/%C3%A9t%C3%A9.csv") == "/été.csv");
    CHECK(!decodeSdPath("/%2fa"));
    CHECK(!decodeSdPath("%2f%2fa", true));
    for (const auto uri : {"/%2e%2e/x", "/%2Ehidden", "/a/%2E", "/a/%5C", "/%00", "/%0d%0a",
                           "/file%20", "/file%2e", "/%80", "/%7f", "/%", "/%0", "/%gg", "/a%3Ab"}) {
        CHECK(!decodeSdPath(uri));
    }
    return 0;
}
