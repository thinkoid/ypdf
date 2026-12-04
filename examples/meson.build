ypdf_example = executable(
    'ypdf-cli', ['ypdf.cc', 'options.cc'],
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep, jbig2dec_dep, openjpeg_dep ],
    install : true)

ypdf_objects = executable(
    'ypdf-objects', 'objects.cc',
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep, jbig2dec_dep, openjpeg_dep ],
    install : true)

ypdf_info = executable(
    'ypdf-info', 'info.cc',
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep, jbig2dec_dep, openjpeg_dep ],
    install : true)

ypdf_streams = executable(
    'ypdf-streams', 'streams.cc',
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep, jbig2dec_dep, openjpeg_dep ],
    install : true)

ypdf_pages = executable(
    'ypdf-pages', 'pages.cc',
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep, jbig2dec_dep, openjpeg_dep ],
    install : true)

ypdf_parse_obj = executable(
    'ypdf-parse-obj', 'parse-obj.cc',
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep, jbig2dec_dep, openjpeg_dep ],
    install : true)
