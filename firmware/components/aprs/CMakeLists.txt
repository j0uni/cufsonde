# SPDX-License-Identifier: GPL-3.0-or-later
idf_component_register(SRCS "src/aprs_packet.cpp" "src/aprs_session.cpp" "src/aprs_socket.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES core
                       PRIV_REQUIRES lwip)
