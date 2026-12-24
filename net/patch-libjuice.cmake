# People swap codes by hand, which takes longer than the 39.5 s after which ICE
# normally gives up. Keep checking once a second for up to 30 minutes instead.
file(READ src/agent.h H)
string(REPLACE "#define ICE_PAC_TIMEOUT 39500" "#define ICE_PAC_TIMEOUT 1800000" H2 "${H}")
# A connection that goes quiet is kept for 10 minutes instead of 30 s, so a Wi-Fi
# dropout or a sleeping laptop recovers without swapping codes again.
string(REPLACE "#define CONSENT_TIMEOUT 30000" "#define CONSENT_TIMEOUT 600000" H2 "${H2}")
file(READ src/agent.c C)
set(MARK "\t\t\t// Failure sending or end of retransmissions\n")
string(REPLACE "${MARK}" "\t\t\tif (entry->type == AGENT_STUN_ENTRY_TYPE_CHECK && !agent->selected_pair &&
\t\t\t    (!agent->pac_timestamp || now < agent->pac_timestamp)) {
\t\t\t\tentry->retransmissions = 0;
\t\t\t\tentry->retransmission_timeout = 1000;
\t\t\t\tentry->next_transmission = now + 1000;
\t\t\t\tcontinue;
\t\t\t}\n${MARK}" C2 "${C}")
if(C MATCHES "retransmission_timeout = 1000")
    file(WRITE src/agent.h "${H2}")
    return()
endif()
if(H STREQUAL H2 OR C STREQUAL C2)
    message(FATAL_ERROR "libjuice changed: patch-libjuice.cmake needs updating")
endif()
file(WRITE src/agent.h "${H2}")
file(WRITE src/agent.c "${C2}")
