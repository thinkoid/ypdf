project('ypdf', 'cpp', version : '0.0.1', license : 'GPL',
        default_options : [ 'cpp_std=c++20' ])

includes = include_directories('include')

boost_deps = dependency('boost', modules : [
    'filesystem', 'iostreams', 'system', 'program_options', 'unit_test_framework' ])

libjpeg_dep = dependency('libjpeg')
libturbojpeg_dep = dependency('libturbojpeg')
# Built from the pinned subprojects/libccittfax submodule -- not a system install
ccittfax_dep = subproject('libccittfax').get_variable('ccittfax_dep')
jbig2dec_dep = dependency('jbig2dec')
openjpeg_dep = dependency('libopenjp2')

subdir('include')
subdir('src')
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
                 version : '0.0.1',
                 name : 'libypdf',
                 filebase : 'ypdf',
                 description : 'Y another PDF library.')
