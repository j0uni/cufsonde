// SPDX-License-Identifier: GPL-3.0-or-later
// Host test for the pure part of the HTTP component and the stub provider.
// Build: see scripts/cuf-test.sh.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <variant>

#include "../stub/stub_provider.hpp"
#include "cuf/http_request.hpp"

using namespace cuf::http;

namespace {
int checks = 0;

void check(bool ok, const char* what, int line) {
    ++checks;
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        std::exit(1);
    }
}
#define CHECK(x) check((x), #x, __LINE__)

const ControlCommand* command(const std::variant<ControlCommand, ControlError>& v) {
    return std::get_if<ControlCommand>(&v);
}
const ControlError* error(const std::variant<ControlCommand, ControlError>& v) {
    return std::get_if<ControlError>(&v);
}
}  // namespace

int main() {
    // JSON well-formedness
    CHECK(json_is_object(R"({})"));
    CHECK(json_is_object(" {\"a\":[1,2.5e-3,true,false,null,\"x\\n\\u00e4\"],\"b\":{\"c\":-0}} \n"));
    CHECK(!json_is_object(""));
    CHECK(!json_is_object("[]"));
    CHECK(!json_is_object(R"({"a":1,})"));
    CHECK(!json_is_object(R"({"a":01})"));
    CHECK(!json_is_object(R"({"a":1} x)"));
    CHECK(!json_is_object(R"({'a':1})"));
    CHECK(!json_is_object(R"({"a":"\x"})"));
    CHECK(!json_is_object("{\"a\":\"line\nbreak\"}"));
    CHECK(!json_is_object(R"({"a":NaN})"));
    CHECK(!json_is_object(R"({"a":{"a":{"a":{"a":{"a":{"a":{"a":{"a":{"a":1}}}}}}}}})"));
    CHECK(json_is_object(R"({"a":{"a":{"a":{"a":{"a":{"a":{"a":{"a":1}}}}}}}})"));

    // control commands
    {
        const auto scan = parse_control(R"({"cmd":"scan"})");
        CHECK(command(scan) && command(scan)->kind == ControlKind::Scan);
        const auto next = parse_control(R"( { "cmd" : "receive" } )");
        CHECK(command(next) && command(next)->kind == ControlKind::Receive &&
              !command(next)->channel && !command(next)->freq_mhz);
        const auto ch = parse_control(R"({"cmd":"receive","channel":2})");
        CHECK(command(ch) && command(ch)->channel == 2 && !command(ch)->type);
        const auto tune = parse_control(R"({"type":"DFM","freq":403.5,"cmd":"receive"})");
        CHECK(command(tune) && command(tune)->freq_mhz == 403.5 &&
              command(tune)->type == SondeType::Dfm && !command(tune)->channel);
        CHECK(command(parse_control(R"({"cmd":"spectrum"})"))->kind == ControlKind::Spectrum);
        CHECK(command(parse_control(R"({"cmd":"reboot"})"))->kind == ControlKind::Reboot);

        const auto bad = parse_control(R"({"cmd":"scan")");
        CHECK(error(bad) && error(bad)->malformed);
        const auto unknown = parse_control(R"({"cmd":"format"})");
        CHECK(error(unknown) && !error(unknown)->malformed && error(unknown)->field == "cmd");
        CHECK(error(parse_control(R"({})"))->field == "cmd");
        CHECK(error(parse_control(R"({"cmd":"scan","channel":1})"))->field == "channel");
        CHECK(error(parse_control(R"({"cmd":"receive","channel":0})"))->field == "channel");
        CHECK(error(parse_control(R"({"cmd":"receive","channel":1.5})"))->field == "channel");
        CHECK(error(parse_control(R"({"cmd":"receive","channel":51})"))->field == "channel");
        CHECK(error(parse_control(R"({"cmd":"receive","channel":"2"})"))->field == "channel");
        CHECK(error(parse_control(R"({"cmd":"receive","freq":403.5})"))->field == "type");
        CHECK(error(parse_control(R"({"cmd":"receive","type":"RS41"})"))->field == "freq");
        CHECK(error(parse_control(R"({"cmd":"receive","freq":433.0,"type":"RS41"})"))->field == "freq");
        CHECK(error(parse_control(R"({"cmd":"receive","freq":403,"type":"iMet"})"))->field == "type");
        CHECK(error(parse_control(R"({"cmd":"receive","channel":1,"freq":403,"type":"RS41"})")));
        CHECK(error(parse_control(R"({"cmd":"scan","extra":true})"))->field == "extra");
        CHECK(error(parse_control(R"({"cmd":"scan","cmd":"reboot"})"))->field == "cmd");
        CHECK(error(parse_control(R"({"cmd":null})"))->field == "cmd");
    }
    for (const auto type : {SondeType::Rs41, SondeType::Rs92, SondeType::Dfm, SondeType::M10,
                            SondeType::M20, SondeType::M10M20, SondeType::Mp3h}) {
        CHECK(sonde_type_from(to_string(type)) == type);
    }

    // write guards
    CHECK(is_json_content_type("application/json"));
    CHECK(is_json_content_type("Application/JSON; charset=utf-8"));
    CHECK(!is_json_content_type("text/plain"));
    CHECK(!is_json_content_type("application/x-www-form-urlencoded"));
    CHECK(!is_json_content_type(""));
    CHECK(bearer_token("Bearer abc123") == "abc123");
    CHECK(bearer_token("bearer  abc ") == "abc");
    CHECK(bearer_token("Basic abc").empty());
    CHECK(bearer_token("").empty());
    CHECK(constant_time_equal("secret-token", "secret-token"));
    CHECK(!constant_time_equal("secret-token", "secret-tokeN"));
    CHECK(!constant_time_equal("secret", "secret-token"));
    CHECK(!constant_time_equal("", "x"));

    CHECK(origin_matches_host("", "192.168.4.1"));
    CHECK(origin_matches_host("http://192.168.4.1", "192.168.4.1"));
    CHECK(origin_matches_host("http://192.168.4.1:80", "192.168.4.1"));
    CHECK(origin_matches_host("http://CUFSonde.local", "cufsonde.local"));
    CHECK(origin_matches_host("http://localhost:5173", "localhost:5173"));
    CHECK(origin_matches_host("http://[fe80::1]:8080", "[fe80::1]:8080"));
    CHECK(!origin_matches_host("http://evil.example", "192.168.4.1"));
    CHECK(!origin_matches_host("http://192.168.4.1:8080", "192.168.4.1"));
    CHECK(!origin_matches_host("https://192.168.4.1", "192.168.4.1"));
    CHECK(!origin_matches_host("null", "192.168.4.1"));
    CHECK(!origin_matches_host("http://192.168.4.1", ""));

    CHECK(host_is_local("192.168.4.1"));
    CHECK(host_is_local("192.168.4.1:8080"));
    CHECK(host_is_local("cufsonde"));
    CHECK(host_is_local("cufsonde.local"));
    CHECK(host_is_local("rx.fritz.box"));
    CHECK(host_is_local("localhost:5173"));
    CHECK(host_is_local("[fe80::1]"));
    CHECK(!host_is_local(""));
    CHECK(!host_is_local("evil.example"));
    CHECK(!host_is_local("192.168.4.1.evil.example"));
    CHECK(!host_is_local("local.evil.com"));
    CHECK(!host_is_local("a b"));

    // static paths
    {
        const auto root = classify_path("/");
        CHECK(root.status == PathStatus::Ok && root.path == "/index.html" && !root.immutable);
        const auto asset = classify_path("/assets/app.1a2b3c4d.js?v=1");
        CHECK(asset.status == PathStatus::Ok && asset.path == "/assets/app.1a2b3c4d.js" &&
              asset.immutable && asset.has_extension);
        const auto spa = classify_path("/hunt");
        CHECK(spa.status == PathStatus::Ok && !spa.has_extension);
        CHECK(classify_path("/a.b/c").has_extension == false);
        CHECK(classify_path("/../secret").status == PathStatus::Bad);
        CHECK(classify_path("/a/..%2f").status == PathStatus::Bad);
        CHECK(classify_path("/%2e%2e/x").status == PathStatus::Bad);
        CHECK(classify_path("/a\\b").status == PathStatus::Bad);
        CHECK(classify_path("//etc").status == PathStatus::Bad);
        CHECK(classify_path("relative").status == PathStatus::Bad);
        CHECK(classify_path(std::string("/") + std::string(200, 'a')).status == PathStatus::Bad);
        CHECK(classify_path(std::string("/a\0b", 4)).status == PathStatus::Bad);
    }
    CHECK(mime_type("/index.html") == "text/html; charset=utf-8");
    CHECK(mime_type("/assets/app.abc.JS") == "text/javascript; charset=utf-8");
    CHECK(mime_type("/x.bin") == "application/octet-stream");
    CHECK(mime_type("/noext") == "application/octet-stream");

    // responses
    CHECK(error_json("invalid", "bad \"x\"", "mqtt.port") ==
          R"({"error":{"code":"invalid","message":"bad \"x\"","field":"mqtt.port"}})");
    CHECK(error_json("busy", "later") == R"({"error":{"code":"busy","message":"later"}})");
    CHECK(json_is_object(error_json("a", std::string("tab\tnul\x01", 8))));
    CHECK(format_sse(EventKind::Sonde, 7, "{\"a\":\n1}") == "event: sonde\nid: 7\ndata: {\"a\": 1}\n\n");

    CHECK(is_binary_content_type("application/octet-stream") && is_binary_content_type("Application/Octet-Stream; x=1"));
    CHECK(!is_binary_content_type("") && !is_binary_content_type("application/x-www-form-urlencoded") &&
          !is_binary_content_type("text/plain") && !is_binary_content_type("multipart/form-data; boundary=x"));

    // stub provider honours the contract shapes
    {
        StubProvider stub;
        CHECK(json_is_object(stub.state_json()));
        CHECK(json_is_object(stub.config_json()));
        CHECK(stub.config_json().find("password\"") == std::string::npos);
        CHECK(!stub.spectrum_json());
        CHECK(stub.write_allowed(""));
        stub.token = "bench-token-123";
        CHECK(!stub.write_allowed(""));
        CHECK(!stub.write_allowed("bench-token-124"));
        CHECK(stub.write_allowed("bench-token-123"));
        CHECK(stub.state_json().find("\"tokenRequired\":true") != std::string::npos);
        CHECK(stub.config_json().find("bench-token-123") == std::string::npos);

        const auto parsed = parse_control(R"({"cmd":"spectrum"})");
        CHECK(stub.control(*command(parsed)).code == ResultCode::Ok);
        const auto update_check = parse_control(R"({"cmd":"update_check"})");
        const auto update_install = parse_control(R"({"cmd":"update_install"})");
        CHECK(command(update_check) && command(update_check)->kind == ControlKind::UpdateCheck);
        CHECK(command(update_install) && command(update_install)->kind == ControlKind::UpdateInstall);
        CHECK(stub.control(*command(update_check)).code == ResultCode::NotSupported);
        CHECK(stub.control(*command(update_install)).code == ResultCode::NotSupported);
        CHECK(!command(parse_control(R"({"cmd":"update_install","channel":1})")));
        CHECK(stub.spectrum_json() && json_is_object(*stub.spectrum_json()));
        ControlCommand far;
        far.kind = ControlKind::Receive;
        far.channel = 9;
        CHECK(stub.control(far).code == ResultCode::Invalid);
        CHECK(stub.commands.size() == 1);
        CHECK(stub.apply_config(R"({"mqtt":{"port":0}})").result.field == "mqtt.port");
        CHECK(stub.patches.empty());
        CHECK(stub.apply_config(R"({"wifi":{"networks":[]}})").restart_required);
        stub.busy = true;
        CHECK(stub.apply_config("{}").result.code == ResultCode::Busy);
    }

    std::printf("CUFSonde HTTP request validation: %d assertions passed\n", checks);
    return 0;
}
