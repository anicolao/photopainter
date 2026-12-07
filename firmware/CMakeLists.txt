cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The image's own version (esp_app_desc_t.version) is FW_VERSION, so after a
# rollback the failed image's version can be compared with the manifest's.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS main/app.h)
file(STRINGS main/app.h fw_line REGEX "^#define FW_VERSION ")
string(REGEX REPLACE ".*\"(.*)\".*" "\\1" PROJECT_VER "${fw_line}")
project(photopainter)
