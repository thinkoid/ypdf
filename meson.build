project('ypdf', 'cpp', version : '0.1.0', license : 'WTFPL',
        default_options : [ 'cpp_std=c++20' ])

includes = include_directories('include')

cpp = meson.get_compiler('cpp')

# Header-only Boost (variant, endian, assert, iostreams concepts); no compiled
# libboost_iostreams needed because FlateDecode uses system zlib (-lz) directly.
if cpp.has_header('boost/variant.hpp')
    boost_headers_dep = declare_dependency()
else
    boost_headers_dep = dependency('boost')
endif
zlib_dep = dependency('zlib', required : false)
if not zlib_dep.found()
    zlib_dep = cpp.find_library('z')
endif

libypdf_deps = [ boost_headers_dep, zlib_dep ]
libypdf_args = []

codecs_opt = get_option('image_codecs')
have_image_codecs = false
if not codecs_opt.disabled()
    libjpeg_dep = dependency('libjpeg', required : codecs_opt)
    libturbojpeg_dep = dependency('libturbojpeg', required : codecs_opt)
    # Prefer system libccittfax (e.g. AUR libccittfax-git) when installed; fall back
    # to the pinned subprojects/libccittfax submodule for standalone checkouts.
    ccittfax_dep = dependency('ccittfax', fallback : ['libccittfax', 'ccittfax_dep'],
                              required : codecs_opt)
    jbig2dec_dep = dependency('jbig2dec', required : codecs_opt)
    openjpeg_dep = dependency('libopenjp2', required : codecs_opt)

    have_image_codecs = (libjpeg_dep.found() and libturbojpeg_dep.found() and
                         ccittfax_dep.found() and jbig2dec_dep.found() and
                         openjpeg_dep.found())
    if have_image_codecs
        libypdf_deps += [ libturbojpeg_dep, libjpeg_dep,
                          ccittfax_dep, jbig2dec_dep, openjpeg_dep ]
        libypdf_args += [ '-DYPDF_HAVE_IMAGE_CODECS=1' ]
    endif
endif

subdir('include')
subdir('src')

ypdf_dep = declare_dependency(
    include_directories : includes,
    compile_args : libypdf_args,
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

    build_viewer = (have_image_codecs and cairo_dep.found() and
                    freetype_dep.found() and fontconfig_dep.found() and
                    sdl2_dep.found())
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
