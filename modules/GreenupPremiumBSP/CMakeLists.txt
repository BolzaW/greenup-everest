#
# AUTO GENERATED - MARKED REGIONS WILL BE KEPT
# template version 3
#

# module setup:
#   - ${MODULE_NAME}: module name
ev_setup_cpp_module()

# ev@bcc62523-e22b-41d7-ba2f-825b493a3c97:v1
# insert your custom targets and additional config variables here
if(NOT TARGET greenup_driver)
    add_subdirectory(driver)
endif()
# ev@bcc62523-e22b-41d7-ba2f-825b493a3c97:v1

target_sources(${MODULE_NAME}
    PRIVATE
        "board_support/evse_board_supportImpl.cpp"
        "powermeter/powermeterImpl.cpp"
        "connector_lock/connector_lockImpl.cpp"
        "dom_board_support/evse_board_supportImpl.cpp"
        "dom_powermeter/powermeterImpl.cpp"
        "grid_powermeter/powermeterImpl.cpp"
)

# ev@c55432ab-152c-45a9-9d2e-7281d50c69c3:v1
# insert other things like install cmds etc here
target_link_libraries(${MODULE_NAME}
    PRIVATE
        greenup_driver
)
set_target_properties(${MODULE_NAME} PROPERTIES
    INSTALL_RPATH "\$ORIGIN/../../../lib;${EVEREST_CORE_DIST_DIR}/lib"
)
# ev@c55432ab-152c-45a9-9d2e-7281d50c69c3:v1
