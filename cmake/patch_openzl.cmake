file(READ "tools/CMakeLists.txt" content)
string(REPLACE "set(OPENZL_BUILD_ML_SELECTOR ON)" "set(OPENZL_BUILD_ML_SELECTOR OFF)" patched "${content}")
file(WRITE "tools/CMakeLists.txt" "${patched}")
