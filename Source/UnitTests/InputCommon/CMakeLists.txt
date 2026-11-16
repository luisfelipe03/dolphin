if(UNIX AND NOT ANDROID)
  add_dolphin_test(PhoneRemoteProtocolTest PhoneRemoteProtocolTest.cpp)
  add_dolphin_test(PhoneRemoteWebSocketTest PhoneRemoteWebSocketTest.cpp)
endif()
