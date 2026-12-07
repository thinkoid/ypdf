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

if have_image_codecs
    templates += [ 'jbig2_input_test', 'jpx_input_test' ]
endif

foreach template : templates
    exe = executable(
        template + '_exe', template + '.cc',
        dependencies : [ ypdf_dep, boost_deps ])
    test(template + '_test', exe)
endforeach
