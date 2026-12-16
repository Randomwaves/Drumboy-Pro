cmake_minimum_required(VERSION 3.20)
project(drumboy_host_tests LANGUAGES CXX)
enable_testing()
add_executable(melodic_performance_test
    melodic_performance_test.cpp
    "../02 Software/Drumboy-Pro-App-H723/Core/Library/Controller/MelodicPerformance.cpp")
target_include_directories(melodic_performance_test PRIVATE
    "../02 Software/Drumboy-Pro-App-H723/Core/Library/Controller")
target_compile_features(melodic_performance_test PRIVATE cxx_std_17)
target_compile_options(melodic_performance_test PRIVATE -Wall -Wextra -Werror -UNDEBUG)
add_test(NAME melodic_performance COMMAND melodic_performance_test)
