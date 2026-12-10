# Build-time WebUI asset copier (replaces configure-time `if(EXISTS ...)` so
# configuring CMake before `npm run build` never silently ships a UI-less binary).
# Usage:
#   cmake -DSRC=<path/to/WebUI/dist> -DDST=<target/dest> -DCONFIG=<Debug|Release> -P cmake/copy-webui.cmake

if(EXISTS "${SRC}/index.html")
    file(REMOVE_RECURSE "${DST}")
    file(MAKE_DIRECTORY "${DST}")
    file(COPY "${SRC}/" DESTINATION "${DST}")
elseif(CONFIG STREQUAL "Release")
    message(FATAL_ERROR
        "WebUI build output not found at '${SRC}/index.html'. "
        "Run 'cd WebUI && npm install && npm run build' before building Release.")
else()
    message(WARNING
        "WebUI build output not found at '${SRC}/index.html' — skipping UI copy for ${CONFIG} build. "
        "Run 'cd WebUI && npm install && npm run build' to embed the UI.")
endif()
