# FTracker/cli/CMakeLists.txt
# Everything except main() lives in a library, so the tests can drive it too.
add_library(pesa_cli_lib STATIC
        text.cpp
        console.cpp
        display.cpp
        pickers.cpp
        category_cmd.cpp
        item_cmd.cpp
        entry_cmd.cpp
        day_cmd.cpp
        catalog_cmd.cpp
        rule_cmd.cpp
        setup_cmd.cpp
        startup.cpp
        dispatch.cpp
        shell.cpp
        money_cmd.cpp
        log_cmd.cpp
        skip_cmd.cpp
        goal_cmd.cpp
        menu.cpp
        income_cmd.cpp
        debt_cmd.cpp
        backup_cmd.cpp
        period_cmd.cpp
        pot_cmd.cpp
        include/cli/tariff_editor.h
        tariff_editor.cpp
        wallet_cmd.cpp
        report_cmd.cpp
        display_reports.cpp
        follow_ups.cpp
        wizard.cpp
        include/cli/follow_ups.h
        include/cli/wizard.h
)
target_include_directories(pesa_cli_lib PUBLIC include)
target_link_libraries(pesa_cli_lib PUBLIC pesa_core)

add_executable(pesa-cli main.cpp)

target_link_libraries(pesa-cli PRIVATE pesa_cli_lib)

if (CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(pesa_cli_lib PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(pesa-cli PRIVATE -Wall -Wextra -Wpedantic)
endif ()

install(TARGETS pesa-cli RUNTIME DESTINATION bin)