cmake_minimum_required(VERSION 3.22)
project(NovaPresentationP01Tests LANGUAGES CXX)

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    set(P01_OWN_FLAGS /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus)
else()
    set(P01_OWN_FLAGS -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
endif()

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include("${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/contract/CMakeLists.txt")

# 1. Standalone header self-containment verification (CPP_STYLE §2.2 / §7):
#    Each public contract header must compile cleanly on its own without STL or engine headers.
set(P01_STANDALONE_OBJS "")
foreach(hdr primitives identity tickets catalog commands contract)
    set(_tu "${CMAKE_CURRENT_BINARY_DIR}/standalone_${hdr}.cpp")
    file(WRITE "${_tu}" "#include \"contract/${hdr}.hpp\"\nint p01_standalone_${hdr}_ok() noexcept { return 1; }\n")
    list(APPEND P01_STANDALONE_OBJS "${_tu}")
endforeach()

add_library(nova_p01_standalone_headers STATIC ${P01_STANDALONE_OBJS})
target_link_libraries(nova_p01_standalone_headers PRIVATE nova_presentation_contract)
target_compile_features(nova_p01_standalone_headers PRIVATE cxx_std_20)
set_target_properties(nova_p01_standalone_headers PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(nova_p01_standalone_headers PRIVATE ${P01_OWN_FLAGS})

# 2. Full P01 protocol unit + exact-vector + malformed-vector test executable (zero STL).
add_executable(nova_p01_contract_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_p01_contract.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/test_p01_foundation_interop.cpp"
)
target_link_libraries(nova_p01_contract_tests PRIVATE
    nova_presentation_contract
    nova_p01_standalone_headers
)
target_include_directories(nova_p01_contract_tests PRIVATE
    "${NOVA_REPO_ROOT}/engine/foundation"
    "${NOVA_REPO_ROOT}/engine/scene"
    "${NOVA_REPO_ROOT}/engine/asset"
)
target_compile_features(nova_p01_contract_tests PRIVATE cxx_std_20)
set_target_properties(nova_p01_contract_tests PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(nova_p01_contract_tests PRIVATE ${P01_OWN_FLAGS})

enable_testing()
add_test(NAME nova_p01_contract_tests COMMAND nova_p01_contract_tests)
