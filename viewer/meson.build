executable(
    'ypdf-view', 'main.cc',
    include_directories : [ includes, render_includes ],
    link_with : [ libypdf_render, libypdf ],
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep,
                     ccittfax_dep, jbig2dec_dep, openjpeg_dep,
                     cairo_dep, freetype_dep, fontconfig_dep, sdl2_dep ],
    install : true)
