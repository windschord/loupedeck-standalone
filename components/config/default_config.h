/*
 * REQ-0043: the settings of a card without a config.json, and what "既定に戻す" installs: a demo that shows what the device can do.
 * Page 1 Home, 2 Music (Spotify), 3 PC (PC agent; the shortcuts are those of macOS), 4 House (MQTT examples).
 * Everything that needs an address is an example that reaches nothing: there is no MQTT broker, and the MAC address is a made-up
 * locally administered one. Checked by the host tests of config (valid, known icons, a label on every key), spotify and pclink (their
 * actions; not mqtt, wol and page).
 */
#pragma once

#define DEMO_GREEN "#4ADE80"    /* sound */
#define DEMO_BLUE  "#60A5FA"    /* PC */
#define DEMO_AMBER "#FBBF24"    /* house */
#define DEMO_RED   "#FB7185"    /* lock */
#define DEMO_GREY  "#A1A1AA"    /* pages */

/* ---- actions (JSON objects) ---- */
#define SPOTIFY(op)     "{\"type\":\"service\",\"service\":\"spotify\",\"op\":\"" op "\"}"
#define HOTKEY(keys)    "{\"type\":\"pc\",\"cmd\":\"hotkey\",\"keys\":[" keys "]}"
#define PC_MEDIA(act)   "{\"type\":\"pc\",\"cmd\":\"media\",\"action\":\"" act "\"}"
#define MQTT(topic, payload) "{\"type\":\"mqtt\",\"topic\":\"home/" topic "/set\",\"payload\":\"" payload "\"}"
#define WAKE_PC         "{\"type\":\"wol\",\"mac\":\"02:00:00:00:00:01\"}"
#define PAGE(delta)     "{\"type\":\"page\",\"delta\":" delta "}"

/* ---- keys: index, icon, icon colour, label, action ---- */
#define KEY_(i, icon, color, label, extra, action) \
    "{\"index\":" #i ",\"bg\":\"#181A20\",\"icon\":\"builtin:" icon "\",\"icon_color\":\"" color "\",\"label\":\"" label "\"," extra "\"action\":" action "}"
#define KEY(i, icon, color, label, action)    KEY_(i, icon, color, label, "", action)
#define TOGGLE(i, icon, color, label, action) KEY_(i, icon, color, label, "\"toggle\":true,", action)

/* The labels of the knobs fit into one line beside the frame: 46 px at 14 px (REQ-0056). */
/* ---- knobs (1 TL, 2 CL, 3 BL, 4 TR, 5 CR, 6 BR) ---- */
#define KNOB_(i, icon, color, label, rest) \
    "{\"index\":" #i ",\"bg\":\"#0C0D10\",\"icon\":\"builtin:" icon "\",\"icon_color\":\"" color "\",\"label\":\"" label "\"," rest "}"
#define KNOB(i, icon, color, label, cw, ccw, press) KNOB_(i, icon, color, label, "\"cw\":" cw ",\"ccw\":" ccw ",\"press\":" press)
#define KNOB2(i, icon, color, label, cw, ccw)       KNOB_(i, icon, color, label, "\"cw\":" cw ",\"ccw\":" ccw)
#define DIAL(i, icon, label, mode) \
    KNOB_(i, icon, DEMO_GREEN, label, "\"dial\":{\"type\":\"service_dial\",\"service\":\"spotify\",\"modes\":[{\"mode\":\"" mode "\"}]}")

#define DIAL_VOLUME(i) DIAL(i, "volume-2", "Vol", "volume")
#define DIAL_TRACK(i)  DIAL(i, "music", "Track", "track")
#define KNOB_ZOOM(i)   KNOB(i, "zoom-in", DEMO_BLUE, "Zoom", HOTKEY("\"cmd\",\"=\""), HOTKEY("\"cmd\",\"-\""), HOTKEY("\"cmd\",\"0\""))
#define KNOB_SCROLL(i) KNOB2(i, "arrow-up-down", DEMO_BLUE, "Scroll", HOTKEY("\"pagedown\""), HOTKEY("\"pageup\""))
#define KNOB_TABS(i)   KNOB2(i, "panels-top-left", DEMO_BLUE, "Tabs", HOTKEY("\"ctrl\",\"tab\""), HOTKEY("\"ctrl\",\"shift\",\"tab\""))
#define KNOB_PAGE(i)   KNOB2(i, "layers", DEMO_GREY, "Page", PAGE("1"), PAGE("-1"))

#define KEY_COPY(i)    KEY(i, "copy", DEMO_BLUE, "Copy", HOTKEY("\"cmd\",\"c\""))
#define KEY_PASTE(i)   KEY(i, "clipboard-paste", DEMO_BLUE, "Paste", HOTKEY("\"cmd\",\"v\""))
#define KEY_UNDO(i)    KEY(i, "undo-2", DEMO_BLUE, "Undo", HOTKEY("\"cmd\",\"z\""))
#define KEY_LOCK(i)    KEY(i, "lock", DEMO_RED, "Lock", HOTKEY("\"ctrl\",\"cmd\",\"q\""))
#define KEY_PREV(i)    KEY(i, "skip-back", DEMO_GREEN, "Prev", SPOTIFY("prev"))
#define KEY_PLAY(i)    TOGGLE(i, "play", DEMO_GREEN, "Play", SPOTIFY("play_pause"))
#define KEY_NEXT(i)    KEY(i, "skip-forward", DEMO_GREEN, "Next", SPOTIFY("next"))
#define KEY_SHUFFLE(i) TOGGLE(i, "shuffle", DEMO_GREEN, "Shuffle", SPOTIFY("shuffle"))
#define KEY_LIGHT(i)   TOGGLE(i, "lightbulb", DEMO_AMBER, "Light", MQTT("light", "TOGGLE"))
#define KEY_FAN(i)     TOGGLE(i, "fan", DEMO_AMBER, "Fan", MQTT("fan", "TOGGLE"))
#define KEY_WAKE(i)    KEY(i, "monitor", DEMO_AMBER, "Wake PC", WAKE_PC)

static const char DEFAULT_CONFIG[] =
    "{\"brightness\":6,\"history\":10,\"active_page\":0,\"mqtt\":{\"uri\":\"\"},\"pages\":["
    "{\"name\":\"Home\",\"keys\":["
        KEY_PREV(0) "," KEY_PLAY(1) "," KEY_NEXT(2) "," KEY_SHUFFLE(3) ","
        KEY_COPY(4) "," KEY_PASTE(5) "," KEY_UNDO(6) ","
        KEY(7, "camera", DEMO_BLUE, "Capture", HOTKEY("\"cmd\",\"shift\",\"4\"")) ","
        KEY_LIGHT(8) "," KEY_FAN(9) "," KEY_WAKE(10) "," KEY_LOCK(11)
    "],\"knobs\":["
        DIAL_VOLUME(1) "," DIAL_TRACK(2) "," KNOB_ZOOM(3) "," KNOB_SCROLL(4) "," KNOB_TABS(5) "," KNOB_PAGE(6)
    "]},"
    "{\"name\":\"Music\",\"keys\":["
        "{\"index\":0,\"bg\":\"#181A20\",\"icon_color\":\"" DEMO_GREEN "\",\"action\":{\"type\":\"service\",\"service\":\"spotify\",\"op\":\"now_playing\",\"caption\":\"title\"}},"
        KEY_PREV(1) "," KEY_PLAY(2) "," KEY_NEXT(3) "," KEY_SHUFFLE(4) ","
        TOGGLE(5, "repeat", DEMO_GREEN, "Repeat", SPOTIFY("repeat")) ","
        KEY(6, "volume-1", DEMO_GREEN, "Vol -", SPOTIFY("volume_down")) "," KEY(7, "volume-2", DEMO_GREEN, "Vol +", SPOTIFY("volume_up")) ","
        KEY(8, "list-music", DEMO_GREEN, "Tracks", SPOTIFY("track_list_page"))
    "],\"knobs\":["
        DIAL_VOLUME(1) "," DIAL_TRACK(2) "," DIAL(3, "list-music", "Lists", "playlist") ","
        DIAL(4, "timer", "Seek", "seek") "," DIAL(5, "monitor-speaker", "Player", "device") "," KNOB_PAGE(6)
    "]},"
    "{\"name\":\"PC\",\"keys\":["
        KEY_COPY(0) "," KEY_PASTE(1) "," KEY(2, "scissors", DEMO_BLUE, "Cut", HOTKEY("\"cmd\",\"x\"")) "," KEY_UNDO(3) ","
        KEY(4, "save", DEMO_BLUE, "Save", HOTKEY("\"cmd\",\"s\"")) "," KEY(5, "search", DEMO_BLUE, "Find", HOTKEY("\"cmd\",\"f\"")) ","
        KEY(6, "square-plus", DEMO_BLUE, "New tab", HOTKEY("\"cmd\",\"t\"")) ","
        KEY(7, "square-x", DEMO_BLUE, "Close", HOTKEY("\"cmd\",\"w\"")) ","
        TOGGLE(8, "volume-x", DEMO_GREEN, "Mute", PC_MEDIA("mute")) ","
        KEY(9, "zoom-in", DEMO_BLUE, "Zoom +", HOTKEY("\"cmd\",\"=\"")) "," KEY(10, "zoom-out", DEMO_BLUE, "Zoom -", HOTKEY("\"cmd\",\"-\"")) ","
        KEY_LOCK(11)
    "],\"knobs\":["
        KNOB(1, "speaker", DEMO_GREEN, "PC vol", PC_MEDIA("vol_up"), PC_MEDIA("vol_down"), PC_MEDIA("mute")) ","
        DIAL_TRACK(2) "," KNOB_ZOOM(3) "," KNOB_SCROLL(4) "," KNOB_TABS(5) "," KNOB_PAGE(6)
    "]},"
    "{\"name\":\"House\",\"keys\":["
        KEY_LIGHT(0) "," TOGGLE(1, "lamp-desk", DEMO_AMBER, "Desk", MQTT("desk", "TOGGLE")) "," KEY_FAN(2) ","
        TOGGLE(3, "tv", DEMO_AMBER, "TV", MQTT("tv", "TOGGLE")) ","
        KEY(4, "sunrise", DEMO_AMBER, "Morning", MQTT("scene", "morning")) "," KEY(5, "moon", DEMO_AMBER, "Night", MQTT("scene", "night")) ","
        KEY(6, "door-open", DEMO_AMBER, "Away", MQTT("scene", "away")) "," KEY_WAKE(7) ","
        TOGGLE(8, "blinds", DEMO_AMBER, "Blinds", MQTT("blinds", "TOGGLE")) "," TOGGLE(9, "air-vent", DEMO_AMBER, "AC", MQTT("ac", "TOGGLE"))
    "],\"knobs\":["
        KNOB2(1, "lightbulb", DEMO_AMBER, "Dim", MQTT("light/level", "+5"), MQTT("light/level", "-5")) ","
        KNOB2(2, "thermometer", DEMO_AMBER, "Temp", MQTT("ac/temperature", "+1"), MQTT("ac/temperature", "-1")) ","
        KNOB2(3, "blinds", DEMO_AMBER, "Blinds", MQTT("blinds/position", "+10"), MQTT("blinds/position", "-10")) ","
        DIAL_VOLUME(4) "," DIAL_TRACK(5) "," KNOB_PAGE(6)
    "]}]}";

/* only for the text above */
#undef DEMO_GREEN
#undef DEMO_BLUE
#undef DEMO_AMBER
#undef DEMO_RED
#undef DEMO_GREY
#undef SPOTIFY
#undef HOTKEY
#undef PC_MEDIA
#undef MQTT
#undef WAKE_PC
#undef PAGE
#undef KEY_
#undef KEY
#undef TOGGLE
#undef KNOB_
#undef KNOB
#undef KNOB2
#undef DIAL
#undef DIAL_VOLUME
#undef DIAL_TRACK
#undef KNOB_ZOOM
#undef KNOB_SCROLL
#undef KNOB_TABS
#undef KNOB_PAGE
#undef KEY_COPY
#undef KEY_PASTE
#undef KEY_UNDO
#undef KEY_LOCK
#undef KEY_PREV
#undef KEY_PLAY
#undef KEY_NEXT
#undef KEY_SHUFFLE
#undef KEY_LIGHT
#undef KEY_FAN
#undef KEY_WAKE
