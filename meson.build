project('ypdf', 'cpp', version : '0.1.0', license : 'WTFPL',
        default_options : [ 'cpp_std=c++20' ])

includes = include_directories('include')

boost_lib_deps = dependency('boost', modules : [ 'iostreams' ])

libjpeg_dep = dependency('libjpeg')
libturbojpeg_dep = dependency('libturbojpeg')
# Prefer system libccittfax (e.g. AUR libccittfax-git) when installed; fall back
# to the pinned subprojects/libccittfax submodule for standalone checkouts.
ccittfax_dep = dependency('ccittfax', fallback : ['libccittfax', 'ccittfax_dep'])
jbig2dec_dep = dependency('jbig2dec')
openjpeg_dep = dependency('libopenjp2')

libypdf_deps = [ boost_lib_deps, libturbojpeg_dep, libjpeg_dep,
                 ccittfax_dep, jbig2dec_dep, openjpeg_dep ]

subdir('include')
subdir('src')

ypdf_dep = declare_dependency(
    include_directories : includes,
    link_with : libypdf,
    dependencies : libypdf_deps)
meson.override_dependency('ypdf', ypdf_dep)

if not meson.is_subproject()
    boost_deps = dependency('boost', modules : [
        'filesystem', 'iostreams', 'system', 'program_options', 'unit_test_framework' ])

    subdir('examples')
    subdir('tools')
    subdir('tests')

    viewer_opt = get_option('viewer')
    cairo_dep = dependency('cairo', required : viewer_opt)
    freetype_dep = dependency('freetype2', required : viewer_opt)
    fontconfig_dep = dependency('fontconfig', required : viewer_opt)
    sdl2_dep = dependency('sdl2', required : viewer_opt)

    build_viewer = cairo_dep.found() and freetype_dep.found() and fontconfig_dep.found() and sdl2_dep.found()
    if build_viewer
        subdir('render')
        subdir('viewer')
    endif

    pkg_mod = import('pkgconfig')
    pkg_mod.generate(libraries : libypdf,
                     version : meson.project_version(),
                     name : 'libypdf',
                     filebase : 'ypdf',
                     description : 'Y another PDF library.')
endif
