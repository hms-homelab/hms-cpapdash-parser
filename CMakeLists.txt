cmake_minimum_required(VERSION 3.16)
project(cpapdash_parser VERSION 12.15.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(cpapdash_parser STATIC
    src/EDFFile.cpp
    src/EDFParser.cpp
    src/EDFParser_BRP.cpp
    src/EDFParser_PLD.cpp
    src/EDFParser_SAD.cpp
    src/EDFParser_EVE.cpp
    src/EDFParser_CSL.cpp
    src/OximetryCsv.cpp
    src/EDFParser_STR.cpp
    src/EDFWriter.cpp
    src/ISessionParser.cpp
    src/Models.cpp
    src/DesatDetector.cpp
    src/VLDParser.cpp
    src/O2RingSParser.cpp
    src/AirSense11Summary.cpp
    src/AirSense11Settings.cpp
    src/AirSense11Pages.cpp
    src/AirSense11Request.cpp
    src/SleepIndex.cpp
    src/FlowEvents.cpp
    src/EdfRecordCount.cpp
    src/WallClock.cpp
    src/TherapyProfile.cpp
    src/ResventParser.cpp
)

target_include_directories(cpapdash_parser PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

# The parser's data files (platform SDD-067 D1: data/as11_selectors.json, the
# AirSense 11 selectors the cloud may ask for). A consumer pulling the parser
# with FetchContent reads them from here: ${CPAPDASH_PARSER_DATA_DIR}/...
set(CPAPDASH_PARSER_DATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/data"
    CACHE INTERNAL "hms-cpapdash-parser data files")

# std::filesystem: GCC < 9 and Clang < 9 need explicit linking
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9.0)
    target_link_libraries(cpapdash_parser PUBLIC stdc++fs)
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 9.0)
    target_link_libraries(cpapdash_parser PUBLIC c++fs)
endif()

# Lowenstein Prisma parser (optional, no extra dependencies)
option(CPAPDASH_PARSER_WITH_LOWENSTEIN "Build Lowenstein Prisma parser" OFF)

if(CPAPDASH_PARSER_WITH_LOWENSTEIN)
    target_sources(cpapdash_parser PRIVATE
        src/PrismaParser.cpp
        src/PrismaParser_Events.cpp
        src/PrismaParser_Signals.cpp
        src/PrismaCardWriter.cpp
    )
    target_compile_definitions(cpapdash_parser PUBLIC CPAPDASH_WITH_LOWENSTEIN=1)
endif()

# A prisma LINE's therapy.pdat read while the machine is still writing it
# (ingest SDD-068 D8). Optional and OFF by default because it needs zlib: the
# WebAssembly and hms-cpap builds stay as they are until they turn it on.
option(CPAPDASH_PARSER_WITH_PDAT_STREAM "Build the live therapy.pdat reader (needs zlib)" OFF)
if(CPAPDASH_PARSER_WITH_PDAT_STREAM)
    find_package(ZLIB REQUIRED)
    target_sources(cpapdash_parser PRIVATE src/PrismaPdatStream.cpp)
    target_link_libraries(cpapdash_parser PUBLIC ZLIB::ZLIB)
    target_compile_definitions(cpapdash_parser PUBLIC CPAPDASH_WITH_PDAT_STREAM=1)
endif()

# Philips Respironics PRS1 parser (optional, no extra dependencies) -- see
# sdlc/sdd/002, format in docs/PHILIPS_FORMAT.md.
option(CPAPDASH_PARSER_WITH_PHILIPS "Build Philips Respironics PRS1 parser" OFF)

if(CPAPDASH_PARSER_WITH_PHILIPS)
    target_sources(cpapdash_parser PRIVATE
        src/PhilipsParser.cpp
        src/PhilipsParser_Chunks.cpp
        src/PhilipsParser_Summary.cpp
        src/PhilipsParser_Events.cpp
        src/PhilipsParser_Waveform.cpp
        src/PhilipsBleCard.cpp
    )
    target_compile_definitions(cpapdash_parser PUBLIC CPAPDASH_WITH_PHILIPS=1)
endif()

# Sefam S.Box parser (optional, no extra dependencies) -- see sdlc/sdd/005.
option(CPAPDASH_PARSER_WITH_SEFAM "Build Sefam S.Box parser" OFF)

if(CPAPDASH_PARSER_WITH_SEFAM)
    target_sources(cpapdash_parser PRIVATE
        src/SefamIni.cpp
        src/SefamParser.cpp
        src/SefamParser_Channels.cpp
        src/SefamParser_Events.cpp
    )
    target_compile_definitions(cpapdash_parser PUBLIC CPAPDASH_WITH_SEFAM=1)
endif()

# BMC / React Health Luna parser (optional, no extra dependencies) -- SDD-007,
# format in docs/BMC_FORMAT.md.
option(CPAPDASH_PARSER_WITH_BMC "Build BMC / React Health Luna parser" OFF)

if(CPAPDASH_PARSER_WITH_BMC)
    target_sources(cpapdash_parser PRIVATE src/BmcParser.cpp src/BmcG3x.cpp)
    target_compile_definitions(cpapdash_parser PUBLIC CPAPDASH_WITH_BMC=1)
endif()

# Command-line tools. Off by default: nothing consumes the library through them.
option(CPAPDASH_PARSER_BUILD_TOOLS "Build the command-line tools" OFF)

if(CPAPDASH_PARSER_BUILD_TOOLS AND CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    if(CPAPDASH_PARSER_WITH_SEFAM)
        # Reads a Sefam card and reports what the parser made of it. SDD-005 §8
        # asks for exactly this against a donor card.
        add_executable(sefam_probe tools/sefam_probe.cpp)
        target_link_libraries(sefam_probe cpapdash_parser)
    endif()
    if(CPAPDASH_PARSER_WITH_BMC)
        # Reads a BMC card and reports what the parser made of it (SDD-007 gate 2).
        add_executable(bmc_probe tools/bmc_probe.cpp)
        target_link_libraries(bmc_probe cpapdash_parser)
    endif()
    # Reads a Resvent iBreeze card and reports what the parser made of it (SDD-016).
    add_executable(resvent_probe tools/resvent_probe.cpp)
    target_link_libraries(resvent_probe cpapdash_parser)

    # Measures the flow-derived apnea detector against a machine that reports its
    # own apneas (SDD-006 §6). A tool and not a test: tests never run on a real
    # person's therapy data.
    add_executable(flow_events_validate tools/flow_events_validate.cpp)
    target_link_libraries(flow_events_validate cpapdash_parser)
endif()

# Tests
option(CPAPDASH_PARSER_BUILD_TESTS "Build tests" OFF)
if(CPAPDASH_PARSER_BUILD_TESTS AND CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    enable_testing()
    find_package(GTest REQUIRED)

    set(TEST_SOURCES
        tests/test_edf_file.cpp
        tests/test_brp_checkpoints.cpp
        tests/test_eve_multiblock.cpp
        tests/test_csl_cheyne_stokes.cpp
        tests/test_event_classification.cpp
        tests/test_models.cpp
        tests/test_vld_parser.cpp
        tests/test_o2ring_s_parser.cpp
        tests/test_airsense11_summary.cpp
        tests/test_airsense11_settings.cpp
        tests/test_airsense11_pages.cpp
        tests/test_airsense11_request.cpp
        tests/test_o2ring_csv.cpp
        tests/test_str_family.cpp
        tests/test_desat_detector.cpp
        tests/test_detect_manufacturer.cpp
        tests/test_sleep_index.cpp
        tests/test_event_indexes.cpp
        tests/test_breath_analysis.cpp
        tests/test_edf_record_count.cpp
        tests/test_edf_writer.cpp
        tests/test_str_record_writer.cpp
        tests/test_str_whole_writer.cpp
        tests/test_flow_events.cpp
        tests/test_wall_clock.cpp
        tests/test_resvent.cpp
    )
    if(CPAPDASH_PARSER_WITH_LOWENSTEIN)
        list(APPEND TEST_SOURCES tests/test_prisma.cpp)
        list(APPEND TEST_SOURCES tests/test_prisma_channels.cpp)
        list(APPEND TEST_SOURCES tests/test_prisma_live.cpp)
        list(APPEND TEST_SOURCES tests/test_prisma_writer.cpp)
    endif()
    if(CPAPDASH_PARSER_WITH_SEFAM)
        list(APPEND TEST_SOURCES tests/test_sefam_ini.cpp)
        list(APPEND TEST_SOURCES tests/test_sefam_channels.cpp)
        list(APPEND TEST_SOURCES tests/test_sefam.cpp)
    endif()
    if(CPAPDASH_PARSER_WITH_BMC)
        list(APPEND TEST_SOURCES tests/test_bmc.cpp)
        list(APPEND TEST_SOURCES tests/test_bmc_g3x.cpp)
    endif()
    if(CPAPDASH_PARSER_WITH_PDAT_STREAM)
        list(APPEND TEST_SOURCES tests/test_prisma_pdat_stream.cpp)
    endif()
    if(CPAPDASH_PARSER_WITH_PHILIPS)
        list(APPEND TEST_SOURCES tests/test_philips.cpp)
        list(APPEND TEST_SOURCES tests/test_philips_ble_card.cpp)
    endif()

    add_executable(run_tests ${TEST_SOURCES})
    target_link_libraries(run_tests cpapdash_parser GTest::GTest GTest::Main)
    # ctest runs the binary from the BUILD directory while a developer running
    # ./run_tests by hand is usually at the repository root, so a fixture path
    # relative to either one alone passes in one place and fails in the other.
    target_compile_definitions(run_tests PRIVATE
        CPAPDASH_PARSER_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME parser_tests COMMAND run_tests)
endif()
