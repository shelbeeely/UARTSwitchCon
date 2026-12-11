# PiShock 2023 uses GPIO2 for the status LED and exposes the phone controller.
CFLAGS += -DUARTSWITCHCON_LED_GPIO=2 -DUARTSWITCHCON_PHONE -DUARTSWITCHCON_PRO_CONTROLLER
COMPONENT_EMBED_TXTFILES := controller.html vice-city.txt san-andreas.txt
