#
# ESP32-C3 Wi-Fi -> UART bridge for UARTSwitchCon.
#
# Hosts a small web page over Wi-Fi and relays button/stick state to a
# separate ESP32-WROOM-32D (running the firmware in ../../ESP32) over a
# wired UART link, using the same wire protocol as
# AVR/source/firmware/utils/client.py. The C3 never talks Bluetooth to the
# Switch - see the top-level README for why.
#

cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(UARTSwitchConBridge)
