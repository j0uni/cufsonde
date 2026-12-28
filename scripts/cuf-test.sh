#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# New firmware (firmware/components, host build). A test named <name>_test.cpp is linked with
# the platform-independent sources listed for it below.
fw=firmware
fwflags="-std=c++20 -Wall -Wextra -Werror -I$fw/components/core/include -I$fw/components/radio/include -I$fw/components/decoders/include -I$fw/test/support"
fw_test() {
  name=$1; shift
  # shellcheck disable=SC2086
  c++ $fwflags "$fw/test/${name}_test.cpp" "$@" -o "$tmp/fw-$name-test"
  "$tmp/fw-$name-test"
}
for t in scan control manifest provision wifi; do
  fw_test "cuf_$t"
done
fw_test telemetry "$fw/components/core/src/telemetry.cpp" "$fw/components/core/src/feed_text.cpp"
fw_test gnss "-I$fw/components/gnss/include" "$fw/components/gnss/src/nmea.cpp"
fw_test radio "$fw/components/decoders/src/rx_session.cpp"
fw_test receiver "-I$fw/components/receiver/include" "$fw/components/decoders/src/rx_session.cpp" "$fw/components/receiver/src/receiver.cpp" "$fw/components/receiver/src/spectrum.cpp"
fw_test sx127x "-I$fw/components/board/include" "$fw/components/radio/src/sx127x_core.cpp"

node test/cuf_provision_web_test.mjs

# Needs a Python with esptool (this one, $CUF_ESPTOOL_PYTHON, PlatformIO's or ESP-IDF's).
python3 test/cuf_fw_package_test.py

node test/cuf_hunt_test.mjs
node test/cuf_phone_gps_test.mjs
# The landing estimate (web/src/predict.js).
node test/cuf_predict_test.mjs

# Firmware 0.2 UI: button gestures and status screen layout, host-compiled.
for t in ui_buttons ui_screens; do
  c++ -std=c++20 -Wall -Wextra -Werror -Ifirmware/components/ui/include -Ifirmware/components/board/include \
    "firmware/test/${t}_test.cpp" firmware/components/ui/src/canvas.cpp firmware/components/ui/src/screens.cpp \
    -o "$tmp/$t-test"
  "$tmp/$t-test"
done

# CUFSonde 0.2 settings, Wi-Fi state machine, MQTT control gate, USB provisioning (firmware/).
fwc=firmware/components
webline=$(node --input-type=module -e "import {encode} from './flasher/provision-codec.js';process.stdout.write(encode({ssid:'Käyttö|x',wifiPassword:'a=b c:d|e',name:'web-1',lat:'60.25',lon:'24.5',alt:'12',host:'broker.example.org',port:'8883',user:'u',mqttPassword:'p',prefix:'sond/web-1/',enabled:'1',backups:[{ssid:'Vara',password:'varaverkko1'}]}).trim())")
for t in config_json net_wifi_fsm net_control_gate net_provision; do
  c++ -std=c++20 -Wall -Wextra -Werror \
    -I"$fwc/core/include" -I"$fwc/config/include" -I"$fwc/config/src" -I"$fwc/net/include" -I"$fwc/net/src" \
    "firmware/test/${t}_test.cpp" "$fwc/config/src/json.cpp" "$fwc/config/src/settings.cpp" \
    "$fwc/net/src/wifi_fsm.cpp" "$fwc/net/src/provision_core.cpp" -o "$tmp/$t-test"
  if [ "$t" = net_provision ]; then "$tmp/$t-test" "$webline"; else "$tmp/$t-test"; fi
done

# SondeHub import (firmware/components/net/src/nearby_core.cpp): stream parser on a recorded
# answer, type mapping, request URL, nearest-24 selection, fetch schedule.
c++ -std=c++20 -Wall -Wextra -Werror -I"$fwc/core/include" -I"$fwc/net/include" -Ifirmware/test \
  firmware/test/net_nearby_test.cpp "$fwc/net/src/nearby_core.cpp" -o "$tmp/net-nearby-test"
"$tmp/net-nearby-test"

# CUFSonde 0.2 application (firmware/main, the parts without ESP-IDF includes): the state hub
# behind /api/state, the event stream and the display; PUT /api/config merge and the split
# into live and restart-required changes; one command routing for HTTP, MQTT and buttons; the
# decoder registry. A decoder added to components/decoders/src/decoder_set.cpp is picked up
# by the find below.
app_inc="-I$fwc/core/include -I$fwc/gnss/include -I$fwc/feeds/include -I$fwc/orbits/include -I$fwc/prediction/include -I$fwc/config/include -I$fwc/config/src -I$fwc/net/include -I$fwc/radio/include -I$fwc/decoders/include -I$fwc/receiver/include -I$fwc/ui/include -I$fwc/http/include -I$fwc/aprs/include -I$fwc/ota/include -I$fwc/board/include -Ifirmware/main -Ifirmware/test"
app_cfg_srcs="$fwc/config/src/json.cpp $fwc/config/src/settings.cpp firmware/main/convert.cpp"
# Every decoder source, as the firmware build takes them (glob in the component).
app_decoder_srcs=$(find "$fwc/decoders/src" -name '*.cpp' | sort)
app_test() {
  name=$1; shift
  # shellcheck disable=SC2086
  c++ -std=c++20 -Wall -Wextra -Werror $app_inc "firmware/test/app_${name}_test.cpp" $app_cfg_srcs "$@" -o "$tmp/app-$name-test"
  "$tmp/app-$name-test"
}
app_test state firmware/main/state_hub.cpp firmware/main/kml.cpp "$fwc/prediction/src/predict_api.cpp"
app_test config firmware/main/config_apply.cpp
app_test phone_files "$fwc/feeds/src/app_position_input.cpp" "$fwc/feeds/src/sd_path.cpp"
app_test book firmware/main/channel_book.cpp
app_test battery firmware/main/battery.cpp
app_test board firmware/main/board_choice.cpp
# CUF2 USB set-up (firmware/components/net/src/provision_cuf2.cpp) with the application's
# settings write behind it; CUF1 answers unchanged.
app_test cuf2 "-I$fwc/net/src" firmware/main/config_apply.cpp "$fwc/net/src/provision_cuf2.cpp" "$fwc/net/src/provision_core.cpp"
# shellcheck disable=SC2086
app_test command firmware/main/command_route.cpp $app_decoder_srcs

# CUFSonde 0.2 HTTP API: request validation of firmware/components/http and its stub provider,
# then the development mock against docs/API.md (the web UI and its browser test rely on it).
c++ -std=c++20 -Wall -Wextra -Werror -Ifirmware/components/http/include -Ifirmware/components/feeds/include \
  firmware/components/http/src/http_request.cpp firmware/components/http/test/http_request_test.cpp \
  -o "$tmp/http-test"
"$tmp/http-test"
node test/cuf_mock_api_test.mjs

# Further firmware test suites: every firmware/test/run-*-tests.sh (decoder support, decoders).
failed=
for suite in firmware/test/run-*-tests.sh; do "$suite" || failed="$failed $suite"; done
[ -z "$failed" ] || { echo "failed:$failed" >&2; exit 1; }

# CUFSonde 0.2 signed update (firmware/components/ota): policy and update sequence on a fake
# port; then a signing round trip with a throw-away key (scripts/fw-sign.py), checked by
# OpenSSL and, when an mbedTLS for the host is found, by the firmware's own verification code.
ota=firmware/components/ota
otaflags="-std=c++20 -Wall -Wextra -Werror -Ifirmware/components/core/include -I$ota/include -I$ota/src -Ifirmware/test"
# shellcheck disable=SC2086
c++ $otaflags firmware/test/ota_policy_test.cpp "$ota/src/ota_policy.cpp" "$ota/src/ota_update.cpp" -o "$tmp/ota-policy-test"
"$tmp/ota-policy-test"
# Local update over Wi-Fi (POST /api/firmware): image checks and install sequence.
# shellcheck disable=SC2086
c++ $otaflags firmware/test/local_update_test.cpp "$ota/src/local_update.cpp" -o "$tmp/local-update-test"
"$tmp/local-update-test"
if mbed=$(scripts/host-mbedtls.sh 2>"$tmp/host-mbedtls.log"); then
  # shellcheck disable=SC2086,SC2046
  c++ $otaflags $(echo "$mbed" | sed -n 1p) firmware/test/ota_verify_test.cpp "$ota/src/ota_policy.cpp" \
    "$ota/src/ota_update.cpp" "$ota/src/ota_verify.cpp" $(echo "$mbed" | sed -n 2p) -o "$tmp/ota-verify"
  python3 test/cuf_fw_sign_test.py "$tmp/ota-verify"
elif [ -n "${IDF_PATH:-}" ]; then
  cat "$tmp/host-mbedtls.log" >&2; echo "host build of ESP-IDF's mbedTLS failed" >&2; exit 1
else
  python3 test/cuf_fw_sign_test.py
fi
