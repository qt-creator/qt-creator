include(../testapp.cmake)

add_valgrind_testapp(race1)
find_package(Threads REQUIRED)
target_link_libraries(race1 PRIVATE Threads::Threads)
