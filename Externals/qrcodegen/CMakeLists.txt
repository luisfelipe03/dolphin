add_library(qrcodegen STATIC
  qrcodegen.cpp
  qrcodegen.hpp
)

target_include_directories(qrcodegen
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)

# The library reports invalid input with exceptions; Dolphin builds without them by default.
# Dolphin only encodes short URLs, which never trigger those paths.
target_compile_options(qrcodegen PRIVATE -fexceptions)
