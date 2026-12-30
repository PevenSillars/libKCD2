project(RecipeJump LANGUAGES CXX)

find_package(minhook CONFIG REQUIRED)

add_library(${PROJECT_NAME} SHARED "${CMAKE_CURRENT_SOURCE_DIR}/../src/plugin.cpp")
target_precompile_headers(${PROJECT_NAME} PRIVATE "${RE_BUILDENV}/PCH.h")
target_compile_definitions(${PROJECT_NAME} PRIVATE _ITERATOR_DEBUG_LEVEL=0 WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(${PROJECT_NAME} PRIVATE /utf-8 /W4 /wd4819 /wd4100)
target_include_directories(${PROJECT_NAME} PRIVATE
    ${RE_ROOT}/include ${RE_ROOT}/include/CryEngine/CryCommon)
target_link_libraries(${PROJECT_NAME} PRIVATE kcd_re minhook::minhook)
