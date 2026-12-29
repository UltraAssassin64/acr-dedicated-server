# Server core sources, shared by the server build and the PC injector's offline mode.
set(ACR_CORE_SOURCES
  ${ACR_ROOT}/src/core/log.cpp
  ${ACR_ROOT}/src/core/writer.cpp
  ${ACR_ROOT}/src/core/config.cpp
  ${ACR_ROOT}/src/core/lzo.cpp
  ${ACR_ROOT}/src/crypto/md5.cpp
  ${ACR_ROOT}/src/crypto/rc4.cpp
  ${ACR_ROOT}/src/crypto/kerberos.cpp
  ${ACR_ROOT}/src/crypto/sha256.cpp
  ${ACR_ROOT}/src/dist/client_manifest.cpp
  ${ACR_ROOT}/src/net/socket.cpp
  ${ACR_ROOT}/src/prudp/packet.cpp
  ${ACR_ROOT}/src/prudp/connection.cpp
  ${ACR_ROOT}/src/prudp/server.cpp
  ${ACR_ROOT}/src/rmc/stream.cpp
  ${ACR_ROOT}/src/rmc/message.cpp
  ${ACR_ROOT}/src/store/store.cpp
  ${ACR_ROOT}/src/store/bots.cpp
  ${ACR_ROOT}/src/services/profile.cpp
  ${ACR_ROOT}/src/services/rewards.cpp
  ${ACR_ROOT}/src/services/rules.cpp
  ${ACR_ROOT}/src/services/registry.cpp
  ${ACR_ROOT}/src/services/auth.cpp
  ${ACR_ROOT}/src/services/secure.cpp
  ${ACR_ROOT}/src/services/game_services.cpp
  ${ACR_ROOT}/src/services/game_session.cpp
  ${ACR_ROOT}/src/services/matchmaker.cpp
  ${ACR_ROOT}/src/services/bots_service.cpp
  ${ACR_ROOT}/src/http/online_config.cpp
  ${ACR_ROOT}/src/nat/nat_check.cpp
  ${ACR_ROOT}/src/nat/relay.cpp
  ${ACR_ROOT}/src/nat/upnp.cpp
  ${ACR_ROOT}/src/bots/peer.cpp
  ${ACR_ROOT}/src/bots/move.cpp
  ${ACR_ROOT}/src/bots/fight.cpp
  ${ACR_ROOT}/src/bots/abilities.cpp
  ${ACR_ROOT}/src/bots/artifact.cpp
  ${ACR_ROOT}/src/bots/chest.cpp
  ${ACR_ROOT}/src/bots/breakers.cpp
  ${ACR_ROOT}/src/bots/hiding.cpp
  ${ACR_ROOT}/src/bots/climbs.cpp
  ${ACR_ROOT}/src/bots/chase.cpp
  ${ACR_ROOT}/src/bots/crowd.cpp
  ${ACR_ROOT}/src/bots/learned.cpp
  ${ACR_ROOT}/src/bots/skill.cpp
  ${ACR_ROOT}/src/bots/link.cpp
  ${ACR_ROOT}/src/bots/nav.cpp
  ${ACR_ROOT}/src/bots/parkour.cpp
  ${ACR_ROOT}/src/bots/forge.cpp
  ${ACR_ROOT}/src/bots/solid.cpp
  ${ACR_ROOT}/src/bots/spots.cpp
  ${ACR_ROOT}/src/app.cpp
)

# What players showed the bots before (src/bots/learned/*.txt), as byte arrays for src/bots/learned.cpp.
file(GLOB ACR_LEARNED ${ACR_ROOT}/src/bots/learned/*.txt)
set(learned_arrays "")
set(learned_list "")
set(learned_n 0)
foreach(file ${ACR_LEARNED})
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${file})
  file(READ ${file} bytes HEX)
  string(REPLACE "0d0a" "0a" bytes "${bytes}")  # a checkout with Windows line ends
  string(REGEX REPLACE "(................................)" "\\1\n" bytes "${bytes}")
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${bytes}")
  string(APPEND learned_arrays "const unsigned char kFile${learned_n}[] = {\n${bytes}};\n")
  string(APPEND learned_list "{kFile${learned_n}, sizeof kFile${learned_n}}, ")
  math(EXPR learned_n "${learned_n} + 1")
endforeach()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/generated/bots_learned.inc.new "${learned_arrays}const File kFiles[] = {${learned_list}};\n")
configure_file(${CMAKE_CURRENT_BINARY_DIR}/generated/bots_learned.inc.new ${CMAKE_CURRENT_BINARY_DIR}/generated/bots_learned.inc COPYONLY)
set_source_files_properties(${ACR_ROOT}/src/bots/learned.cpp PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_CURRENT_BINARY_DIR}/generated)
