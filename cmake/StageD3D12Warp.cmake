cmake_minimum_required(VERSION 3.29)

# Multiple test executables in one build may share a runtime output directory.
file(LOCK "${lock_file}" GUARD PROCESS TIMEOUT 60)
file(MAKE_DIRECTORY "${destination}")
file(COPY_FILE "${binary}" "${destination}/d3d10warp.dll" ONLY_IF_DIFFERENT)
file(COPY_FILE "${license}" "${destination}/LICENSE.txt" ONLY_IF_DIFFERENT)
