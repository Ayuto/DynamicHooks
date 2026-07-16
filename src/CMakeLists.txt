# =============================================================================
# >> REQUIREMENTS & PROJECT
# =============================================================================
CMake_Minimum_Required(VERSION 3.5)
Project(DynamicHooks)


# =============================================================================
# >> SOURCE & HEADER FILES
# =============================================================================
Set(CONVENTION_HEADERS
    conventions/x86MsCdecl.h
    conventions/x86MsThiscall.h
    conventions/x86MsStdcall.h
    conventions/x86MsFastcall.h
    
    conventions/x86GccCdecl.h
    conventions/x86GccThiscall.h
    conventions/x64GccSystemV.h
)

Set(HEADER_FILES
    ${CONVENTION_HEADERS}
    asm.h
    convention.h
    hook.h
    manager.h
    registers.h
    utilities.h
)

If(UNIX AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    Set(CONVENTION_SOURCES
        conventions/x64GccSystemV.cpp
    )
    Set(SOURCE_FILES
        ${CONVENTION_SOURCES}
        hook_x64.cpp
        manager.cpp
        registers.cpp
        thirdparty/HDE64/hde64.c
    )
Else()
    Set(CONVENTION_SOURCES
        conventions/x86MsCdecl.cpp
        conventions/x86MsThiscall.cpp
        conventions/x86MsStdcall.cpp
        conventions/x86MsFastcall.cpp
    )
    Set(SOURCE_FILES
        ${CONVENTION_SOURCES}
        asm.cpp
        hook.cpp
        manager.cpp
        registers.cpp
        utilities.cpp
    )
Endif()

Set(DYNAMICHOOKS_FILES
    ${HEADER_FILES}
    ${SOURCE_FILES}
)


# =============================================================================
# >> SOURCE GROUPS
# =============================================================================
Source_Group("Header Files\\Conventions"    FILES ${CONVENTION_HEADERS})
Source_Group("Source Files\\Conventions"    FILES ${CONVENTION_SOURCES})


# =============================================================================
# >> COMPILER FLAGS
# =============================================================================
If(WIN32)
    # Disable optimization in release mode
    Set(CMAKE_CXX_FLAGS_RELEASE "/Od /Ob0")
Else()
    If(CMAKE_SIZEOF_VOID_P EQUAL 4)
        Set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -m32")
    Else()
        Set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fPIC")
    Endif()
Endif()

# Create a static library
Add_Library(DynamicHooks STATIC ${DYNAMICHOOKS_FILES})


# =============================================================================
# >> INCLUDES
# =============================================================================
Include_Directories(thirdparty/AsmJit/include)
Include_Directories(${CMAKE_CURRENT_SOURCE_DIR})


# =============================================================================
# >> LINK LIBRARIES
# =============================================================================
If(WIN32)
    Target_Link_Libraries(DynamicHooks ../../thirdparty/AsmJit/lib/asmjit.lib)
ElseIf(CMAKE_SIZEOF_VOID_P EQUAL 8)
    File(GLOB_RECURSE ASMJIT_X64_SOURCES
        thirdparty/AsmJit/include/core/*.cpp
        thirdparty/AsmJit/include/x86/*.cpp
        thirdparty/AsmJit/include/arm/*.cpp
    )
    Add_Library(AsmJit64 STATIC ${ASMJIT_X64_SOURCES})
    Target_Compile_Definitions(AsmJit64 PRIVATE ASMJIT_STATIC)
    Target_Include_Directories(AsmJit64 PRIVATE thirdparty/AsmJit/include)
    Set_Target_Properties(AsmJit64 PROPERTIES POSITION_INDEPENDENT_CODE ON)
    Set_Target_Properties(DynamicHooks PROPERTIES POSITION_INDEPENDENT_CODE ON)
    Target_Link_Libraries(DynamicHooks AsmJit64)
Else()
    Target_Link_Libraries(DynamicHooks ${CMAKE_SOURCE_DIR}/thirdparty/AsmJit/lib/libasmjit.a)
Endif()
