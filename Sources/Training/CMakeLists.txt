# The training course's server (Server.h), built as a static library against
# ZeroSpades' own ENet (Sources/ENet) and zlib. Gui/TrainingHost.cpp runs it on
# a thread of the game; nothing else ships with it.

file(GLOB TRAINING_SERVER_SOURCES CONFIGURE_DEPENDS
	"${CMAKE_CURRENT_SOURCE_DIR}/*.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/*.h")

add_library(training_server STATIC ${TRAINING_SERVER_SOURCES})

target_include_directories(training_server
	PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
	PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../ENet/include")
if(ZLIB_INCLUDE_DIR)
	target_include_directories(training_server PRIVATE "${ZLIB_INCLUDE_DIR}")
endif()
target_link_libraries(training_server PUBLIC ${ZLIB_LIBRARIES})

set_target_properties(training_server PROPERTIES
	CXX_STANDARD 17
	CXX_STANDARD_REQUIRED ON
	FOLDER libs)

find_package(Threads REQUIRED)
target_link_libraries(training_server PUBLIC Threads::Threads)

if(WIN32)
	# windows.h's min/max macros, and MSVC's _s deprecations.
	target_compile_definitions(training_server PRIVATE
		_WIN32_WINNT=0x0601
		NOMINMAX
		WIN32_LEAN_AND_MEAN
		_CRT_SECURE_NO_WARNINGS)
	target_link_libraries(training_server PUBLIC ws2_32 winmm)
endif()

if(MSVC)
	target_compile_options(training_server PRIVATE /W3 /utf-8 /permissive- /Zc:__cplusplus /Zc:preprocessor)
endif()

# The server's headless test (Server/test/training_server_test.cpp): built on
# request, `cmake --build . --target training_server_test`, and run by CTest.
file(GLOB TRAINING_TEST_ENET "${CMAKE_CURRENT_SOURCE_DIR}/../ENet/*.c")
add_executable(training_server_test EXCLUDE_FROM_ALL
	"${CMAKE_CURRENT_SOURCE_DIR}/../../Server/test/training_server_test.cpp"
	${TRAINING_TEST_ENET})
target_include_directories(training_server_test PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}/.."
	"${CMAKE_CURRENT_SOURCE_DIR}/../ENet/include")
target_link_libraries(training_server_test PRIVATE training_server)
set_target_properties(training_server_test PROPERTIES
	CXX_STANDARD 17
	CXX_STANDARD_REQUIRED ON
	FOLDER tests)
if(WIN32)
	target_compile_definitions(training_server_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
		_CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS)
endif()
add_test(NAME training_server COMMAND training_server_test)

# The Tower Defense store's catalogue, and the store on a real server: an
# empty world ticking (a regression this pair exists for), then one player
# buying a gun with Zedcreds. Built like the server test above, on request and
# run by CTest.
foreach(test_name store_catalog store_server)
	add_executable(${test_name}_test EXCLUDE_FROM_ALL
		"${CMAKE_CURRENT_SOURCE_DIR}/../../Server/test/${test_name}_test.cpp"
		${TRAINING_TEST_ENET})
	target_include_directories(${test_name}_test PRIVATE
		"${CMAKE_CURRENT_SOURCE_DIR}/.."
		"${CMAKE_CURRENT_SOURCE_DIR}/../ENet/include")
	target_link_libraries(${test_name}_test PRIVATE training_server)
	set_target_properties(${test_name}_test PROPERTIES
		CXX_STANDARD 17
		CXX_STANDARD_REQUIRED ON
		FOLDER tests)
	if(WIN32)
		target_compile_definitions(${test_name}_test PRIVATE NOMINMAX
			WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS)
	endif()
	add_test(NAME ${test_name} COMMAND ${test_name}_test)
endforeach()

# The key a server's extension list is remembered under (Client/ServerExtensionKey.cpp,
# through ServerExtensionLog.h): built on request, run by CTest, like the tests above.
add_executable(server_extension_key_test EXCLUDE_FROM_ALL
	"${CMAKE_CURRENT_SOURCE_DIR}/../../Server/test/server_extension_key_test.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/../Client/ServerExtensionKey.cpp")
target_include_directories(server_extension_key_test PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}/..")
set_target_properties(server_extension_key_test PROPERTIES
	CXX_STANDARD 17
	CXX_STANDARD_REQUIRED ON
	FOLDER tests)
if(WIN32)
	target_compile_definitions(server_extension_key_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
		_CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME server_extension_key COMMAND server_extension_key_test)

# The horde brain (Horde.cpp): waves, the flow field and the build veto, on a
# SolidMap built by hand. Also on request, also run by CTest.
add_executable(horde_test EXCLUDE_FROM_ALL
	"${CMAKE_CURRENT_SOURCE_DIR}/../../Server/test/horde_test.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/Horde.cpp")
target_include_directories(horde_test PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${CMAKE_CURRENT_SOURCE_DIR}/..")
set_target_properties(horde_test PROPERTIES
	CXX_STANDARD 17
	CXX_STANDARD_REQUIRED ON
	FOLDER tests)
if(WIN32)
	target_compile_definitions(horde_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
		_CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME horde COMMAND horde_test)
