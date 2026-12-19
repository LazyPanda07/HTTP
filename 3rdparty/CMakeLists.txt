cmake_minimum_required(VERSION 4.0.0)

project(3rdparty)

if (NOT TARGET zlib AND ${WITH_ZLIB})
	add_subdirectory(zlib)
endif()
