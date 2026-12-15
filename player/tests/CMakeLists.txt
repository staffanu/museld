find_package(Catch2 3 REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(FLAC REQUIRED flac++)

add_executable(museld-tests
    ReedSolomonTest.cpp
    BchDecoderTest.cpp
    FilterSimdParityTest.cpp
    InputProbeTest.cpp
    Eia608DecoderTest.cpp
    NtscCadenceTrackerTest.cpp
    PalCadenceTrackerTest.cpp
    DtsSyncDetectorTest.cpp
    PrefetchingInputReaderTest.cpp
    SrtParserTest.cpp
    SubtitleDiscoveryTest.cpp
    DisplayGeometryTest.cpp
    PositionSearchTest.cpp
    VideoFileTimelineTest.cpp
    DiscSignatureTest.cpp
    MuseDiscCodeTest.cpp
    MuseDiscTocTest.cpp
    SubcodeDecoderTest.cpp
    CdGraphicsTest.cpp
    LdfInputReaderTest.cpp
    HttpByteSourceTest.cpp
    ParallelOggFlacReaderTest.cpp
    MenuTest.cpp
    BrowserPartsTest.cpp
    ../src/ui/Menu.cpp
    ../src/ui/TextEntry.cpp
    ../src/ui/PositionEntry.cpp
    ../src/ui/DirectoryListing.cpp
    ../src/ui/SavedState.cpp
    ../src/PositionSearch.cpp
    ../src/VideoFileTimeline.cpp
    ../src/signature/DiscSignature.cpp
    ../src/muse/DiscCode.cpp
    ../src/muse/DiscToc.cpp
    ../src/subtitles/Eia608Decoder.cpp
    ../src/bch/BchDecoder.cpp
    ../src/InputProbe.cpp
    ../src/input/ByteSource.cpp
    ../src/input/HttpByteSource.cpp
    ../src/input/EthadcByteSource.cpp
    ../src/input/InputReaderFactory.cpp
    ../src/input/LdsInputReader.cpp
    ../src/input/LdfInputReader.cpp
    ../src/input/ParallelOggFlacReader.cpp
    ../src/input/PrefetchingInputReader.cpp
    ../src/input/PreparedInput.cpp
    ../src/sdtv/NtscCadenceTracker.cpp
    ../src/sdtv/PalCadenceTracker.cpp
    ../src/subtitles/SrtParser.cpp
    ../src/subtitles/SubtitleDiscovery.cpp
    ../src/DisplayGeometry.cpp
)

target_include_directories(museld-tests PRIVATE ../src ${FLAC_INCLUDE_DIRS}
    ../third_party/httplib ../third_party)

target_link_options(museld-tests PRIVATE "-L/usr/local/lib")
target_link_libraries(museld-tests
    PRIVATE Catch2::Catch2WithMain
    PRIVATE ac3rf
    PRIVATE ${FLAC_LINK_LIBRARIES}
)
if(WIN32)
    target_link_libraries(museld-tests PRIVATE ws2_32) # cpp-httplib
endif()

include(CTest)
include(Catch)
catch_discover_tests(museld-tests)
