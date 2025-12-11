cmake_minimum_required(VERSION 3.15)
project(PdfScraper)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Add your executable
add_executable(scraper main.cpp cdp_client.cpp)

# Link Windows libraries for HTTP requests
if(WIN32)
    target_link_libraries(scraper PRIVATE winhttp ws2_32)
endif()