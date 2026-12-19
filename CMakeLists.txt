cmake_minimum_required(VERSION 4.0.0)

set(CMAKE_CXX_STANDARD 20)
option(BUILD_SHARED_LIBS "" OFF)
option(WITH_ZLIB "" OFF)

if (UNIX)
	add_definitions(-D__LINUX__)
endif(UNIX)

if (${BUILD_SHARED_LIBS})
	add_definitions(-DHTTP_DLL)
endif()

project(HTTP VERSION 1.18.0)

add_library(
	${PROJECT_NAME}
	src/HttpBuilder.cpp
	src/HttpParser.cpp
	src/HttpUtility.cpp
	src/HttpParserException.cpp
)

if (DEFINED ENV{MARCH} AND NOT "$ENV{MARCH}" STREQUAL "")
	target_compile_options(${PROJECT_NAME} PRIVATE -march=$ENV{MARCH})
endif()	

if (NOT TARGET JSON)
	add_subdirectory(JSON)
endif()

add_subdirectory(3rdparty)

target_include_directories(
	${PROJECT_NAME} PUBLIC
	include
)

target_link_libraries(
	${PROJECT_NAME} PUBLIC
	JSON
)

if (${WITH_ZLIB})
	target_link_libraries(
		${PROJECT_NAME} PUBLIC
		zlibstatic
	)

	add_definitions(-D__WITH_ZLIB__)
endif()

install(
	TARGETS ${PROJECT_NAME}
	ARCHIVE DESTINATION lib
	LIBRARY DESTINATION lib
	RUNTIME DESTINATION dll
)

install(DIRECTORY include DESTINATION .)
