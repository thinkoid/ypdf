libypdf = static_library(
    'ypdf', [ 'character.cc', 'dict.cc', 'obj.cc', 'decode.cc', 'doc.cc' ],
    include_directories : includes,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep,
                     ccittfax_dep, jbig2dec_dep, openjpeg_dep, range_v3_dep ],
    install : true)
