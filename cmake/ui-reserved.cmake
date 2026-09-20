# Fails when a control reads or writes a reserved or padding byte of a state (include/libdesktop/ui/controls.h): every
# byte of state a kind keeps is a field named for it. Run it in script mode:
#
#   cmake -DROOT=<repository> -P ui-reserved.cmake

cmake_minimum_required(VERSION 3.20)

if(NOT DEFINED ROOT)
	message(FATAL_ERROR "ui-reserved: ROOT is required")
endif()

file(GLOB files RELATIVE "${ROOT}" "${ROOT}/src/ui/controls/*.c" "${ROOT}/src/ui/controls/*.h")
set(failures "")
foreach(file IN LISTS files)
	file(STRINGS "${ROOT}/${file}" lines REGEX "(\\.|->)(reserved[0-9]*|padding)([^A-Za-z0-9_]|$)")
	foreach(line IN LISTS lines)
		string(STRIP "${line}" line)
		string(APPEND failures "\n  ${file}: ${line}")
	endforeach()
endforeach()
list(LENGTH files checked)
if(checked EQUAL 0)
	message(FATAL_ERROR "ui-reserved: no control sources under ${ROOT}/src/ui/controls")
endif()
if(NOT failures STREQUAL "")
	message(FATAL_ERROR "ui-reserved: a control keeps state in a reserved or padding byte:${failures}")
endif()
message(STATUS "ui-reserved: ${checked} files checked")