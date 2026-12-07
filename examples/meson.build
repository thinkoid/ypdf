ypdf_example = executable(
    'ypdf-cli', ['ypdf.cc', 'options.cc'],
    dependencies : [ ypdf_dep, boost_deps ],
    install : true)

ypdf_objects = executable(
    'ypdf-objects', 'objects.cc',
    dependencies : [ ypdf_dep, boost_deps ],
    install : true)

ypdf_info = executable(
    'ypdf-info', 'info.cc',
    dependencies : [ ypdf_dep, boost_deps ],
    install : true)

ypdf_streams = executable(
    'ypdf-streams', 'streams.cc',
    dependencies : [ ypdf_dep, boost_deps ],
    install : true)

ypdf_pages = executable(
    'ypdf-pages', 'pages.cc',
    dependencies : [ ypdf_dep, boost_deps ],
    install : true)

ypdf_parse_obj = executable(
    'ypdf-parse-obj', 'parse-obj.cc',
    dependencies : [ ypdf_dep, boost_deps ],
    install : true)
