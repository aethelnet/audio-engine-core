cmake_minimum_required(VERSION 3.20)
project(aethel_liquid_ode VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(PRODUCT_NAME "Aethel Liquid ODE")

# Step 1: Implementation Static Library
add_library(aethel_liquid_ode-impl STATIC aethel_liquid_ode.cpp)

target_include_directories(aethel_liquid_ode-impl PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include
    ${CLAP_INCLUDE_DIR}
)
set_target_properties(aethel_liquid_ode-impl PROPERTIES POSITION_INDEPENDENT_CODE ON)

if (AETHEL_HAS_CLAP_WRAPPER)
    target_include_directories(aethel_liquid_ode-impl PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/clap-wrapper/include
    )
    target_compile_definitions(aethel_liquid_ode-impl PUBLIC AETHEL_HAS_CLAP_WRAPPER=1)
    target_link_libraries(aethel_liquid_ode-impl PUBLIC clap clap-wrapper-extensions)

    # Assemble CLAP + VST3 using clap-wrapper
    make_clapfirst_plugins(
        TARGET_NAME aethel_liquid_ode
        IMPL_TARGET aethel_liquid_ode-impl
        OUTPUT_NAME "${PRODUCT_NAME}"
        ENTRY_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/aethel_liquid_ode_entry.cpp"
        BUNDLE_IDENTIFIER "org.aethel.audio.liquid-ode"
        BUNDLE_VERSION ${PROJECT_VERSION}
        COPY_AFTER_BUILD FALSE
        PLUGIN_FORMATS CLAP VST3
        ASSET_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/assets"
    )

    add_custom_target(install_aethel_plugins
        COMMAND ${CMAKE_COMMAND} -E make_directory $ENV{HOME}/.vst3
        COMMAND ${CMAKE_COMMAND} -E make_directory $ENV{HOME}/.clap
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_BINARY_DIR}/plugins/assets/${PRODUCT_NAME}.vst3"
            "$ENV{HOME}/.vst3/${PRODUCT_NAME}.vst3"
        COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_BINARY_DIR}/plugins/assets/${PRODUCT_NAME}.clap"
            "$ENV{HOME}/.clap/${PRODUCT_NAME}.clap"
        DEPENDS aethel_liquid_ode_all
        COMMENT "Installing Aethel Liquid ODE to ~/.vst3 and ~/.clap"
    )
else()
    # Pure native CLAP module (zero external VST3/clap-wrapper dependency)
    add_library(aethel_liquid_ode_clap MODULE
        aethel_liquid_ode_entry.cpp
    )
    target_link_libraries(aethel_liquid_ode_clap PRIVATE aethel_liquid_ode-impl)
    target_include_directories(aethel_liquid_ode_clap PRIVATE ${CLAP_INCLUDE_DIR})

    set_target_properties(aethel_liquid_ode_clap PROPERTIES
        OUTPUT_NAME "${PRODUCT_NAME}"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins/assets"
    )
    if (APPLE)
        set_target_properties(aethel_liquid_ode_clap PROPERTIES
            BUNDLE TRUE
            BUNDLE_EXTENSION "clap"
            MACOSX_BUNDLE_INFO_STRING "${PRODUCT_NAME}"
            MACOSX_BUNDLE_GUI_IDENTIFIER "org.aethel.audio.liquid-ode"
            MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
            MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
        )
    else()
        set_target_properties(aethel_liquid_ode_clap PROPERTIES
            PREFIX ""
            SUFFIX ".clap"
        )
    endif()

    add_custom_target(install_aethel_plugins
        COMMAND ${CMAKE_COMMAND} -E make_directory $ENV{HOME}/.clap
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_BINARY_DIR}/plugins/assets/${PRODUCT_NAME}.clap"
            "$ENV{HOME}/.clap/${PRODUCT_NAME}.clap"
        DEPENDS aethel_liquid_ode_clap
        COMMENT "Installing Aethel Liquid ODE.clap to ~/.clap"
    )
endif()
