render_includes = include_directories('.')

libypdf_render = static_library(
    'ypdf-render', [ 'font.cc', 'func.cc', 'image.cc', 'render.cc' ],
    include_directories : [ includes, render_includes ],
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep,
                     ccittfax_dep, jbig2dec_dep, openjpeg_dep,
                     cairo_dep, freetype_dep, fontconfig_dep ])

executable(
    'ypdf-render', 'main.cc',
    include_directories : [ includes, render_includes ],
    link_with : [ libypdf_render, libypdf ],
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep,
                     ccittfax_dep, jbig2dec_dep, openjpeg_dep,
                     cairo_dep, freetype_dep, fontconfig_dep ],
    install : true)

executable(
    'ypdf-imgcmp', 'imgcmp.cc',
    dependencies : [ cairo_dep ])

render_test_exe = executable(
    'render_test_exe', 'render_test.cc',
    include_directories : [ includes, render_includes ],
    link_with : [ libypdf_render, libypdf ],
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep,
                     ccittfax_dep, jbig2dec_dep, openjpeg_dep,
                     cairo_dep, freetype_dep, fontconfig_dep ])

test('render_test', render_test_exe)
