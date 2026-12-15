#pragma once

#define IDI_APP 1
#define IDR_ACCEL 100

#define IDD_SETTINGS 200
#define IDC_AUTOCOPY 201
#define IDC_AUTOSAVE 202
#define IDC_FOLDER 203
#define IDC_BROWSE 204
#define IDC_TRAY 205
#define IDC_HOTKEY 206
#define IDC_FORMAT 207
#define IDC_HOTKEYNOTE 208

#define CM_NEW 1000
#define CM_MODE 1001
#define CM_DELAY 1002
#define CM_T_PEN 1010  // CM_T_PEN + tool index, see the Tool enum in main.cpp
#define CM_T_HIGHLIGHT 1011
#define CM_T_ARROW 1012
#define CM_T_RECT 1013
#define CM_T_TEXT 1014
#define CM_T_PIXELATE 1015
#define CM_T_CROP 1016
#define CM_COLOR 1020
#define CM_SIZE 1021
#define CM_UNDO 1030
#define CM_REDO 1031
#define CM_COPY 1032
#define CM_SAVE 1033
#define CM_MORE 1034
#define CM_OPEN 1035
#define CM_SETTINGS 1036
#define CM_ZOOMFIT 1037
#define CM_ZOOM100 1038
#define CM_ZOOMIN 1039
#define CM_ZOOMOUT 1040
#define CM_ABOUT 1041
#define CM_EXIT 1042
#define CM_SHOW 1043
#define CM_MODE_0 1050    // + mode
#define CM_DELAY_0 1060   // + delay index
#define CM_COLOR_0 1070   // + palette index
#define CM_SIZE_0 1080    // + size index
#define CM_CAPTURE_0 1090 // + mode, capture right away (tray menu)
