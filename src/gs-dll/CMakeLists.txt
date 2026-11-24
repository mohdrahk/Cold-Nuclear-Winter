# cw-gs: PCSX2's GS (the PS2 graphics chip) as a DLL for the Cold Winter PC port.
# The host side comes from pcsx2-gsrunner/Main.cpp, included by CwGS.cpp.
add_library(cw-gs SHARED CwGS.cpp)

target_include_directories(cw-gs PRIVATE
	"${CMAKE_BINARY_DIR}/common/include"
	"${CMAKE_SOURCE_DIR}/pcsx2"
)

target_link_libraries(cw-gs PRIVATE
	PCSX2_FLAGS
	PCSX2
)
