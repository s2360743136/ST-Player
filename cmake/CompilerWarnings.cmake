# 统一的编译选项：警告级别、源码编码等
# 用法：mp_set_project_options(<target>)

function(mp_set_project_options target)
  if(MSVC)
    target_compile_options(
      ${target}
      PRIVATE /W4
              /permissive-
              /utf-8 # 源码和中文注释按 UTF-8 读，否则在中文系统上按 GBK 解析会乱码
              /Zc:__cplusplus
              /Zc:preprocessor
              /external:W0)
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    if(MP_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE /WX)
    endif()
  else()
    target_compile_options(
      ${target}
      PRIVATE -Wall
              -Wextra
              -Wpedantic
              -Wshadow
              -Wnon-virtual-dtor
              -Wold-style-cast
              -Wcast-align
              -Woverloaded-virtual
              -Wnull-dereference)
    if(MP_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
  endif()
endfunction()
