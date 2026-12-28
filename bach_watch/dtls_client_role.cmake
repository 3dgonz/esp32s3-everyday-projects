# Make the board the DTLS client in the offers it sends (a=setup:active
# instead of actpass).
#
# Why: Chrome 159 (Dec 2026) offers a post-quantum key share in its DTLS
# ClientHello, which makes the ClientHello about 1.4 KB, so it arrives in two
# fragments. ESP-IDF 5.5's mbedTLS 3.6 refuses any fragmented ClientHello
# ("ClientHello fragmentation not supported"), so with the board as DTLS
# server the browser sits on "Negotiating connection..." and then shows
# "Peer connection failed". As the client, the board sends its own small
# ClientHello and the browser answers with DTLS 1.2. Remove this file (and
# its include) once bitBang fixes it upstream.
#
# Runs at configure time, after the component manager has downloaded
# richlegrand/kvs_webrtc. Safe to run again.
set(_sd "${CMAKE_CURRENT_LIST_DIR}/managed_components/richlegrand__kvs_webrtc/sdk/src/source/PeerConnection/SessionDescription.c")
if(EXISTS "${_sd}")
    file(READ "${_sd}" _src)
    string(FIND "${_src}" "pDtlsRole = DTLS_ROLE_ACTPASS;" _at)
    if(NOT _at EQUAL -1)
        string(REPLACE "pDtlsRole = DTLS_ROLE_ACTPASS;"
               "pDtlsRole = DTLS_ROLE_ACTIVE; /* bach_watch: board is DTLS client */"
               _src "${_src}")
        file(WRITE "${_sd}" "${_src}")
        message(STATUS "bach_watch: kvs_webrtc offers a=setup:active (board is the DTLS client)")
    endif()
endif()
