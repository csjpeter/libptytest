# SPDX-License-Identifier: GPL-3.0-only
# Copyright (c) 2026 Peter Csaszar (Császár Péter)
# Created: 2026-12-03
# Writes the installed copy of a man page: the series suffix in its .TH section, compressed.
#
#   cmake -DSRC=<page> -DDST=<copy, without .gz> -DSUFFIX=<suffix> -P man-stage.cmake
# lintian wants the section of .TH to be the extension of the file name.
file(READ "${SRC}" _page)
string(REGEX REPLACE "(\n\\.TH +[^ \n]+ +[0-9])" "\\1${SUFFIX}" _page "\n${_page}")
string(SUBSTRING "${_page}" 1 -1 _page)
file(WRITE "${DST}" "${_page}")
execute_process(COMMAND gzip -9nf "${DST}" RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "could not compress ${DST}")
endif()
