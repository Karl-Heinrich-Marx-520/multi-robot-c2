add_executable(c2_json_test json_test.cpp)
target_link_libraries(c2_json_test PRIVATE c2_io)
add_test(NAME json_contract COMMAND c2_json_test)
add_executable(c2_reliable_udp_driver reliable_udp_driver.cpp)
target_link_libraries(c2_reliable_udp_driver PRIVATE c2_io)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME udp_guide_integration COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/udp_guide_test.py" "$<TARGET_FILE:c2_center>")
    set_tests_properties(udp_guide_integration PROPERTIES TIMEOUT 20)
    add_test(NAME reliable_sim_car_guide COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/sim_car_guide_test.py" "$<TARGET_FILE:c2_center>" "$<TARGET_FILE:c2_sim_car>")
    set_tests_properties(reliable_sim_car_guide PROPERTIES TIMEOUT 20)
    add_test(NAME reliable_udp_faults COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/reliable_udp_test.py" "$<TARGET_FILE:c2_reliable_udp_driver>")
    set_tests_properties(reliable_udp_faults PROPERTIES TIMEOUT 25)
endif()

add_executable(c2_car_task_test car_task_test.cpp)
target_link_libraries(c2_car_task_test PRIVATE c2_protocol)
add_test(NAME car_task COMMAND c2_car_task_test)
