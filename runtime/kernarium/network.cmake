# SPDX-License-Identifier: GPL-2.0-or-later
set(UML_OHOS_SLIRP_PREFIX "" CACHE PATH "OHOS static libslirp and its dependencies")
if(NOT IS_DIRECTORY "${UML_OHOS_SLIRP_PREFIX}")
    message(FATAL_ERROR "UML_OHOS_SLIRP_PREFIX must point to the prepared OHOS libslirp prefix")
endif()
if(NOT EXISTS "${UML_OHOS_SLIRP_PREFIX}/kernarium.rev")
    message(FATAL_ERROR "Rebuild the network prefix with runtime/kernarium/build-network-deps.sh")
endif()
file(READ "${UML_OHOS_SLIRP_PREFIX}/kernarium.rev" slirp_revision)
if(NOT slirp_revision STREQUAL expected_revision)
    message(FATAL_ERROR "The network prefix does not match the pinned Kernarium dependencies")
endif()

set(slirp_sources "${kernarium}/device/network/slirp")
add_library(uml_ohos_network STATIC
    network/host_path.cpp
    "${slirp_sources}/address_reset.cpp"
    "${slirp_sources}/dns_frames.cpp"
    "${slirp_sources}/event_loop.cpp"
    "${slirp_sources}/frame_queue.cpp"
    "${slirp_sources}/host_addresses.cpp"
    "${slirp_sources}/network_counters.cpp"
    "${slirp_sources}/port_forwards.cpp"
    "${slirp_sources}/provider.cpp")
target_include_directories(uml_ohos_network PUBLIC "${slirp_sources}/include" PRIVATE
    "${kernarium}" "${kernarium}/include" "${UML_OHOS_SLIRP_PREFIX}/include/slirp")
target_compile_features(uml_ohos_network PRIVATE cxx_std_20)
target_compile_definitions(uml_ohos_network PRIVATE UML_SLIRP_TESTING=0)
target_link_libraries(uml_ohos_network PRIVATE libnet_connection.so libhilog_ndk.z.so
    "${UML_OHOS_SLIRP_PREFIX}/lib/libslirp.a"
    "${UML_OHOS_SLIRP_PREFIX}/lib/libglib-2.0.a"
    "${UML_OHOS_SLIRP_PREFIX}/lib/libpcre2-8.a"
    "${UML_OHOS_SLIRP_PREFIX}/lib/libintl.a")
set_target_properties(uml_ohos_network PROPERTIES POSITION_INDEPENDENT_CODE ON)
