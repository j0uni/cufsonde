# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(SRCS "src/ota_policy.cpp" "src/ota_update.cpp" "src/ota_verify.cpp" "src/ota_esp.cpp"
                            "src/local_update.cpp" "src/local_update_esp.cpp"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "src"
                       PRIV_REQUIRES app_update esp_app_format esp_http_client esp_partition esp_timer
                                     mbedtls nvs_flash log)

idf_build_get_property(project_dir PROJECT_DIR)
file(GLOB public_key CONFIGURE_DEPENDS "${project_dir}/release-key.pub.pem")
if(CUF_OTA_TEST_PUBKEY)
    # The compile gate uses a temporary build and never changes the repository key.
    set(public_key "${CUF_OTA_TEST_PUBKEY}")
endif()
if(public_key AND EXISTS "${public_key}")
    file(READ "${public_key}" pem)
    if(NOT pem MATCHES "^-----BEGIN PUBLIC KEY-----" OR pem MATCHES "PRIVATE KEY")
        message(FATAL_ERROR "firmware/release-key.pub.pem must contain only the release public key.")
    endif()
    target_add_binary_data(${COMPONENT_LIB} "${public_key}" TEXT RENAME_TO cuf_release_key)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE CUF_HAS_RELEASE_KEY=1)
endif()
