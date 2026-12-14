#
# AUTO GENERATED - MARKED REGIONS WILL BE KEPT
# template version 3
#

# module setup:
#   - ${MODULE_NAME}: module name
ev_setup_cpp_module()

# ev@bcc62523-e22b-41d7-ba2f-825b493a3c97:v1
# insert your custom targets and additional config variables here
if(NOT TARGET greenup_rfid)
    add_subdirectory(reader)
endif()
# ev@bcc62523-e22b-41d7-ba2f-825b493a3c97:v1

target_sources(${MODULE_NAME}
    PRIVATE
        "token_provider/auth_token_providerImpl.cpp"
)

# ev@c55432ab-152c-45a9-9d2e-7281d50c69c3:v1
# insert other things like install cmds etc here
target_link_libraries(${MODULE_NAME}
    PRIVATE
        greenup_rfid
)
set_target_properties(${MODULE_NAME} PROPERTIES
    INSTALL_RPATH "\$ORIGIN/../../../lib;${EVEREST_CORE_DIST_DIR}/lib"
)
# ev@c55432ab-152c-45a9-9d2e-7281d50c69c3:v1
