ypdf_example = executable(
    'ypdf', ['ypdf.cc', 'options.cc'],
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep, jbig2dec_dep, openjpeg_dep, range_v3_dep ],
    install : true)

ypdf_objects = executable(
    'ypdf-objects', 'objects.cc',
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep, jbig2dec_dep, openjpeg_dep, range_v3_dep ],
    install : true)
