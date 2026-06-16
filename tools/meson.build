executable(
    'ypdf-sweep', 'sweep.cc',
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep ])

executable(
    'ypdf-dump', 'dump.cc',
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep ])

executable(
    'ypdf-dump-xref', 'dump-xref.cc',
    include_directories : includes,
    link_with : libypdf,
    dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep, ccittfax_dep ])
