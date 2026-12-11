#
# "main" pseudo-component makefile.
#
# (Uses default behaviour of compiling all source files in directory, adding 'include' to include path.)

ifeq ($(BOARD),pishock-2023)
CFLAGS += -DUARTSWITCHCON_LED_GPIO=2 -DUARTSWITCHCON_PHONE -DUARTSWITCHCON_PRO_CONTROLLER
COMPONENT_EMBED_TXTFILES := controller.html vice-city.txt san-andreas.txt
endif
