cmake_minimum_required(VERSION 3.20)
project(ecliptic CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL2 REQUIRED sdl2)
pkg_check_modules(UNICORN REQUIRED unicorn)
pkg_check_modules(JPEG REQUIRED libjpeg)
find_package(ZLIB REQUIRED)

file(GLOB ECLIPTIC_SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_executable(ecliptic ${ECLIPTIC_SOURCES})
target_include_directories(ecliptic PRIVATE src ${SDL2_INCLUDE_DIRS} ${JPEG_INCLUDE_DIRS} ${UNICORN_INCLUDE_DIRS})
target_link_directories(ecliptic PRIVATE ${SDL2_LIBRARY_DIRS} ${UNICORN_LIBRARY_DIRS} ${JPEG_LIBRARY_DIRS})
if(MINGW)
  # Static libjpeg: MSYS2's libturbojpeg.dll imports _putenv_s, which Windows XP's msvcrt.dll lacks.
  find_library(JPEG_STATIC NAMES libjpeg.a HINTS ${JPEG_LIBRARY_DIRS} REQUIRED)
  set(JPEG_LIBRARIES ${JPEG_STATIC})
endif()
target_link_libraries(ecliptic PRIVATE ${JPEG_LIBRARIES} ${SDL2_LIBRARIES} ${UNICORN_LIBRARIES} ZLIB::ZLIB)
if(WIN32)
  target_link_libraries(ecliptic PRIVATE winmm comdlg32 ole32 shell32)
else()
  target_compile_definitions(ecliptic PRIVATE _stricmp=strcasecmp _strnicmp=strncasecmp _fseeki64=fseeko _ftelli64=ftello)
endif()
target_compile_options(ecliptic PRIVATE -Wall -Wno-unused-parameter -Wno-unused-function)
target_compile_definitions(ecliptic PRIVATE SDL_MAIN_HANDLED)
if(MINGW)
  # Static C++ runtime: two DLLs fewer to ship, and only the parts Ecliptic uses are linked in.
  # MSYS2's libstdc++-6.dll imports GetDynamicTimeZoneInformation (std::chrono time zones),
  # which Windows XP lacks.
  target_link_options(ecliptic PRIVATE -mconsole -static-libgcc -static-libstdc++)
endif()
