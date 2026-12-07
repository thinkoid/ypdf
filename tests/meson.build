templates = [
    'acroform',
    'array',
    'ascii85_input_test',
    'ascii85_output_test',
    'asciihex_input_test',
    'asciihex_output_test',
    'comment',
    'content',
    'crypt',
    'decode_test',
    'doc',
    'eol',
    'lit',
    'lookahead',
    'name',
    'numeric',
    'jbig2_input_test',
    'jpx_input_test',
    'lzw_input_test',
    'obj',
    'pages',
    'ref',
    'runlength_input_test',
    'skip',
    'stream',
    'string',
    'tiff_predictor_input_test',
    'write',
    'xref' ]

foreach template : templates
    exe = executable(
        template + '_exe', template + '.cc',
        include_directories : includes,
        link_with : libypdf,
        dependencies : [ boost_deps, libturbojpeg_dep, libjpeg_dep,
                         ccittfax_dep, jbig2dec_dep, openjpeg_dep ])
    test(template + '_test', exe)
endforeach
