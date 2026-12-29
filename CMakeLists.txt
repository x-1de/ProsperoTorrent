cmake_minimum_required(VERSION 3.22)
project(ProsperoTorrent C CXX)

# PT_WORK is filled by scripts/install-deps.sh. The PS5 build uses the SDK's
# toolchain file (scripts/build.sh passes it), which is how it is detected here.
set(PT_WORK "${CMAKE_SOURCE_DIR}/.work" CACHE PATH "Dependency directory")
option(PT_SANITIZE "Address and undefined behaviour sanitizers (PC build)" OFF)
if(CMAKE_TOOLCHAIN_FILE MATCHES "prospero")
  set(PT_PS5 ON)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

if(PT_PS5)
  set(DEPS "${PT_WORK}/ps5")
  set(PLATFORM_SOURCES platform/ps5/platform_ps5.cpp platform/ps5/thread_stack.c platform/ps5/compat.c)
  set(CACERT "${PT_WORK}/downloads/cacert.pem")
else()
  set(DEPS "${PT_WORK}/host")
  set(PLATFORM_SOURCES platform/posix/platform_posix.cpp)
  set(CACERT "")  # the PC uses the system's certificate store
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(GEN "${CMAKE_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${GEN}")
set(ASSETS
  /=webui/index.html /app.js=webui/app.js /i18n.js=webui/i18n.js /style.css=webui/style.css
  /navigation.js=controller/navigation.js /icon.png=packaging/icon0.png)
set(ASSET_ARGS "")
set(ASSET_FILES "")
foreach(a ${ASSETS})
  string(REPLACE "=" ";" kv ${a})
  list(GET kv 0 url)
  list(GET kv 1 path)
  list(APPEND ASSET_ARGS "${url}=${CMAKE_SOURCE_DIR}/${path}")
  list(APPEND ASSET_FILES "${CMAKE_SOURCE_DIR}/${path}")
endforeach()
add_custom_command(OUTPUT "${GEN}/assets.cpp"
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/embed.py assets "${GEN}/assets.cpp" ${ASSET_ARGS}
  DEPENDS ${ASSET_FILES} scripts/embed.py VERBATIM)
add_custom_command(OUTPUT "${GEN}/blobs.cpp"
  COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/embed.py blob "${GEN}/blobs.cpp"
          pt_icon_png=${CMAKE_SOURCE_DIR}/packaging/icon0.png pt_cacert_pem=${CACERT}
  DEPENDS packaging/icon0.png scripts/embed.py VERBATIM)

add_library(miniz STATIC "${PT_WORK}/src/miniz/miniz.c")
target_include_directories(miniz SYSTEM PUBLIC "${PT_WORK}/src/miniz")
target_compile_definitions(miniz PUBLIC MINIZ_NO_ARCHIVE_WRITING_APIS MINIZ_NO_ZLIB_COMPATIBLE_NAMES _LARGEFILE64_SOURCE=1)

add_library(torrentlib STATIC IMPORTED)
set_target_properties(torrentlib PROPERTIES
  IMPORTED_LOCATION "${DEPS}/lib/libtorrent-rasterbar.a"
  INTERFACE_INCLUDE_DIRECTORIES "${DEPS}/include;${PT_WORK}/src/boost_1_88_0"  # imported: treated as system headers
  # must match how install-deps.sh built the library (see its libtorrent-rasterbar.pc)
  INTERFACE_COMPILE_DEFINITIONS "BOOST_ASIO_NO_DEPRECATED;BOOST_SYSTEM_USE_UTF8;TORRENT_ABI_VERSION=100;TORRENT_DISABLE_STREAMING;TORRENT_USE_OPENSSL;TORRENT_USE_LIBCRYPTO;TORRENT_SSL_PEERS;OPENSSL_NO_SSL2")

# Everything except main(), so the tests link the same code.
add_library(ptcore STATIC
  core/util.cpp config/config.cpp storage/sandbox.cpp storage/gap_guard.cpp torrent/engine.cpp
  installer/zip.cpp installer/elf_check.cpp installer/installer.cpp
  networking/auth.cpp networking/server.cpp
  diagnostics/log.cpp diagnostics/run_state.cpp
  platform/common/lan.cpp platform/common/tile.cpp core/media_tile.cpp core/update.cpp ${PLATFORM_SOURCES}
  "${GEN}/assets.cpp" "${GEN}/blobs.cpp")
target_include_directories(ptcore PUBLIC "${CMAKE_SOURCE_DIR}")
target_include_directories(ptcore SYSTEM PUBLIC "${PT_WORK}/include")
target_compile_definitions(ptcore PUBLIC CPPHTTPLIB_OPENSSL_SUPPORT)
target_compile_options(ptcore PRIVATE -Wall -Wextra)
set_source_files_properties(storage/gap_guard.cpp PROPERTIES COMPILE_DEFINITIONS _FILE_OFFSET_BITS=64)
# libtorrent's writes go through storage/gap_guard.cpp
foreach(f ftruncate pwrite pwritev)
  if(PT_PS5)
    target_link_options(ptcore INTERFACE "-Wl,--wrap=${f}")
  else()
    target_link_options(ptcore INTERFACE "-Wl,--wrap=${f}64")
  endif()
endforeach()
if(PT_PS5)
  target_link_libraries(ptcore PUBLIC torrentlib "${DEPS}/lib/libssl.a" "${DEPS}/lib/libcrypto.a" miniz)
else()
  target_link_libraries(ptcore PUBLIC torrentlib ssl crypto miniz pthread)
  if(PT_SANITIZE)
    target_compile_options(ptcore PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(ptcore PUBLIC -fsanitize=address,undefined)
  endif()
endif()

add_executable(prosperotorrent core/main.cpp)
target_link_libraries(prosperotorrent PRIVATE ptcore)
if(PT_PS5)
  set_target_properties(prosperotorrent PROPERTIES OUTPUT_NAME "ProsperoTorrent.elf")
  target_link_options(prosperotorrent PRIVATE -Wl,--wrap=pthread_create -Wl,--gc-sections)
  # start-up check that looks up everything the program above imports
  add_custom_command(OUTPUT "${GEN}/check_imports.h"
    COMMAND python3 "${CMAKE_SOURCE_DIR}/scripts/list_imports.py" "$<TARGET_FILE:prosperotorrent>" "${GEN}/check_imports.h"
    DEPENDS prosperotorrent scripts/list_imports.py)
  add_executable(ptcheck diagnostics/ps5_check.c "${GEN}/check_imports.h")
  target_include_directories(ptcheck PRIVATE "${GEN}")
  target_compile_options(ptcheck PRIVATE -Wall -Wextra)
  set_target_properties(ptcheck PROPERTIES OUTPUT_NAME "ProsperoTorrent-check.elf")
else()
  enable_testing()
  add_executable(unit_tests tests/unit_tests.cpp)
  target_link_libraries(unit_tests PRIVATE ptcore)
  add_test(NAME unit COMMAND unit_tests)
  add_executable(test_seeder tests/seeder.cpp)
  target_link_libraries(test_seeder PRIVATE torrentlib ssl crypto pthread)
endif()
