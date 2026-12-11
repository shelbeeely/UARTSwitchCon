#
# This is a project Makefile. It is assumed the directory this Makefile resides in is a
# project subdirectory.
#

PROJECT_NAME := OpenSwitchPad

# The OTA endpoint accepts only images packaged for this PiShock layout.
PROJECT_VER := pishock-ota-$(shell git rev-parse --short=12 HEAD 2>/dev/null || echo local)

include $(IDF_PATH)/make/project.mk
