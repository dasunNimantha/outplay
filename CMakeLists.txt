cmake_minimum_required(VERSION 3.16)
project(outplay C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)

# LG webOS TV:  tools/package.sh  (cmake -B build-tv -DOUTPLAY_WEBOS=ON -DCMAKE_TOOLCHAIN_FILE=<sdk>/share/buildroot/toolchainfile.cmake)
# Host tests:   cmake -B build-host && cmake --build build-host && ctest --test-dir build-host
option(OUTPLAY_WEBOS "Build for LG webOS (TV)" OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)

# FFmpeg 5.0 public headers, for the host tests (codec ids and parameters only).
set(FFMPEG_INCLUDE ${CMAKE_SOURCE_DIR}/third_party/ffmpeg-5.0/include)
set_source_files_properties(third_party/cJSON.c tests/stb_image_impl.c PROPERTIES COMPILE_OPTIONS "-w")
find_package(PkgConfig REQUIRED)

if(OUTPLAY_WEBOS)
  # The FFmpeg Outplay ships (tools/build-ffmpeg.sh), not the TV's: each webOS version has a different
  # one, or none.
  set(BUNDLED_FFMPEG ${CMAKE_SOURCE_DIR}/build-ffmpeg/install)
  if(NOT EXISTS ${BUNDLED_FFMPEG}/lib/libavformat_outplay.so)
    message(FATAL_ERROR "Run tools/build-ffmpeg.sh first: it builds the FFmpeg the package carries")
  endif()
  add_executable(outplay
    src/main.c src/app.c src/platform_webos.c src/tv_settings_webos.c src/usb_access_webos.c src/root_exec_webos.c src/net_share_webos.c src/capabilities_webos.c
    src/core/util.c src/core/xml.c src/core/http.c src/core/url.c src/core/resume.c
    src/library/entries.c src/library/local.c src/library/hidden.c src/library/upnp.c src/library/sources.c src/library/thumbnail.c src/library/picture.c src/library/lyrics.c src/library/vfs.c src/library/media_open.c src/library/share_relay.c
    src/ui/gfx.c src/ui/theme.c src/ui/font.c src/ui/keys.c src/ui/icons.c src/ui/artwork.c src/ui/images.c src/ui/browser.c src/ui/source_form.c src/ui/viewer.c src/ui/player_screen.c src/ui/settings.c src/ui/settings_pages.c src/ui/slideshow_music.c src/ui/subtitle_draw.c
    src/player/player.c src/player/media_info.c src/player/video_decoder.c src/player/video_frames.c src/player/subtitles.c src/player/spectrum.c src/player/pipeline.cpp
    third_party/cJSON.c)
  target_compile_definitions(outplay PRIVATE OUTPLAY_WEBOS=1)
  target_include_directories(outplay PRIVATE ${BUNDLED_FFMPEG}/include
    ${CMAKE_SYSROOT}/usr/include/glib-2.0 ${CMAKE_SYSROOT}/usr/lib/glib-2.0/include)
  set(FFMPEG_LIBS avformat avcodec avutil swresample swscale)
  foreach(library ${FFMPEG_LIBS})
    target_link_libraries(outplay PRIVATE ${BUNDLED_FFMPEG}/lib/lib${library}_outplay.so)
  endforeach()
  # SMB and NFS without root (tools/build-deps.sh)
  set(NET_DEPS ${CMAKE_SOURCE_DIR}/build-deps/tv)
  if(NOT EXISTS ${NET_DEPS}/lib/libsmb2.a)
    message(FATAL_ERROR "Run tools/build-deps.sh tv first: it builds libsmb2 and libnfs")
  endif()
  target_include_directories(outplay PRIVATE ${NET_DEPS}/include)
  target_link_libraries(outplay PRIVATE ${NET_DEPS}/lib/libsmb2.a ${NET_DEPS}/lib/libnfs.a)
  target_link_libraries(outplay PRIVATE SDL2 GLESv2 wayland-client luna-service2 playerAPIs glib-2.0 dl pthread m)
  # LG's libraries' own dependencies are on the TV, not in the SDK sysroot. The bundled FFmpeg is found
  # in the package's lib/ folder.
  target_link_options(outplay PRIVATE -Wl,--as-needed -Wl,--allow-shlib-undefined -static-libgcc)
  set_target_properties(outplay PROPERTIES SKIP_BUILD_RPATH TRUE) # no laptop paths in the binary
  target_link_options(outplay PRIVATE "LINKER:-rpath,\$ORIGIN/lib")
  add_custom_command(TARGET outplay POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets $<TARGET_FILE_DIR:outplay>/assets)
else()
  # Laptop preview: the real UI with a stand-in player (tools/preview.sh). Needs SDL2 and FFmpeg
  # development files for SDL windows and HTTP (DLNA, posters).
  pkg_check_modules(PREVIEW IMPORTED_TARGET sdl2 libavformat libavcodec libswscale libavutil)
  if(PREVIEW_FOUND)
    add_executable(outplay-preview
      src/main.c src/app.c src/platform_desktop.c src/tv_settings_desktop.c src/usb_access_desktop.c src/net_share_desktop.c src/capabilities_desktop.c
      src/core/util.c src/core/xml.c src/core/http.c src/core/url.c src/core/resume.c
      src/library/entries.c src/library/local.c src/library/hidden.c src/library/upnp.c src/library/sources.c src/library/thumbnail.c src/library/picture.c src/library/lyrics.c src/library/vfs.c src/library/media_open.c src/library/share_relay.c
      src/ui/gfx.c src/ui/theme.c src/ui/font.c src/ui/keys.c src/ui/icons.c src/ui/artwork.c src/ui/images.c src/ui/browser.c src/ui/source_form.c src/ui/viewer.c src/ui/player_screen.c src/ui/settings.c src/ui/settings_pages.c src/ui/slideshow_music.c src/ui/subtitle_draw.c
      src/player/subtitles.c src/player/spectrum.c src/player/video_frames.c tools/preview/preview_player.c
      third_party/cJSON.c)
    target_include_directories(outplay-preview PRIVATE ${CMAKE_SOURCE_DIR}/build-deps/host/include)
    target_link_libraries(outplay-preview PRIVATE PkgConfig::PREVIEW ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libsmb2.a
      ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libnfs.a pthread m dl)
    add_custom_command(TARGET outplay-preview POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets $<TARGET_FILE_DIR:outplay-preview>/assets)
  endif()
  # The real player against a stand-in pipeline (tests/fake_pipeline.c), to check what it feeds the TV:
  #   FAKE_PIPELINE_AUDIO=out.ac3 FAKE_PIPELINE_PAYLOAD=load.json build-host/player_harness file.mkv
  pkg_check_modules(HARNESS IMPORTED_TARGET sdl2 libavformat libavcodec libavutil libswresample)
  if(HARNESS_FOUND)
    add_executable(player_harness tests/player_harness.c tests/fake_pipeline.c
      src/player/player.c src/player/media_info.c src/player/video_decoder.c src/player/video_frames.c src/player/subtitles.c src/player/spectrum.c
      src/core/util.c src/core/url.c src/library/vfs.c src/library/sources.c src/library/media_open.c src/library/share_relay.c src/capabilities_desktop.c third_party/cJSON.c)
    target_include_directories(player_harness PRIVATE ${CMAKE_SOURCE_DIR}/build-deps/host/include)
    target_link_libraries(player_harness PRIVATE PkgConfig::HARNESS ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libsmb2.a
      ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libnfs.a pthread m dl)
    # The same player over a stand-in that keeps time, driven by a script (tests/player_requests.py)
    add_executable(player_script tests/player_script.c tests/paced_pipeline.c
      src/player/player.c src/player/media_info.c src/player/video_decoder.c src/player/video_frames.c src/player/subtitles.c src/player/spectrum.c
      src/core/util.c src/core/url.c src/library/vfs.c src/library/sources.c src/library/media_open.c src/library/share_relay.c src/capabilities_desktop.c third_party/cJSON.c)
    target_include_directories(player_script PRIVATE ${CMAKE_SOURCE_DIR}/build-deps/host/include)
    target_link_libraries(player_script PRIVATE PkgConfig::HARNESS ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libsmb2.a
      ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libnfs.a pthread m dl)
    # The video decoder helper, built for the laptop: the harness finds it next to itself, as Outplay
    # does on the TV (where tools/build-vdec.sh builds it for aarch64).
    add_executable(outplay-vdec src/vdec/outplay_vdec.c src/player/video_frames.c)
    target_link_libraries(outplay-vdec PRIVATE PkgConfig::HARNESS pthread)
    add_dependencies(player_harness outplay-vdec)
    # A slideshow's music through the real player
    add_executable(slideshow_music_tests tests/slideshow_music_tests.c tests/fake_pipeline.c src/ui/slideshow_music.c src/ui/settings.c
      src/player/player.c src/player/media_info.c src/player/video_decoder.c src/player/video_frames.c src/player/subtitles.c src/player/spectrum.c
      src/library/entries.c src/library/local.c src/library/hidden.c src/library/upnp.c src/library/vfs.c src/library/sources.c src/library/media_open.c src/library/share_relay.c
      src/core/util.c src/core/url.c src/core/xml.c src/core/http.c src/core/resume.c src/capabilities_desktop.c third_party/cJSON.c)
    target_include_directories(slideshow_music_tests PRIVATE ${CMAKE_SOURCE_DIR}/build-deps/host/include)
    target_link_libraries(slideshow_music_tests PRIVATE PkgConfig::HARNESS ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libsmb2.a
      ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libnfs.a pthread m dl)
    # Photos through the real loader: HEIC (tiled, rotated), AVIF (needs libswscale: the preview's packages)
    if(PREVIEW_FOUND)
    add_executable(picture_tests tests/picture_tests.c tests/stb_image_impl.c src/library/picture.c src/library/media_open.c src/library/vfs.c
      src/library/sources.c src/core/util.c src/core/url.c third_party/cJSON.c)
    target_include_directories(picture_tests PRIVATE ${CMAKE_SOURCE_DIR}/build-deps/host/include)
    target_link_libraries(picture_tests PRIVATE PkgConfig::HARNESS PkgConfig::PREVIEW ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libsmb2.a
      ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libnfs.a pthread m dl)
    endif()
  endif()
  enable_testing()
  add_executable(player_tests tests/player_tests.c src/player/media_info.c src/player/video_frames.c src/player/subtitles.c src/player/spectrum.c src/core/util.c
    src/ui/settings.c third_party/cJSON.c)
  target_include_directories(player_tests PRIVATE ${FFMPEG_INCLUDE})
  target_link_libraries(player_tests PRIVATE pthread m)
  add_test(NAME player_tests COMMAND player_tests)
  # The tests cover upnp.c's parsers; http_fetch (FFmpeg's HTTP) is stubbed out.
  add_executable(library_tests tests/library_tests.c tests/http_stub.c src/core/util.c src/core/url.c src/core/xml.c
    src/core/resume.c src/library/entries.c src/library/local.c src/library/hidden.c src/library/upnp.c src/library/sources.c src/library/lyrics.c
    src/library/vfs.c third_party/cJSON.c)
  target_include_directories(library_tests PRIVATE ${CMAKE_SOURCE_DIR}/build-deps/host/include)
  target_link_libraries(library_tests PRIVATE ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libsmb2.a ${CMAKE_SOURCE_DIR}/build-deps/host/lib/libnfs.a pthread m)
  add_test(NAME library_tests COMMAND library_tests)
  add_executable(vfs_tests tests/vfs_tests.c src/library/share_relay.c src/library/vfs.c src/library/sources.c src/core/util.c src/core/url.c third_party/cJSON.c)
  target_include_directories(vfs_tests PRIVATE ${CMAKE_SOURCE_DIR}/build-deps/host/include)
  target_link_libraries(vfs_tests PRIVATE pthread m)
  add_test(NAME vfs_tests COMMAND vfs_tests)
  if(TARGET slideshow_music_tests)
    add_test(NAME slideshow_music_tests COMMAND slideshow_music_tests)
  endif()
  if(TARGET picture_tests)
    add_test(NAME picture_tests COMMAND picture_tests ${CMAKE_SOURCE_DIR}/tests/pictures)
  endif()
  # Generated clips of each kind through the real player and the stand-in pipeline (needs ffmpeg).
  if(HARNESS_FOUND)
    find_package(Python3 COMPONENTS Interpreter)
    if(Python3_FOUND)
      foreach(part tv-routes high10 decoded-here track-choices)
        add_test(NAME player_regression_${part}
                 COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/regression.py $<TARGET_FILE:player_harness> ${part})
        set_tests_properties(player_regression_${part} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
      endforeach()
      add_test(NAME player_requests COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/player_requests.py
        $<TARGET_FILE:player_script> $<TARGET_FILE:player_harness>)
      set_tests_properties(player_requests PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
    endif()
  endif()
endif()
