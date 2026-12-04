idf_component_register()

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    set(OPUS_CACHE_DIR "${CMAKE_CURRENT_LIST_DIR}/../../.opus-cache")
    set(OPUS_CACHED_SRC "${OPUS_CACHE_DIR}/opus-1.5.2")
    set(OPUS_WIN_CACHE  "${CMAKE_CURRENT_LIST_DIR}/../../../../build-win/_deps/opus_static-src")

    if(EXISTS "${OPUS_CACHED_SRC}/opus_sources.mk")
        set(OPUS_SRC_DIR "${OPUS_CACHED_SRC}")
    elseif(EXISTS "${OPUS_WIN_CACHE}/opus_sources.mk")
        set(OPUS_SRC_DIR "${OPUS_WIN_CACHE}")
    else()
        file(MAKE_DIRECTORY "${OPUS_CACHE_DIR}")
        set(OPUS_TARBALL "${OPUS_CACHE_DIR}/opus-1.5.2.tar.gz")
        message(STATUS "Downloading Xiph opus-1.5.2.tar.gz for ESP32 fixed-point build...")
        file(DOWNLOAD
            "https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz"
            "${OPUS_TARBALL}"
            TLS_VERIFY ON
            STATUS dl_status
        )
        list(GET dl_status 0 dl_code)
        if(NOT dl_code EQUAL 0)
            message(FATAL_ERROR "Failed to download opus-1.5.2.tar.gz: ${dl_status}")
        endif()
        file(ARCHIVE_EXTRACT INPUT "${OPUS_TARBALL}" DESTINATION "${OPUS_CACHE_DIR}")
        set(OPUS_SRC_DIR "${OPUS_CACHED_SRC}")
    endif()

    function(uhura_parse_opus_mk MK_FILE GROUP_NAME OUT_VAR)
        file(READ "${MK_FILE}" mk_raw)
        string(REPLACE "\\\r\n" " " mk_flat "${mk_raw}")
        string(REPLACE "\\\n"   " " mk_flat "${mk_flat}")
        string(REPLACE "\r\n"   "\n" mk_flat "${mk_flat}")
        string(REPLACE "\n"     ";" mk_lines "${mk_flat}")

        set(parsed_files "")
        foreach(line IN LISTS mk_lines)
            if(line MATCHES "^${GROUP_NAME}[ \t]*=[ \t]*(.*)$")
                set(rhs "${CMAKE_MATCH_1}")
                string(REGEX MATCHALL "[^ \t]+" tokens "${rhs}")
                foreach(tok IN LISTS tokens)
                    if(tok MATCHES "\\.c$")
                        list(APPEND parsed_files "${OPUS_SRC_DIR}/${tok}")
                    endif()
                endforeach()
                break()
            endif()
        endforeach()

        if(NOT parsed_files)
            message(FATAL_ERROR "Failed to parse ${GROUP_NAME} from ${MK_FILE}")
        endif()
        set(${OUT_VAR} "${parsed_files}" PARENT_SCOPE)
    endfunction()

    uhura_parse_opus_mk("${OPUS_SRC_DIR}/silk_sources.mk" "SILK_SOURCES"       OPUS_SILK_SRCS)
    uhura_parse_opus_mk("${OPUS_SRC_DIR}/silk_sources.mk" "SILK_SOURCES_FIXED" OPUS_SILK_FIXED_SRCS)
    uhura_parse_opus_mk("${OPUS_SRC_DIR}/celt_sources.mk" "CELT_SOURCES"       OPUS_CELT_SRCS)
    uhura_parse_opus_mk("${OPUS_SRC_DIR}/opus_sources.mk" "OPUS_SOURCES"       OPUS_CORE_SRCS)

    add_library(opus_esp_fixed STATIC
        "${CMAKE_CURRENT_LIST_DIR}/opus_static_scratch.c"
        ${OPUS_SILK_SRCS}
        ${OPUS_SILK_FIXED_SRCS}
        ${OPUS_CELT_SRCS}
        ${OPUS_CORE_SRCS}
    )

    target_include_directories(opus_esp_fixed
        PUBLIC
            "${OPUS_SRC_DIR}/include"
        PRIVATE
            "${CMAKE_CURRENT_LIST_DIR}"
            "${OPUS_SRC_DIR}"
            "${OPUS_SRC_DIR}/celt"
            "${OPUS_SRC_DIR}/silk"
            "${OPUS_SRC_DIR}/silk/fixed"
            "${OPUS_SRC_DIR}/dnn"
    )

    # Pure integer Fixed-Point + static PSRAM pseudostack -> ZERO VLAs & ZERO malloc!
    target_compile_definitions(opus_esp_fixed PRIVATE
        OPUS_BUILD
        FIXED_POINT=1
        DISABLE_FLOAT_API=1
        NONTHREADSAFE_PSEUDOSTACK=1
        CUSTOM_SUPPORT=1
        ENABLE_HARDENING=1
        HAVE_LRINT=1
        HAVE_LRINTF=1
    )

    target_compile_options(opus_esp_fixed PRIVATE
        -O2
        -Wno-maybe-uninitialized
        -Wno-unused-parameter
    )

    target_link_libraries(${COMPONENT_LIB} INTERFACE opus_esp_fixed m)
    target_include_directories(${COMPONENT_LIB} INTERFACE "${OPUS_SRC_DIR}/include")
endif()
